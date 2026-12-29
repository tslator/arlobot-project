"""status.py — the reactive status pane (right stack, top half).

:class:`StatusPane` renders a :class:`~arlobot.console.telemetry.TelemetryStore`
snapshot: mode, the decoded ESTOP/FW-fault latch flags (color-coded), v/w
sparklines, firmware uptime, packet/resync counters, and a link-health dot
with the last-frame age. The pane never touches the link: the app feeds it
store snapshots from the UI thread (reactive ``snapshot``), and the reader
thread only ever writes the store itself.

The 1 Hz tick only recomputes derived text (the last-frame age); with an
injected clock the render is a pure function of the store snapshot, which
is what makes the Textual snapshot tests deterministic.
"""

from __future__ import annotations

import time
from collections import deque
from collections.abc import Callable, Iterable

from rich.markup import escape
from textual.reactive import reactive
from textual.widgets import Static

from arlobot.console import TelemetrySnapshot, TelemetryStore
from arlobot.gen import codec

from .teleop import PRESETS, TeleopReadout

# Block glyphs for the sparklines, bottom to top.
_SPARK_BLOCKS = "▁▂▃▄▅▆▇█"
_SPARK_MID = _SPARK_BLOCKS[len(_SPARK_BLOCKS) // 2]
#: Near-zero samples in full-scale mode render as this instead of the mid
#: block: a run of mid blocks reads as one solid filled bar, which looks
#: like a broken graph when the robot is parked (live-teleop feedback).
#: A horizontal rule keeps the parked trace readable as a flat graph
#: line; a dot is too faint to read as "the graph" at all.
_SPARK_ZERO = "─"

# Fixed sparkline axes: the fastest preset magnitudes, so a steady drive
# speed draws a steady off-centre bar instead of a flat mid line.
# Faster-than-preset values clip at the ends (live-teleop feedback).
_V_FULL_SCALE = max(abs(p.v_m_s) for p in PRESETS.values())
_W_FULL_SCALE = max(abs(p.w_rad_s) for p in PRESETS.values())


def mode_name(mode: int) -> str:
    """Display name for a STATUS ``mode`` value (§5.2); unknown → numeric."""
    try:
        return codec.Mode(mode).name
    except ValueError:
        return f"mode {mode}"


def sparkline(
    values: Iterable[float],
    width: int = 24,
    *,
    full_scale: float | None = None,
    deadband: float | None = None,
) -> str:
    """Render the last ``width`` values as a one-line block sparkline.

    With ``full_scale`` the axis is fixed and centred on zero: the window
    maps [-full_scale, +full_scale] onto the glyph range, so the middle
    glyph always means zero, positive values rise above it, negative
    values fall below, and out-of-range values clip at the ends. This is
    what makes a *steady* value readable (live-teleop feedback: a flat
    autoscaled window draws as a flat middle line for 0 and -0.3 alike).
    Samples within ``deadband`` of zero render as a horizontal rule
    instead of the mid block: a solid run of mid blocks reads as a
    filled bar and looks like a broken graph when the robot is parked,
    while a flat rule reads as a flat graph line. ``deadband`` defaults
    to 1% of ``full_scale`` (v: ±0.002 m/s, w: ±0.01 rad/s — parked
    noise, well under the slowest preset).

    Without it, values are normalized to the window's own min/max; a
    flat (or empty) window renders as the mid glyph so the line never
    disappears.
    """
    window = list(values)[-width:]
    if not window:
        return ""
    top = len(_SPARK_BLOCKS) - 1
    if full_scale is not None and full_scale > 0.0:
        span = 2.0 * full_scale
        band = deadband if deadband is not None else 0.01 * full_scale

        def glyph(v: float) -> str:
            if abs(v) < band:
                return _SPARK_ZERO
            clipped = min(max(v, -full_scale), full_scale)
            return _SPARK_BLOCKS[int((clipped + full_scale) / span * top + 0.5)]

        return "".join(glyph(v) for v in window)
    lo, hi = min(window), max(window)
    span = hi - lo
    if span <= 0.0:
        return _SPARK_MID * len(window)
    return "".join(_SPARK_BLOCKS[int((v - lo) / span * top + 0.5)] for v in window)


class StatusPane(Static):
    """Reactive STATUS view driven by :class:`TelemetryStore` snapshots."""

    snapshot = reactive(None)

    def __init__(
        self,
        store: TelemetryStore,
        *,
        clock: Callable[[], float] = time.monotonic,
        history: int = 24,
        refresh_interval: float = 1.0,
        teleop: Callable[[], TeleopReadout | None] | None = None,
        **kwargs,
    ) -> None:
        super().__init__("waiting for link", **kwargs)
        self._store = store
        self._clock = clock
        self._refresh_interval = refresh_interval
        self._teleop = teleop
        self._v: deque[float] = deque(maxlen=history)
        self._w: deque[float] = deque(maxlen=history)

    # -- UI-thread update entry points ---------------------------------------

    def on_mount(self) -> None:
        # The tick only refreshes derived text (last-frame age); the store
        # is lock-guarded so reading it from the UI thread is safe.
        self.set_interval(self._refresh_interval, self.refresh_view)
        self.refresh_view()

    def note_status(self, fields: codec.StatusFields) -> None:
        """Record one STATUS sample (sparkline history) and re-snapshot."""
        self._v.append(fields.v_meas)
        self._w.append(fields.w_meas)
        self.snapshot = self._store.snapshot()

    def refresh_view(self) -> None:
        """Re-read the store and re-render (event and tick entry point)."""
        self.snapshot = self._store.snapshot()
        self._repaint()

    def watch_snapshot(self, snapshot: TelemetrySnapshot | None) -> None:
        self._repaint()

    # -- rendering -------------------------------------------------------------

    def _repaint(self) -> None:
        snap = self._store.snapshot()
        status = snap.latest_status
        lines = [f"mode {_mode_markup(status)}  {_link_markup(snap, self._clock)}"]
        lines.append(_flags_markup(status))
        if status is None:
            lines += ["v  —", "w  —", "up —  pkt —  resync —"]
        else:
            lines += [
                (
                    f"v {sparkline(self._v, full_scale=_V_FULL_SCALE)} "
                    f"{status.v_meas:+.2f} m/s"
                ),
                (
                    f"w {sparkline(self._w, full_scale=_W_FULL_SCALE)} "
                    f"{status.w_meas:+.2f} rad/s"
                ),
                (
                    f"up {_fmt_uptime(status.uptime_ms)}  "
                    f"pkt {status.packet_number}  resync {status.resync_count}"
                ),
            ]
        if self._teleop is not None:
            row = _teleop_markup(self._teleop())
            if row is not None:
                lines.append(row)
        self.update("\n".join(lines))


def _teleop_markup(readout: TeleopReadout | None) -> str | None:
    """One teleop row: cmd→meas, send cadence, dropped intermediates."""
    if readout is None:
        return None

    def pair(cmd: float, meas: float | None) -> str:
        measured = "—" if meas is None else f"{meas:+.2f}"
        return f"{cmd:+.2f}→{measured}"

    held = ",".join(readout.held) if readout.held else "—"
    return (
        f"[cyan]drive[/] v {pair(readout.v_cmd, readout.v_meas)}  "
        f"w {pair(readout.w_cmd, readout.w_meas)}  "
        f"{readout.send_hz:.0f} Hz  drops {readout.drops}  held {held}"
    )


def _mode_markup(status: codec.StatusFields | None) -> str:
    if status is None:
        return "[dim]—[/]"
    return f"[bold]{escape(mode_name(status.mode))}[/]"


def _flags_markup(status: codec.StatusFields | None) -> str:
    flags = status.flags if status is not None else 0
    estop = (
        "[reverse] ESTOP LATCHED [/]"
        if flags & int(codec.StatusFlag.ESTOP_LATCHED)
        else "[green]estop clear[/]"
    )
    fw = (
        "[bold yellow]FW FAULT[/]"
        if flags & int(codec.StatusFlag.FW_FAULT)
        else "[green]fw ok[/]"
    )
    return f"{estop}  {fw}"


def _link_markup(snap: TelemetrySnapshot, clock: Callable[[], float]) -> str:
    if snap.last_frame_time is None:
        return "[dim]○ no link[/]"
    age = max(0.0, clock() - snap.last_frame_time)
    if snap.link_lost:
        return f"[bold red]● lost[/] {age:.1f}s"
    return f"[bold green]● live[/] {age:.1f}s"


def _fmt_uptime(uptime_ms: int) -> str:
    seconds = uptime_ms // 1000
    hours, rem = divmod(seconds, 3600)
    minutes, secs = divmod(rem, 60)
    return f"{hours:02d}:{minutes:02d}:{secs:02d}"
