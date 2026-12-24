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
binding action is safe by the session's own contract.

Focus model (tmux-style): ``Input`` swallows printable keys while focused
(spike finding), so ``Esc`` blurs the input line and only then do the
``a``/``d``/``g``/``r``/``t`` hotkeys reach the app bindings — see
:mod:`arlobot.tui.keys`.
"""

from __future__ import annotations

import argparse
import sys
import time
from collections.abc import Callable
from typing import ClassVar

from textual import work
from textual.app import App, ComposeResult
from textual.containers import Horizontal, Vertical
from textual.message import Message
from textual.reactive import reactive
from textual.widgets import Input, Static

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
from arlobot.link import TcpTransport

from .keys import kbd
from .repl import DRIVE_STREAM_WINDOW_S, ReplPane
from .status import StatusPane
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

    BINDINGS: ClassVar[list[tuple[str, str, str]]] = [
        ("q", "quit", "quit"),
        ("escape", "leave_input", "leave input"),
        ("a", "steer_left", "steer left"),
        ("d", "steer_right", "steer right"),
        ("g", "toggle_arm", "arm"),
        ("r", "reset_pose", "reset pose"),
        ("t", "toggle_scale", "scale"),
    ]

    #: teleop arm state shown in the footer (a4u.6 will drive it for real)
    armed = reactive(False)

    def __init__(
        self,
        session: ConsoleSession,
        *,
        endpoint: str | None = None,
        clock: Callable[[], float] = time.monotonic,
        auto_connect: bool = True,
    ) -> None:
        super().__init__()
        self.session = session
        self.endpoint = endpoint
        self._clock = clock
        self._auto_connect = auto_connect
        self._steer_w_rad_s = 0.0
        self._last_drive_send: float | None = None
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
                id="console-col",
            )
            with Vertical(id="right-stack"):
                yield StatusPane(self.session.store, clock=self._clock, id="status")
                yield TopDownPane(id="topdown")
        yield Static(self._keymap_text(), id="keymap")

    # -- lifecycle -----------------------------------------------------------

    def on_mount(self) -> None:
        # Reader-thread callbacks marshal in via post_message (thread-safe).
        self.session.subscribe(self._forward_event)
        if self._auto_connect:
            self._connect_link()

    def on_unmount(self) -> None:
        # Unsubscribe first so no post lands on a closing app; shutdown is
        # idempotent and bounded by the reader's poll timeout + join.
        self.session.unsubscribe(self._forward_event)
        self.session.shutdown()

    # -- link lifecycle (thread worker: the UI thread never blocks) ----------

    @work(thread=True, exclusive=True, group="link")
    def _connect_link(self) -> None:
        try:
            self.session.connect()
        except Exception as exc:  # noqa: BLE001 — report any connect failure
            self.post_message(LinkFailedMessage(str(exc)))

    def _forward_event(self, event: ConsoleEvent) -> None:
        """Session callback: runs on the reader thread, posts to the UI."""
        self.post_message(ConsoleEventMessage(event))

    # -- event handling (UI thread) -------------------------------------------

    def on_console_event_message(self, message: ConsoleEventMessage) -> None:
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
        elif event.kind is ConsoleEventKind.LINK_LOST:
            self.query_one("#status", StatusPane).refresh_view()
        elif event.kind is ConsoleEventKind.DISCONNECTED:
            self._on_disconnected(event.payload)
        elif event.kind is ConsoleEventKind.COMMAND_RESULT:
            # The REPL pane owns command results: it resolves the pending
            # marker with the shared CLI wording (ACK/NACK).
            self.query_one(ReplPane).note_command_result(event.payload)

    def on_link_failed_message(self, message: LinkFailedMessage) -> None:
        self.query_one("#conn-id", Static).update(
            f"[bold red]connect failed[/] {self._endpoint_text()}"
        )
        self._log(f"connect failed: {message.reason}")

    def _on_connected(self, ack: object) -> None:
        assert isinstance(ack, codec.HelloAckFields)
        self.query_one("#conn-id", Static).update(
            f"[green]connected[/] {self._endpoint_text()}"
        )
        self.query_one("#fw-id", Static).update(
            f"proto {ack.major}.{ack.minor} · fw {ack.fw_maj}.{ack.fw_min}."
            f"{ack.fw_patch} · board 0x{ack.board_id:08X} · git {ack.git_hash}"
        )
        self._log("HELLO ok")

    def _on_disconnected(self, reason: object) -> None:
        self.query_one("#conn-id", Static).update(
            f"[bold red]disconnected[/] {self._endpoint_text()}"
        )
        self._log(f"disconnected: {reason}")
        self.query_one("#status", StatusPane).refresh_view()

    # -- widgets helpers --------------------------------------------------------

    def _update_estop_banner(self) -> None:
        status = self.session.store.latest_status
        latched = status is not None and status.flags & int(
            codec.StatusFlag.ESTOP_LATCHED
        )
        self.query_one("#estop-banner", Static).set_class(bool(latched), "latched")

    def _log(self, line: str) -> None:
        self.query_one(ReplPane).write_line(line)

    def _endpoint_text(self) -> str:
        return self.endpoint or "local"

    def _conn_text(self) -> str:
        return f"arlobot console · {self._endpoint_text()}"

    def _keymap_text(self) -> str:
        arm = "[bold green]ARMED[/]" if self.armed else "[dim]disarmed[/]"
        return (
            f"{kbd('esc')} leave input · {kbd('a')}/{kbd('d')} steer · "
            f"{kbd('g')} arm · {kbd('r')} reset pose · {kbd('t')} scale · "
            f"{kbd('q')} quit · arm: {arm}"
        )

    def watch_armed(self, armed: bool) -> None:
        # The watcher also fires when the reactive first materializes (during
        # compose), before #keymap exists — treat "not there yet" as nothing
        # to update; compose renders the current value anyway.
        keymap = self.query("#keymap")
        if len(keymap):
            keymap.first(Static).update(self._keymap_text())

    # -- actions -------------------------------------------------------------

    def action_leave_input(self) -> None:
        """Esc: blur the input so printable hotkeys reach the bindings."""
        if isinstance(self.focused, Input):
            self.set_focus(None)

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

    def action_steer_left(self) -> None:
        self._steer(-0.5)

    def action_steer_right(self) -> None:
        self._steer(+0.5)

    def _steer(self, w_rad_s: float) -> None:
        """Latest-value teleop nudge (session slot; non-blocking)."""
        self._steer_w_rad_s = w_rad_s
        if self.armed and self.session.connected:
            self.session.send_cmd_vel(0.0, self._steer_w_rad_s)
            self._last_drive_send = self._clock()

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
        description="ArloBot operator console (Textual skeleton)",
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
