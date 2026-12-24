"""telemetry.py — thread-safe telemetry snapshot store for the console.

The console reader thread is the only writer; UI code reads through
:meth:`TelemetryStore.snapshot` (or the properties) from any thread.
Everything is lock-guarded so a snapshot is always a consistent view.

The link-loss detector mirrors ``bridge/supervisor.py``: the same frozen
constant (``codec.TIMING_HOST_LINK_LOSS_MS``) and the same rule — loss is
declared when telemetry has been silent for **more than** the window,
and any telemetry frame clears the flag (the return value reports the
edge so the session can emit one event per episode). The muted-
heartbeat nuance the bridge applies (B6 re-raise) is deliberately not
mirrored: the console never owns the telemetry floor, so silence here
is reported as-is.

Frame rate is an exponential moving average of the instantaneous STATUS
arrival rate (``1 / inter-arrival gap``), so a steady 5 Hz stream
converges to ~5.0 without needing a sliding window.
"""

from __future__ import annotations

import threading
from dataclasses import dataclass

from arlobot.gen import codec

# Same frozen detector budget the bridge supervisor enforces (§3.2).
LINK_LOSS_S = codec.TIMING_HOST_LINK_LOSS_MS / 1000.0

# Telemetry class (0x2x, §4): any of these refreshes the loss detector
# (identical set to the bridge's, so both views agree on "the link is
# live").
_TELEMETRY_IDS = frozenset(
    {
        int(codec.MsgId.STATUS),
        int(codec.MsgId.ODOM),
        int(codec.MsgId.ENCODERS),
        int(codec.MsgId.SAMPLE),
    }
)


def is_telemetry(msg_id: int) -> bool:
    """Whether ``msg_id`` belongs to the telemetry class (§4)."""
    return int(msg_id) in _TELEMETRY_IDS


@dataclass(frozen=True)
class TelemetrySnapshot:
    """Immutable point-in-time view of the link's telemetry state."""

    latest_status: codec.StatusFields | None
    frame_rate_hz: float | None
    last_frame_time: float | None
    link_lost: bool
    last_pong_rtt_s: float | None


class TelemetryStore:
    """Lock-guarded latest-value store fed by the console reader thread.

    ``link_loss_s`` defaults to the frozen §3.2 host detector window;
    ``frame_rate_alpha`` is the EMA weight of a new STATUS sample.
    """

    def __init__(
        self,
        *,
        link_loss_s: float = LINK_LOSS_S,
        frame_rate_alpha: float = 0.3,
    ) -> None:
        self._lock = threading.Lock()
        self._link_loss_s = link_loss_s
        self._alpha = frame_rate_alpha
        self._status: codec.StatusFields | None = None
        self._frame_rate: float | None = None
        self._last_status_time: float | None = None
        self._last_frame_time: float | None = None
        self._link_lost = False
        self._last_pong_rtt_s: float | None = None

    # -- writer side (reader thread only) ---------------------------------

    def note_link_up(self, now: float) -> None:
        """Baseline a fresh session: the loss window starts here, and a
        stale ``link_lost`` flag from a previous session is cleared."""
        with self._lock:
            self._last_frame_time = now
            self._last_status_time = None
            self._frame_rate = None
            self._link_lost = False

    def record_status(self, fields: codec.StatusFields, now: float) -> bool:
        """Store the latest STATUS; returns True on a lost→live edge."""
        with self._lock:
            self._status = fields
            return self._note_frame(now, status_arrival=True)

    def record_telemetry(self, now: float) -> bool:
        """Refresh the loss window for non-STATUS telemetry; returns the
        lost→live edge (False when already live)."""
        with self._lock:
            return self._note_frame(now, status_arrival=False)

    def record_pong_rtt(self, rtt_s: float, now: float) -> None:
        """Store the most recent PING→PONG round trip (seconds)."""
        with self._lock:
            self._last_pong_rtt_s = rtt_s

    def note_link_down(self) -> None:
        """Force the loss flag on an observed link fault (no waiting for
        the silence window)."""
        with self._lock:
            self._link_lost = True

    def check_link_loss(self, now: float) -> bool:
        """Declare loss if the window has been exceeded; True on the
        up→lost edge only (one event per episode)."""
        with self._lock:
            if self._link_lost or self._last_frame_time is None:
                return False
            if now - self._last_frame_time <= self._link_loss_s:
                return False
            self._link_lost = True
            return True

    # -- reader side (any thread) ------------------------------------------

    def snapshot(self) -> TelemetrySnapshot:
        with self._lock:
            return TelemetrySnapshot(
                latest_status=self._status,
                frame_rate_hz=self._frame_rate,
                last_frame_time=self._last_frame_time,
                link_lost=self._link_lost,
                last_pong_rtt_s=self._last_pong_rtt_s,
            )

    @property
    def latest_status(self) -> codec.StatusFields | None:
        with self._lock:
            return self._status

    @property
    def frame_rate_hz(self) -> float | None:
        with self._lock:
            return self._frame_rate

    @property
    def last_frame_time(self) -> float | None:
        with self._lock:
            return self._last_frame_time

    @property
    def link_lost(self) -> bool:
        with self._lock:
            return self._link_lost

    @property
    def last_pong_rtt_s(self) -> float | None:
        with self._lock:
            return self._last_pong_rtt_s

    # -- internals ----------------------------------------------------------

    def _note_frame(self, now: float, *, status_arrival: bool) -> bool:
        """Update cadence + window bookkeeping; caller holds the lock."""
        recovered = self._link_lost
        self._link_lost = False
        self._last_frame_time = now
        if status_arrival:
            if self._last_status_time is not None:
                gap = now - self._last_status_time
                if gap > 0:
                    instant = 1.0 / gap
                    if self._frame_rate is None:
                        self._frame_rate = instant
                    else:
                        self._frame_rate = (
                            1.0 - self._alpha
                        ) * self._frame_rate + self._alpha * instant
            self._last_status_time = now
        return recovered
