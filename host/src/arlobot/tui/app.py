"""app.py — the Textual console skeleton (three panes + link lifecycle).

Layout (CSS grid): a header (connection identity, HELLO/fw identity, and a
latching ESTOP banner), a left console column (the :class:`ReplPane` from
a4u.6: transcript log + command line), a right stack (the reactive
:class:`~arlobot.tui.status.StatusPane` over the a4u.8
:class:`~arlobot.tui.topdown.TopDownPane` dead-reckoning canvas), and a
footer keymap line carrying the arm state.

Link isolation (the a4u.5 rule): the UI thread never touches
``LinkClient``. The app drives the committed
:class:`~arlobot.console.ConsoleSession`, whose reader thread owns the
client; the blocking ``connect()`` runs in a Textual *thread worker*, and
the session's :class:`~arlobot.console.ConsoleEvent` callbacks — which fire
on the reader thread — are forwarded into the UI thread with
:meth:`App.post_message` (the one documented thread-safe Textual call).
The non-blocking command paths (``send_estop`` / ``send_cmd_vel`` /
``submit``) only enqueue onto the reader's slots, so calling them from a
binding action never blocks the UI thread — but they still require a live
link (``_require_client``), so every sending binding must first guard on
``session.connected`` and refuse with a log line rather than raise
(arlobot-gqmf: an unguarded Ctrl-E crashed the app while disconnected).
The unmount stop path (bead arlobot-47w9.4) follows the same rule:
``on_unmount`` hands the DRIVE-exit zero/IDLE pair to the session's
priority path (:meth:`~arlobot.console.session.ConsoleSession.submit_priority`)
and awaits each ACK *before* calling ``shutdown()`` — so the shutdown
purge can never eat them — with each wait bounded so a dead link cannot
hang the quit. No UI-thread code touches the client.

Focus model (tmux-style): ``Input`` swallows printable keys while focused
(spike finding), so ``Esc`` blurs focus (input *or* console log) and only
then do the ``d``/``g``/``r``/``t`` hotkeys reach the app bindings — see
:mod:`arlobot.tui.keys`. The teleop arrows are the exception: while DRIVE
is live they are claimed as app-level priority bindings and drive the
robot whatever has focus (the input and the console log both otherwise
eat them; see :meth:`ConsoleApp._watch_drive_active`).

Teleop (a4u.7): ``d`` toggles DRIVE (requires ARM; auto ``SET_MODE pid``,
back to IDLE on exit). Arrow keys feed the :class:`TeleopModel` held-key
set (deadline expiry, diagonals = two held arrows); a 10 Hz ticker
pushes the held-set command through the session's latest-value CMD_VEL
slot, and an empty held-set, a DRIVE exit, a link loss, or an ESTOP latch
sends an explicit zero. ``abort_teleop`` is the seam the ESTOP binding
calls after ``session.send_estop`` (priority slot).

Safety surface (a4u.9): the priority-bound Ctrl-E ESTOP fires in every
mode and focus state, estop-clear needs a two-press confirm, and the
motion verbs (``mode``/``cmd``) refuse while disarmed.
"""

from __future__ import annotations

import argparse
import math
import sys
import threading
import time
from collections import deque
from collections.abc import Callable
from typing import ClassVar

from textual import work
from textual.app import App, ComposeResult
from textual.binding import Binding
from textual.containers import Horizontal, Vertical
from textual.message import Message
from textual.reactive import reactive
from textual.widgets import Static

from arlobot.cli.main import (
    DEFAULT_CONNECT_TIMEOUT_S,
    EXIT_PRECONDITION,
    UsageError,
    resolve_endpoint,
)
from arlobot.console import (
    ConsoleEvent,
    ConsoleEventKind,
    ConsoleSession,
    PoseEstimator,
)
from arlobot.gen import codec
from arlobot.link import CommandResult, PortBusyError, TcpTransport, backoff_delays

from .keys import kbd
from .repl import DRIVE_STREAM_WINDOW_S, ReplPane

#: how long the first ESTOP-clear confirmation press stays valid
ESTOP_CONFIRM_WINDOW_S = 5.0
# While DRIVE idles, a zero-velocity CMD_VEL goes out at least this often
# so the sim's PID command timeout (ARLO_PID_CMD_TIMEOUT_MS, 2 s) never
# fires between maneuvers. Keep well under 2 s: the last keepalive must
# land before the timeout can arm.
DRIVE_KEEPALIVE_S = 1.0
from .status import StatusPane
from .teleop import (
    PRESETS,
    TICK_INTERVAL_S,
    ZERO,
    TeleopModel,
    TeleopReadout,
    Velocity,
)
from .topdown import TopDownPane


class ConsoleEventMessage(Message):
    """One :class:`~arlobot.console.ConsoleEvent` marshalled to the UI thread.

    Posted from the session's reader thread via ``App.post_message`` (the
    only thread-safe Textual entry point); the app handler then does all
    widget work on the UI thread.
    """

    def __init__(self, event: ConsoleEvent) -> None:
        self.event = event
        super().__init__()


class LinkFailedMessage(Message):
    """The connect worker's failure, marshalled to the UI thread."""

    def __init__(self, reason: str) -> None:
        self.reason = reason
        super().__init__()


class ReconnectWaitMessage(Message):
    """One auto-reconnect backoff slice, marshalled to the UI thread.

    Posted from the reconnect worker before each cancellable sleep slice
    so the conn line can show the attempt count and the remaining
    countdown without the UI thread touching the worker's state.
    """

    def __init__(self, attempt: int, seconds_left: int) -> None:
        self.attempt = attempt
        self.seconds_left = seconds_left
        super().__init__()


#: Granularity of the auto-reconnect backoff sleeps: the frozen ADR-0020
#: delays are slept in slices this long so a cancel ('c' or quit) lands
#: within one slice instead of up to the 5 s cap.
RECONNECT_SLICE_S = 1.0


#: Per-stop bound on the quit path's ACK wait. The reader's own send is
#: capped by the frozen §3.2 budget (100 ms × 1 + 3 retries = 400 ms for
#: these msg ids); the extra covers the reader noticing the hand-off
#: (one poll period) plus queue slack. Quit therefore never hangs on a
#: dead link, whatever the link does.
QUIT_STOP_ACK_BUDGET_S = 0.6


def _deliver_stop(
    session: ConsoleSession, msg_id: int, body: bytes, label: str
) -> list[str]:
    """Hand one stop command to the session reader and await its ACK.

    The command rides the session's priority path — the reader thread
    owns the ``LinkClient``, the UI thread never touches it — and the
    wait is bounded by ``QUIT_STOP_ACK_BUDGET_S``, so this can never
    hang the quit path. A NACK is a result rather than an exception, so
    it is turned into a failure line here; an exception (ACK timeout,
    link death, purge) is reported too.
    """
    try:
        handle = session.submit_priority(msg_id, body)
        result = handle.wait(QUIT_STOP_ACK_BUDGET_S)
    except Exception as exc:  # noqa: BLE001 — a stop failure must not block quit
        return [f"DRIVE stop on quit: {label} failed: {exc}"]
    if not result.ok:
        return [f"DRIVE stop on quit: {label} NACKed (code {result.nack_code})"]
    return []


class ConsoleApp(App[None]):
    """Three-pane console skeleton over a :class:`ConsoleSession`."""

    CSS = """
    #header {
        height: auto;
        padding: 0 1;
    }
    #conn-id { text-style: bold; }
    #estop-banner {
        visibility: hidden;
        content-align: center middle;
    }
    #estop-banner.latched {
        visibility: visible;
        color: $text;
        background: $error;
        text-style: bold;
    }
    #body { height: 1fr; layout: horizontal; }
    #console-col { width: 2fr; border: round $panel; }
    #console-log { height: 1fr; padding: 0 1; }
    #cmdline { width: 100%; }
    #right-stack { width: 1fr; border: round $panel; }
    #status { height: auto; padding: 0 1; }
    #topdown { height: 1fr; padding: 0 1; }
    #keymap { height: auto; padding: 0 1; }
    """

    BINDINGS: ClassVar[list[Binding | tuple[str, str, str]]] = [
        ("q", "quit", "quit"),
        ("escape", "leave_input", "leave input"),
        ("d", "toggle_drive", "drive"),
        # The teleop arrow bindings are claimed dynamically while DRIVE is
        # live (see _watch_drive_active): static app bindings lose to the
        # focused widget, and both focusable panes swallow arrows.
        ("1", "select_preset('1')", "preset 1"),
        ("2", "select_preset('2')", "preset 2"),
        ("3", "select_preset('3')", "preset 3"),
        ("g", "toggle_arm", "arm"),
        ("c", "reconnect", "reconnect"),
        # Safety bindings must beat every focused widget: the command-line
        # Input binds ctrl+e itself (cursor-to-end), and priority bindings
        # are checked at the App before the key is forwarded to the focus.
        Binding("ctrl+e", "estop", "ESTOP", priority=True),
        Binding("ctrl+shift+e", "estop_clear", "estop clear", priority=True),
        ("r", "reset_pose", "reset pose"),
        ("t", "toggle_scale", "scale"),
    ]

    #: teleop arm state shown in the footer (a4u.9 builds the full UI)
    armed = reactive(False)
    #: whether DRIVE mode is live (arrows drive the robot)
    drive_active = reactive(False)

    def __init__(
        self,
        session: ConsoleSession,
        *,
        endpoint: str | None = None,
        clock: Callable[[], float] = time.monotonic,
        auto_connect: bool = True,
        auto_reconnect: bool = True,
        teleop_tick_interval: float = TICK_INTERVAL_S,
        reconnect_slice_s: float = RECONNECT_SLICE_S,
        reconnect_wait: Callable[[float], bool] | None = None,
    ) -> None:
        super().__init__()
        self.session = session
        self.endpoint = endpoint
        self._clock = clock
        self._auto_connect = auto_connect
        # Auto-reconnect (bead arlobot-otdh): the cancel event stops the
        # backoff worker on 'c' (retry now) and on quit; ``_reconnecting``
        # guards against a second worker for the same link death. Tests
        # inject ``reconnect_wait`` to keep the backoff sleeps instant.
        self._auto_reconnect = auto_reconnect
        self._reconnect_slice_s = reconnect_slice_s
        self._reconnect_cancel = threading.Event()
        self._reconnecting = False
        if reconnect_wait is not None:
            self._reconnect_wait = reconnect_wait  # type: ignore[assignment]
        self._last_drive_send: float | None = None
        # Teleop (a4u.7): held-key model + 10 Hz ticker bookkeeping.
        # Tests pass a huge tick interval and drive _teleop_tick by hand.
        self._teleop = TeleopModel(clock)
        self._teleop_tick_interval = teleop_tick_interval
        self._teleop_ticker = None
        self._teleop_sending = False  # a nonzero command is live on the MCU
        # True once STATUS has reported PID mode since DRIVE was enabled.
        # Gates the mode-desync exit (see _sync_drive_mode) so the frame
        # still in flight after SET_MODE(pid) cannot end the drive.
        self._drive_pid_seen = False
        self._teleop_sends: deque[float] = deque(maxlen=64)  # send stamps, 1 Hz window
        self._teleop_last = Velocity(0.0, 0.0)
        # ESTOP-clear two-press confirm (a4u.9): stamp of the first press.
        self._estop_confirm_at: float | None = None
        #: a link connect attempt is in flight (worker thread); guards
        #: ``action_reconnect`` against double-connecting.
        self._link_pending = False
        # ESTOP latch state (a4u.9): the MCU's ESTOP_LATCHED flag is the
        # truth; the optimistic flag bridges the gap between sending an
        # ESTOP and the first STATUS that reflects it (frames already in
        # flight would otherwise flicker the latch off).
        self._estop_latched = False
        self._estop_optimistic = False
        # Host-side dead reckoning (a4u.8): fed from forwarded STATUS frames
        # on the UI thread only — pure math, no link access. The shared
        # injected clock keeps dt deterministic in tests.
        self._estimator = PoseEstimator(clock)

    # -- layout ------------------------------------------------------------

    def compose(self) -> ComposeResult:
        with Vertical(id="header"):
            yield Static(self._conn_text(), id="conn-id")
            yield Static("[dim]not connected[/]", id="fw-id")
            yield Static("ESTOP LATCHED", id="estop-banner")
        with Horizontal(id="body"):
            yield ReplPane(
                self.session,
                clock=self._clock,
                drive_stream_active=self._drive_stream_active,
                armed=lambda: self.armed,
                confirm_estop_clear=self._confirm_estop_clear,
                id="console-col",
            )
            with Vertical(id="right-stack"):
                yield StatusPane(
                    self.session.store,
                    clock=self._clock,
                    teleop=self.teleop_readout,
                    id="status",
                )
                yield TopDownPane(id="topdown")
        yield Static(self._keymap_text(), id="keymap")

    # -- lifecycle -----------------------------------------------------------

    def on_mount(self) -> None:
        # Reader-thread callbacks marshal in via post_message (thread-safe).
        self.session.subscribe(self._forward_event)
        if self._auto_connect:
            self._start_connect()

    def on_unmount(self) -> None:
        # Stop any pending auto-reconnect before anything else: the
        # worker must never touch the session once the app starts
        # closing (checked after every sleep slice and before connect).
        self._reconnect_cancel.set()
        # Stop new callbacks before shutting down the session. Messages
        # already queued may still be dispatched while the screen is removed.
        self.session.unsubscribe(self._forward_event)
        # A normal quit must stop motion exactly like an explicit DRIVE
        # exit (bead arlobot-47w9.4): the zero/IDLE pair has to reach the
        # wire *before* the link closes, so each stop is handed to the
        # session's reader and awaited here, before shutdown() purges
        # anything queued.
        failures = self._stop_motion_before_shutdown()
        if not self.session.shutdown():
            failures.append("session reader did not stop before the shutdown deadline")
        for line in failures:
            # The ReplPane transcript is gone by now: stderr is the only
            # channel that survives unmount.
            print(f"arlobot: {line}", file=sys.stderr)

    def _stop_motion_before_shutdown(self) -> list[str]:
        """Hand the DRIVE-exit zero/IDLE pair to the session reader.

        Returns the failure lines for the caller to report (empty when
        everything was ACKed or nothing needed stopping). Each stop
        rides the session's priority path (the reader executes it
        through the normal command path — the UI thread never touches
        the client) and is awaited before ``shutdown()`` runs, so the
        shutdown purge can never eat it. Each wait is bounded by
        ``QUIT_STOP_ACK_BUDGET_S``, so quitting can never hang on a
        dead link.
        """
        if not self.drive_active:
            return []
        if not self.session.connected:
            return []
        failures: list[str] = []
        if self._drive_pid_seen:
            # A sim that never confirmed PID cannot be PID-driving; the
            # zero would only earn a WRONG_MODE NACK (mirrors _exit_drive).
            failures.extend(
                _deliver_stop(
                    self.session,
                    int(codec.MsgId.CMD_VEL),
                    codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=0.0, w_rad_s=0.0)),
                    "zero CMD_VEL",
                )
            )
        # SET_MODE(IDLE) is the catch-all even when the zero was skipped.
        failures.extend(
            _deliver_stop(
                self.session,
                int(codec.MsgId.SET_MODE),
                codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.IDLE))),
                "SET_MODE idle",
            )
        )
        return failures

    # -- link lifecycle (thread worker: the UI thread never blocks) ----------

    @work(thread=True, exclusive=True, group="link")
    def _connect_link(self) -> None:
        try:
            self.session.connect()
        except Exception as exc:  # noqa: BLE001 — report any connect failure
            self.post_message(LinkFailedMessage(str(exc)))

    def _start_connect(self) -> None:
        """Kick a link connect attempt on the worker (UI thread entry).

        The pending flag is set here, before the worker is dispatched,
        so a second keypress cannot double-connect while ``connect()``
        (HELLO gate included) is still in flight. It clears in the two
        UI-thread handlers that report the attempt's outcome.
        """
        self._link_pending = True
        self._connect_link()

    # -- auto-reconnect (bead arlobot-otdh) ------------------------------------
    #
    # Safety policy (fixed): a reconnect restores the *link* only. Link
    # death forces the arm flag down alongside the existing silent DRIVE
    # teardown, so a restored link can never resume a stale drive intent:
    # the operator must re-arm (g) and re-enter DRIVE (d) explicitly.
    # PortBusyError is terminal (ADR-0026) and stops the loop with a
    # visible log line instead of hammering a port someone else holds.

    def _reconnect_wait(self, seconds: float) -> bool:
        """Sleep one backoff slice; True if cancelled (worker must stop).

        Tests inject ``reconnect_wait`` to make the sleeps instant or
        bound them to their own cancel event.
        """
        return self._reconnect_cancel.wait(seconds)

    def _start_auto_reconnect(self) -> None:
        """Kick the backoff reconnect worker after a link death.

        One worker per death: ``_reconnecting`` is set here on the UI
        thread before the worker is dispatched, so the DISCONNECTED that
        the worker's own shutdown publishes cannot start a second one.
        Suppressed when the initial connect was suppressed too
        (``auto_connect=False``) or when auto-reconnect is disabled
        (``auto_reconnect=False``).
        """
        if (
            self._reconnecting
            or self._link_pending
            or not self._auto_connect
            or not self._auto_reconnect
        ):
            return
        self._reconnecting = True
        self._reconnect_cancel.clear()
        self._auto_reconnect_link()

    @work(thread=True, exclusive=True, group="link")
    def _auto_reconnect_link(self) -> None:
        """Backoff loop: shut the dead session down, retry ``connect``.

        Runs on a worker thread. The ADR-0020 schedule comes from
        ``backoff_delays()`` (0.5 s → 1 s → 2 s, cap 5 s); each delay is
        slept in ≤ ``_reconnect_slice_s`` slices on the cancel event so
        'c' or quit lands within one slice, and the cancel flag is
        checked before every connect, after every slice, and after a
        completed connect (a quit that raced the HELLO gate). Before
        each slice the worker posts a :class:`ReconnectWaitMessage` so
        the conn line shows the attempt count and remaining countdown.
        """
        try:
            attempt = 0
            delays = backoff_delays()
            while True:
                if self._reconnect_cancel.is_set():
                    return
                # Idempotent: after LINK_LOST the reader is still alive
                # and owns the dead client; killing it is what publishes
                # the DISCONNECTED the UI shows.
                self.session.shutdown()
                self._link_pending = True
                try:
                    self.session.connect()
                    if self._reconnect_cancel.is_set():
                        # Quit (or 'c') raced the HELLO gate: tear the
                        # fresh link back down so nothing outlives the
                        # app or doubles up with the manual retry.
                        self.session.shutdown()
                    return  # CONNECTED event updates the conn line
                except PortBusyError as exc:
                    self.post_message(
                        LinkFailedMessage(f"port busy — auto-reconnect stopped: {exc}")
                    )
                    return
                except Exception:  # noqa: BLE001 — any failure retries
                    if self._reconnect_cancel.is_set():
                        return  # 'c' or quit took over mid-attempt
                finally:
                    self._link_pending = False
                attempt += 1
                remaining = next(delays)
                while remaining > 0:
                    if self._reconnect_cancel.is_set():
                        return
                    self.post_message(
                        ReconnectWaitMessage(attempt, math.ceil(remaining))
                    )
                    if self._reconnect_wait(min(remaining, self._reconnect_slice_s)):
                        return
                    remaining -= self._reconnect_slice_s
        finally:
            self._reconnecting = False

    def on_reconnect_wait_message(self, message: ReconnectWaitMessage) -> None:
        if not self.is_running:
            return
        self.query_one("#conn-id", Static).update(
            f"[bold yellow]reconnecting in {message.seconds_left}s[/] · "
            f"attempt {message.attempt}"
        )

    def _forward_event(self, event: ConsoleEvent) -> None:
        """Session callback: runs on the reader thread, posts to the UI."""
        self.post_message(ConsoleEventMessage(event))

    # -- event handling (UI thread) -------------------------------------------

    def on_console_event_message(self, message: ConsoleEventMessage) -> None:
        # Textual removes screen widgets before it dispatches app unmount.
        if not self.is_running:
            return
        event = message.event
        if event.kind is ConsoleEventKind.CONNECTED:
            self._on_connected(event.payload)
        elif event.kind is ConsoleEventKind.STATUS_UPDATED:
            status = event.payload
            assert isinstance(status, codec.StatusFields)
            self.query_one("#status", StatusPane).note_status(status)
            # Dead reckoning (a4u.8): integrate on the UI thread with the
            # injected clock, then hand the pose to the top-down pane.
            pose = self._estimator.update(status.v_meas, status.w_meas)
            self.query_one("#topdown", TopDownPane).note_pose(pose, status.v_meas)
            self._update_estop_banner()
            if self.drive_active:
                self._sync_drive_mode(int(status.mode))
        elif event.kind is ConsoleEventKind.LINK_LOST:
            self._on_link_lost()
        elif event.kind is ConsoleEventKind.DISCONNECTED:
            self._on_disconnected(event.payload)
        elif event.kind is ConsoleEventKind.COMMAND_RESULT:
            result = event.payload
            assert isinstance(result, CommandResult)
            if result.msg_id == int(codec.MsgId.ESTOP):
                # An ACKed ESTOP (e.g. the typed verb) holds the latch
                # until the MCU flag takes over; a NACK means the MCU
                # refused, so the optimistic bridge must not linger.
                self._estop_optimistic = result.ok
                self._update_estop_banner()
            elif result.ok and result.msg_id == int(codec.MsgId.ESTOP_CLEAR):
                # The MCU ACK is the release: it proves the robot
                # accepted the clear, sooner than the next STATUS flag.
                self._estop_optimistic = False
                self._update_estop_banner()
            elif (
                not result.ok
                and result.msg_id == int(codec.MsgId.SET_MODE)
                and self.drive_active
                and not self._drive_pid_seen
            ):
                # DRIVE entry was rejected (arlobot-47w9.15): the sim
                # refused PID (not armed, ESTOP, …), so the stick would
                # only ever earn WRONG_MODE NACKs. Drop DRIVE with the
                # reason instead of silently dead arrows.
                self._exit_drive("sim rejected PID mode", stop_commands=False)
            # The REPL pane owns command results: it resolves the pending
            # marker with the shared CLI wording (ACK/NACK).
            self.query_one(ReplPane).note_command_result(result)

    def on_link_failed_message(self, message: LinkFailedMessage) -> None:
        if not self.is_running:
            return
        self._link_pending = False
        self.query_one("#conn-id", Static).update(
            f"[bold red]connect failed[/] {self._endpoint_text()} · "
            f"press {kbd('c')} to retry"
        )
        self._log(f"connect failed: {message.reason}")
        self._refresh_keymap()

    def _on_connected(self, ack: object) -> None:
        assert isinstance(ack, codec.HelloAckFields)
        self._link_pending = False
        self.query_one("#conn-id", Static).update(
            f"[green]connected[/] {self._endpoint_text()}"
        )
        self.query_one("#fw-id", Static).update(
            f"proto {ack.major}.{ack.minor} · fw {ack.fw_maj}.{ack.fw_min}."
            f"{ack.fw_patch} · board 0x{ack.board_id:08X} · git {ack.git_hash}"
        )
        self._log("HELLO ok")
        self._refresh_keymap()

    def _on_link_lost(self) -> None:
        """Silence detected: surface it in the status pane immediately.

        A link loss also tears the drive stream down (no link means no
        commands): the ticker dies and the held set clears without
        attempting a zero — the MCU's own link-loss/CMD_VEL-timeout path
        covers the robot. The full teardown also runs on DISCONNECTED.
        """
        if self._teardown_drive_silently():
            self._log("DRIVE aborted: link lost")
        # Safety policy: a reconnect must never resume a stale drive
        # intent, so the arm flag drops with the link (re-arm with g).
        self.armed = False
        # The session's reader already flagged the loss in the store
        # (check_link_loss publishes LINK_LOST on the same edge), so a
        # re-render is all the status pane needs: it shows "● lost".
        self.query_one("#status", StatusPane).refresh_view()
        self._start_auto_reconnect()

    def _teardown_drive_silently(self) -> bool:
        """Drop the drive stream without touching the link.

        Used when the link itself is gone: no zero CMD_VEL, no SET_MODE
        (nothing could be sent); the MCU's own link-loss/CMD_VEL-timeout
        path stops the robot. Returns whether DRIVE was active.
        """
        if not self.drive_active:
            return False
        self.drive_active = False
        if self._teleop_ticker is not None:
            self._teleop_ticker.stop()
            self._teleop_ticker = None
        self._teleop.clear()
        self._teleop_sending = False
        return True

    def _on_disconnected(self, reason: object) -> None:
        # No link means no commands: tear the drive stream down without
        # trying to send zero/IDLE (the MCU link-loss path covers it).
        self._teardown_drive_silently()
        # Same safety policy as LINK_LOST: reconnect restores the link
        # only, so the arm flag never survives a disconnect.
        self.armed = False
        self.query_one("#conn-id", Static).update(
            f"[bold red]disconnected[/] {self._endpoint_text()} · "
            f"press {kbd('c')} to reconnect"
        )
        self._log(f"disconnected: {reason}")
        self._refresh_keymap()
        self.query_one("#status", StatusPane).refresh_view()
        self._start_auto_reconnect()

    # -- widgets helpers --------------------------------------------------------

    def _update_estop_banner(self) -> None:
        status = self.session.store.latest_status
        latched = bool(
            status is not None and status.flags & int(codec.StatusFlag.ESTOP_LATCHED)
        )
        # The MCU flag is the truth once it arrives; the optimistic flag
        # only bridges the in-flight window (STATUS frames queued before
        # the MCU processed the ESTOP must not flicker the latch off).
        if latched:
            self._estop_optimistic = False
        self._estop_latched = latched or self._estop_optimistic
        self.query_one("#estop-banner", Static).set_class(
            self._estop_latched, "latched"
        )
        if latched and self.drive_active:
            # An ESTOP seen in telemetry must preempt the drive stream at
            # once (a4u.9's binding reaches the same seam explicitly).
            self.abort_teleop("ESTOP latched")

    def _log(self, line: str) -> None:
        self.query_one(ReplPane).write_line(line)

    def _endpoint_text(self) -> str:
        return self.endpoint or "local"

    def _conn_text(self) -> str:
        return f"arlobot console · {self._endpoint_text()}"

    def _keymap_text(self) -> str:
        arm = "[bold green]ARMED[/]" if self.armed else "[dim]disarmed[/]"
        drive = "[bold cyan]DRIVE[/]" if self.drive_active else "[dim]drive[/]"
        reconnect = "" if self.session.connected else f"{kbd('c')} reconnect · "
        return (
            f"{kbd('esc')} leave input · {kbd('d')} drive · "
            f"{kbd('up')}{kbd('down')}{kbd('left')}{kbd('right')} steer · "
            f"{kbd('1')}/{kbd('2')}/{kbd('3')} preset · {kbd('g')} arm · "
            f"{kbd('r')} reset pose · {kbd('t')} scale · {reconnect}"
            f"{kbd('q')} quit · "
            f"arm: {arm} · {drive}"
        )

    def watch_armed(self, armed: bool) -> None:
        # The watcher also fires when the reactive first materializes (during
        # compose), before #keymap exists — treat "not there yet" as nothing
        # to update; compose renders the current value anyway.
        if not armed and self.drive_active:
            # Disarming while driving: DRIVE cannot outlive ARM.
            self._exit_drive("disarmed")
        self._refresh_keymap()

    def watch_drive_active(self, drive_active: bool) -> None:
        # Same compose-order caveat as watch_armed.
        if self.query("#keymap"):
            self._refresh_keymap()

    def _refresh_keymap(self) -> None:
        keymap = self.query("#keymap")
        if len(keymap):
            keymap.first(Static).update(self._keymap_text())

    # -- actions -------------------------------------------------------------

    def action_reconnect(self) -> None:
        """Retry the link after a drop or a failed connect (the 'c' key).

        After a link death the session still holds the dead client, so
        shut it down first (idempotent, and it publishes nothing once
        the link already died), then run the same worker the initial
        connect used. The MCU-side failsafes (CMD_VEL timeout, link-loss
        zero) already covered the robot when the link dropped, so a
        silent teardown here is safe.

        'c' always means *retry now*: it first cancels any pending
        auto-reconnect backoff (the worker wakes from its sleep slice
        and stops), then takes over with the manual connect worker.
        """
        self._reconnect_cancel.set()
        if self.session.connected or self._link_pending:
            return
        self.session.shutdown()
        self._log("reconnecting…")
        self._start_connect()

    def action_leave_input(self) -> None:
        """Esc: blur whatever holds focus so printable hotkeys reach bindings.

        Not just the command line: clicking the console log focuses it, and
        it scrolls on the arrows, so Esc must be able to release that too.
        """
        self.set_focus(None)

    def action_estop(self) -> None:
        """Ctrl-E: emergency stop, out-of-band ahead of the command queue.

        Bound app-level so it fires in every mode and focus state. The
        priority slot preempts any queued FIFO command (the queue being
        busy cannot delay it), then the teleop seam kills the drive
        stream. The MCU latches ESTOP until an explicit ESTOP_CLEAR (S10).

        Layered backstops behind this binding (S1): an explicit zero
        CMD_VEL is sent whenever the held-key set empties, the MCU stops
        a nonzero CMD_VEL after 2 s without refresh, and the MCU
        validates every payload (S11) — the binding is the fastest
        path, not the only one.

        While the link is down the send is refused with a log line
        (arlobot-gqmf): ``send_estop`` requires a live reader, and an
        exception here would tear down the app at the exact moment the
        operator reaches for the panic key. The MCU's own CMD_VEL
        timeout / link-loss path already covers the robot when there is
        no link, and the optimistic latch must not claim a stop the MCU
        never received.
        """
        if not self.session.connected:
            self._log("ESTOP refused: not connected (press c to reconnect)")
            return
        self.session.send_estop()
        self.abort_teleop("ESTOP binding")
        self._estop_optimistic = True  # until the MCU flag or an ACK lands
        self._update_estop_banner()
        self._log("ESTOP sent (priority slot) — latched until estop-clear")

    def action_estop_clear(self) -> None:
        """Ctrl+Shift+E: clear a latched ESTOP (two-press confirm, S10).

        Routed through the REPL verb so the key and the typed command
        share one confirm gate (the pane calls back into
        :meth:`_confirm_estop_clear`), with no second gate here.
        """
        self.query_one(ReplPane).submit_command("estop-clear")

    def _confirm_estop_clear(self) -> bool:
        """Two-press confirm gate for estop-clear, key or verb alike.

        The MCU latches ESTOP until an explicit ESTOP_CLEAR (S10), so
        releasing it must be deliberate: with a latch active the first
        press asks for confirmation and returns False; a second press
        within the window returns True and the caller forwards the verb
        through the FIFO (ACKed by the MCU, which clears the latch).
        """
        if not self._estop_latched:
            return True
        now = self._clock()
        if (
            self._estop_confirm_at is None
            or now - self._estop_confirm_at > ESTOP_CONFIRM_WINDOW_S
        ):
            self._estop_confirm_at = now
            self._log(
                f"ESTOP is latched: press Ctrl+Shift+E again within "
                f"{ESTOP_CONFIRM_WINDOW_S:.0f} s to confirm clearing"
            )
            return False
        self._estop_confirm_at = None
        return True

    def action_toggle_arm(self) -> None:
        self.armed = not self.armed

    def action_reset_pose(self) -> None:
        """r: zero the DR estimate and the trail (ODOM_CLEAR analog).

        Reaches the app through the Esc focus model (like a/d/g): the
        ``Input`` swallows printables while focused, so ``Esc`` first.
        """
        self.query_one("#topdown", TopDownPane).reset_pose(self._estimator.reset_pose())

    def action_toggle_scale(self) -> None:
        """t: flip the top-down pane between auto-fit and fixed scale."""
        self.query_one("#topdown", TopDownPane).toggle_scale()

    # -- teleop (a4u.7) --------------------------------------------------------

    def action_toggle_drive(self) -> None:
        """d: toggle DRIVE (requires ARM; auto SET_MODE pid / IDLE)."""
        if self.drive_active:
            self._exit_drive("drive toggled off")
            return
        if not self.armed:
            self._log("drive refused: not armed (press g)")
            return
        if not self.session.connected:
            self._log("drive refused: not connected")
            return
        self.session.submit(
            int(codec.MsgId.SET_MODE),
            codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))),
        )
        self.drive_active = True
        self._teleop_sending = False
        self._drive_pid_seen = False
        self._last_drive_send = self._clock()  # first keepalive due after one period
        self._teleop_ticker = self.set_interval(
            self._teleop_tick_interval, self._teleop_tick
        )
        self._log("DRIVE on (SET_MODE pid) — arrows drive, d exits")

    def _watch_drive_active(self, active: bool) -> None:
        """Claim or release the arrow keys as the drive stream starts/stops.

        While DRIVE is live the arrows are the control stick and must
        reach :meth:`action_teleop_key` whatever has focus. Both focus
        panes otherwise eat them before any app binding is consulted:
        the command line binds up/down to history and left/right to
        cursor motion, and the console log (RichLog) inherits
        ScrollView's four-way scroll bindings the moment it is clicked.
        Textual has no conditional bindings, so the claim is added on
        drive-on and dropped on drive-off via the reactive watcher (all
        drive-off paths — toggle, ESTOP, link loss — flip the reactive).

        Priority bindings are checked from the App down *before* the
        key is forwarded to the focus, so this beats every widget; the
        arrows are deliberately not claimed while DRIVE is off, so the
        input keeps its history and cursor editing.
        """
        for key in ("up", "down", "left", "right"):
            if active:
                self._bindings.bind(
                    key, f"teleop_key({key!r})", show=False, priority=True
                )
            else:
                self._bindings.key_to_bindings.pop(key, None)

    def action_teleop_key(self, key: str) -> None:
        """Arrow binding: refresh the held-set stamp, send immediately."""
        if not self.drive_active:
            return
        self._teleop.press(key)
        command = self._teleop.command()
        # Entry gate (arlobot-47w9.15): the session's CMD_VEL slot
        # outranks the FIFO, so steering sent before STATUS confirms PID
        # would overtake SET_MODE(pid) and hit a still-IDLE sim. The
        # held set keeps the key; the next tick after confirmation sends.
        if not command.is_zero and self._drive_pid_seen:
            self._teleop_sending = True
            self._send_vel(command)
        # Repaint now: the pane otherwise only re-renders on the next
        # STATUS frame, so the held indicator and command readout would
        # lag the keypress by up to a STATUS period (worse on slow links).
        self._refresh_teleop_status()

    def action_select_preset(self, key: str) -> None:
        """1/2/3: pick the (v, w) magnitude preset for the held set."""
        self._teleop.preset = key
        self._log(
            f"preset {key}: v={PRESETS[key].v_m_s} m/s w={PRESETS[key].w_rad_s} rad/s"
        )
        if self.drive_active and self._teleop.held:
            self._send_vel(self._teleop.command())
        self._refresh_teleop_status()

    def _teleop_tick(self) -> None:
        """10 Hz: expire the held set, refresh CMD_VEL (latest-value)."""
        if not self.drive_active:
            return
        self._teleop.expire()
        if self._teleop.held:
            if self._drive_pid_seen:  # entry gate, see action_teleop_key
                self._teleop_sending = True
                self._send_vel(self._teleop.command())
        elif self._teleop_sending:
            # Held-set just went empty: one explicit zero (MCU 2 s timeout
            # in protocol §5.2 stays the backstop, not the mechanism).
            self._teleop_sending = False
            self._send_vel(ZERO)
            self._refresh_teleop_status()
        elif self._drive_pid_seen and self._clock() - (
            self._last_drive_send or 0.0
        ) >= (DRIVE_KEEPALIVE_S):
            # Idle in DRIVE: keep the sim's PID command timeout fed with a
            # zero-velocity keepalive, so pausing between maneuvers never
            # drops the robot out of PID (the sim would ramp to zero and
            # exit, leaving the TUI claiming a dead DRIVE). If this host
            # dies the keepalive dies with it and the sim's timeout still
            # brakes the robot — the safety backstop is unchanged.
            self._send_vel(ZERO)

    def _refresh_teleop_status(self) -> None:
        """Re-render the status pane's teleop row on the UI thread.

        The pane's held-key and v_cmd/w_cmd fields come from
        ``teleop_readout()`` at repaint time, and repaints otherwise
        happen only when a STATUS frame arrives (or the 1 Hz age tick).
        Keypresses must not wait for that cadence to be shown.
        """
        self.query_one("#status", StatusPane).refresh_view()

    def _send_vel(self, velocity: Velocity) -> None:
        """Push one command through the session's latest-value slot."""
        if not self.session.connected:
            return
        self.session.send_cmd_vel(velocity.v_m_s, velocity.w_rad_s)
        now = self._clock()
        self._teleop_sends.append(now)
        self._teleop_last = velocity
        self._last_drive_send = now  # keeps the ReplPane drive-stream notice

    def _exit_drive(self, reason: str, *, stop_commands: bool = True) -> None:
        """Leave DRIVE: stop the ticker, zero the command, back to IDLE.

        ``stop_commands=False`` skips the zero CMD_VEL and SET_MODE(IDLE)
        for the one path where the sim is already out of PID (mode
        desync, see :meth:`_sync_drive_mode`): re-sending there is at
        best a no-op and at worst WRONG_MODE NACK noise.
        """
        was_active = self.drive_active
        self.drive_active = False
        if self._teleop_ticker is not None:
            self._teleop_ticker.stop()
            self._teleop_ticker = None
        self._teleop.clear()
        self._teleop_sending = False
        if was_active and stop_commands and self.session.connected:
            if self._drive_pid_seen:
                # A sim that never confirmed PID cannot be PID-driving;
                # the zero would only earn a WRONG_MODE NACK. The
                # SET_MODE(IDLE) below is the catch-all either way.
                self._send_vel(ZERO)
            self.session.submit(
                int(codec.MsgId.SET_MODE),
                codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.IDLE))),
            )
        if was_active:
            self._log(f"DRIVE off ({reason})")

    def _sync_drive_mode(self, mode: int) -> None:
        """End DRIVE when the sim has left PID on its own.

        The sim exits PID → IDLE by itself after ARLO_PID_CMD_TIMEOUT_MS
        (2 s) without an accepted CMD_VEL, and ESTOP drops it too, but
        ``drive_active`` is a local toggle: without this sync a paused
        drive silently froze — arrows kept pushing CMD_VEL the sim
        rejected (WRONG_MODE), while the footer still claimed DRIVE.
        The ``_drive_pid_seen`` gate ignores the IDLE frames still in
        flight right after SET_MODE(pid), so drive-on cannot be undone
        by its own echo.
        """
        if mode == int(codec.Mode.PID):
            self._drive_pid_seen = True
        elif self._drive_pid_seen:
            self._exit_drive(
                "sim left PID mode (command timeout or estop)",
                stop_commands=False,
            )

    def abort_teleop(self, reason: str) -> None:
        """ESTOP seam for a4u.9: kill the drive stream immediately.

        a4u.9's Ctrl-E binding calls ``session.send_estop()`` (priority
        slot preempts the FIFO) and then this: the held set and ticker die
        at once and a zero CMD_VEL is pushed best-effort, but no SET_MODE
        is sent — ESTOP itself forces IDLE on the MCU.
        """
        if self.drive_active:
            self.drive_active = False
            if self._teleop_ticker is not None:
                self._teleop_ticker.stop()
                self._teleop_ticker = None
            self._teleop.clear()
            self._teleop_sending = False
            self._send_vel(ZERO)
            self._log(f"DRIVE aborted ({reason})")

    def teleop_readout(self) -> TeleopReadout | None:
        """Status-pane teleop row, or None when DRIVE is off."""
        if not self.drive_active:
            return None
        now = self._clock()
        sends = sum(1 for t in self._teleop_sends if now - t <= 1.0)
        status = self.session.store.latest_status
        return TeleopReadout(
            v_cmd=self._teleop_last.v_m_s,
            w_cmd=self._teleop_last.w_rad_s,
            v_meas=None if status is None else status.v_meas,
            w_meas=None if status is None else status.w_meas,
            send_hz=float(sends),
            drops=self.session.cmd_vel_drops,
            held=self._teleop.held,
        )

    def _drive_stream_active(self) -> bool:
        """Whether a steering CMD_VEL is recent enough that the MCU is
        still being driven (within the §4 command-timeout window)."""
        return (
            self._last_drive_send is not None
            and self._clock() - self._last_drive_send < DRIVE_STREAM_WINDOW_S
        )


def build_parser() -> argparse.ArgumentParser:
    """Standalone parser mirroring the ``arlo`` connection flags."""
    parser = argparse.ArgumentParser(
        prog="arlo-tui",
        description="Arlobot operator console (Textual skeleton)",
    )
    conn = parser.add_argument_group("connection")
    conn.add_argument("--tcp", metavar="HOST:PORT", help="connect to HOST:PORT")
    conn.add_argument(
        "--port",
        type=int,
        metavar="N",
        help="connect to 127.0.0.1:N (sim loopback shorthand)",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    """``python -m arlobot.tui`` entry point: parse flags, open the app."""
    args = build_parser().parse_args(argv)
    try:
        host, port = resolve_endpoint(args)
    except UsageError as exc:
        print(f"arlo-tui: error: {exc}", file=sys.stderr)
        return EXIT_PRECONDITION

    def transport_factory() -> TcpTransport:
        return TcpTransport.connect(host, port, DEFAULT_CONNECT_TIMEOUT_S)

    session = ConsoleSession(transport_factory)
    ConsoleApp(session, endpoint=f"{host}:{port}").run()
    return 0
