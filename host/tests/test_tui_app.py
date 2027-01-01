"""test_tui_app.py — Textual snapshot + behavior tests for the console skeleton.

Scripted-fake pattern from ``test_console_session.py``: a frozen
:class:`FakeClock` plus an MCU-twin :class:`FakeTransport` wrapped in a
real :class:`~arlobot.console.ConsoleSession`, so the app under test
exercises its real event plumbing (reader thread → post_message →
widgets) without a link or simulator.

Snapshot determinism comes from three choices: the injected clock is
frozen (last-frame age never drifts between runs), no widget takes focus
(no cursor blink in the SVG), and status content only changes when the
test appends a frame to the transport script.

Skips cleanly when textual or the snapshot plugin is not installed (the
tui extra is optional).
"""

from __future__ import annotations

import asyncio
import threading
import time
from collections.abc import Callable

import pytest

pytest.importorskip("textual")
pytest.importorskip("pytest_textual_snapshot")

from arlobot.console import ConsoleEvent, ConsoleEventKind, ConsoleSession
from arlobot.gen import codec
from arlobot.link import (
    CommandResult,
    LinkLost,
    PortBusyError,
    ReadTimeout,
    TcpTransport,
)
from arlobot.tui.app import ConsoleApp, LinkFailedMessage, main
from arlobot.tui.repl import ReplPane
from arlobot.tui.status import StatusPane
from bridge_fakes import FakeClock, FakeTransport
from textual.widgets import Input, Static

POLL_TIMEOUT_S = 0.001  # keep the fake reader loop responsive


class QuietTransport(FakeTransport):
    """FakeTransport that idles instead of hot-spinning on an empty script.

    The plain fake raises ``ReadTimeout`` immediately, so the session
    reader thread spins at full CPU while the app is up; in a full-suite
    run that starves timing-sensitive tests (e.g. the loopback golden-
    vector session test) elsewhere in the file order.
    """

    def read(self, timeout: float) -> bytes:
        if not self.script and not self.pending:
            time.sleep(max(timeout, 0.001))
        return super().read(timeout)


def status_frame(
    *,
    mode: int = 0,
    flags: int = 0,
    v_meas: float = 0.0,
    w_meas: float = 0.0,
    uptime_ms: int = 1000,
    packet_number: int = 0,
    resync_count: int = 0,
) -> bytes:
    """One scripted STATUS frame (frozen values → deterministic renders)."""
    body = codec.status_encode(
        codec.StatusFields(
            mode=mode,
            flags=flags,
            cmd_age_ms=0,
            v_cmd=0.0,
            w_cmd=0.0,
            v_meas=v_meas,
            w_meas=w_meas,
            uptime_ms=uptime_ms,
            packet_number=packet_number,
            resync_count=resync_count,
        )
    )
    return codec.frame_encode(int(codec.MsgId.STATUS), 0, body)


class Setup:
    """App + session over a scripted fake, with the transport exposed."""

    def __init__(
        self,
        *,
        auto_connect: bool = True,
        auto_reconnect: bool = True,
        reconnect_wait: Callable[[float], bool] | None = None,
    ) -> None:
        self.clock = FakeClock()
        self.transports: list[FakeTransport] = []
        #: exceptions the transport factory raises, in order (one per
        #: failed connect attempt); empty means every attempt succeeds.
        self.fail_queue: list[BaseException] = []

        def factory() -> QuietTransport:
            if self.fail_queue:
                raise self.fail_queue.pop(0)
            transport = QuietTransport()
            self.transports.append(transport)
            return transport

        self.session = ConsoleSession(
            factory, clock=self.clock, poll_timeout=POLL_TIMEOUT_S
        )
        self.app = ConsoleApp(
            self.session,
            endpoint="sim.test:9000",
            clock=self.clock,
            auto_connect=auto_connect,
            auto_reconnect=auto_reconnect,
            reconnect_wait=reconnect_wait,
        )

    @property
    def transport(self) -> FakeTransport:
        return self.transports[-1]

    def push_status(self, frame: bytes) -> None:
        """Queue one STATUS frame for the reader thread to ingest."""
        self.transport.script.append(frame)


async def wait_for(predicate, what: str, timeout: float = 3.0) -> None:
    """Poll ``predicate`` cooperatively until true (reader-thread events land)."""
    deadline = time.monotonic() + timeout
    while not predicate():
        if time.monotonic() > deadline:
            raise AssertionError(f"timed out waiting for {what}")
        await asyncio.sleep(0.005)


async def connected(setup: Setup, pilot) -> None:
    """Drive the app to a connected state (UI thread has seen CONNECTED)."""
    await wait_for(lambda: setup.session.connected, "session connect")
    await wait_for(
        lambda: "connected" in plain(setup.app.query_one("#conn-id", Static)),
        "connected header",
    )
    await pilot.pause()
    await pilot.pause()


def plain(widget: Static) -> str:
    """Raw content string of a Static ('' if unset)."""
    content = widget.content
    return "" if content is None else str(content)


# -- snapshot tests -----------------------------------------------------------


def test_initial_layout_disconnected(snap_compare):
    """Pre-connect skeleton: header, console column, status, keymap."""
    setup = Setup(auto_connect=False)
    assert snap_compare(setup.app)


def test_snapshot_connected(snap_compare):
    """Connected header (HELLO/fw identity) + populated status pane."""
    setup = Setup()

    async def run_before(pilot) -> None:
        await connected(setup, pilot)
        setup.push_status(
            status_frame(mode=1, v_meas=0.42, w_meas=-0.10, packet_number=7)
        )
        pane = pilot.app.query_one("#status", StatusPane)
        await wait_for(
            lambda: pane.snapshot is not None
            and pane.snapshot.latest_status is not None,
            "status ingest",
        )
        # Settle: the reactive repaint schedules a layout refresh; the
        # screenshot must land after it (matters under full-suite load).
        await pilot.pause()
        await pilot.pause()

    assert snap_compare(setup.app, run_before=run_before)


def test_snapshot_estop_latch_banner(snap_compare):
    """ESTOP_LATCHED|FW_FAULT STATUS raises the header banner."""
    setup = Setup()
    latched = int(codec.StatusFlag.ESTOP_LATCHED | codec.StatusFlag.FW_FAULT)

    async def run_before(pilot) -> None:
        await connected(setup, pilot)
        setup.push_status(status_frame(mode=1, flags=latched))
        banner = pilot.app.query_one("#estop-banner", Static)
        await wait_for(lambda: "latched" in banner.classes, "banner latch")
        # Settle: the banner's visibility change reflows the header.
        await pilot.pause()
        await pilot.pause()

    assert snap_compare(setup.app, run_before=run_before)


def test_snapshot_link_loss_dot(snap_compare):
    """Silence past the loss window flips the health dot to red 'lost'.

    auto-reconnect off: the reconnect would re-run HELLO, which clears
    the store's loss flag (note_link_up) and would flip the dot back.
    """
    from arlobot.console.telemetry import LINK_LOSS_S

    setup = Setup(auto_reconnect=False)

    async def run_before(pilot) -> None:
        await connected(setup, pilot)
        setup.push_status(status_frame(packet_number=3))
        pane = pilot.app.query_one("#status", StatusPane)
        await wait_for(
            lambda: pane.snapshot is not None
            and pane.snapshot.latest_status is not None,
            "first status",
        )
        setup.clock.advance(LINK_LOSS_S + 0.4)
        # Wait on the *pane's* reactive, not just the store flag: the store
        # flips on the reader thread, and the screenshot must land only
        # after the UI thread has handled the LINK_LOST event.
        await wait_for(
            lambda: pane.snapshot is not None and pane.snapshot.link_lost,
            "link-loss in pane",
        )
        await pilot.pause()
        await pilot.pause()

    assert snap_compare(setup.app, run_before=run_before)


# -- behavior tests (run_test pilot, no screenshots) ---------------------------


async def _estop_banner_latches_and_clears():
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        banner = setup.app.query_one("#estop-banner", Static)
        assert "latched" not in banner.classes

        setup.push_status(status_frame(flags=int(codec.StatusFlag.ESTOP_LATCHED)))
        await wait_for(lambda: "latched" in banner.classes, "banner latch")

        setup.push_status(status_frame(flags=0))
        await wait_for(lambda: "latched" not in banner.classes, "banner clear")


def test_estop_banner_latches_and_clears():
    asyncio.run(_estop_banner_latches_and_clears())


async def _esc_focus_model_hotkeys():
    """Input swallows printables; Esc blurs so a/d/g reach the bindings."""
    setup = Setup(auto_connect=False)
    async with setup.app.run_test() as pilot:
        cmdline = setup.app.query_one("#cmdline", Input)
        cmdline.focus()
        await pilot.press("a")
        assert cmdline.value == "a"  # swallowed by the Input (spike finding)
        assert setup.app.armed is False

        await pilot.press("escape")
        assert setup.app.focused is None

        await pilot.press("g")
        assert setup.app.armed is True
        assert "ARMED" in plain(setup.app.query_one("#keymap", Static))


def test_esc_focus_model_hotkeys():
    asyncio.run(_esc_focus_model_hotkeys())


async def _connect_failure_reported_in_header():
    def factory() -> FakeTransport:
        raise OSError("connection refused")

    session = ConsoleSession(factory, clock=FakeClock(), poll_timeout=POLL_TIMEOUT_S)
    app = ConsoleApp(session, endpoint="1.2.3.4:5678")
    async with app.run_test() as pilot:
        await wait_for(
            lambda: "connect failed" in plain(app.query_one("#conn-id", Static)),
            "connect-failure header",
        )
        await pilot.pause()
        assert "connection refused" in "\n".join(app.query_one(ReplPane).lines)


def test_connect_failure_reported_in_header():
    asyncio.run(_connect_failure_reported_in_header())


async def _reconnect_key_reopens_dead_link():
    """'c' after a link death tears the dead session down and retries
    the link (bead arlobot-82ta: arrows were dead until TUI restart).

    auto-reconnect off: this pins the manual 'c' path in isolation.
    """
    setup = Setup(auto_reconnect=False)
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        setup.transport.script.append(LinkLost("peer gone"))
        await wait_for(lambda: not setup.session.connected, "reader exit")
        await pilot.pause()
        header = plain(setup.app.query_one("#conn-id", Static))
        assert "disconnected" in header
        await pilot.press("escape")  # blur the REPL input: 'c' is a hotkey
        await pilot.press("c")
        assert len(setup.transports) == 2  # a fresh transport was opened
        assert setup.transports[0].closed
        await wait_for(lambda: setup.session.connected, "reconnect")
        await wait_for(
            lambda: "disconnected"
            not in plain(setup.app.query_one("#conn-id", Static)),
            "connected header after reconnect",
        )


def test_reconnect_key_reopens_dead_link():
    asyncio.run(_reconnect_key_reopens_dead_link())


async def _reconnect_key_noop_while_connected():
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        await pilot.press("escape")
        await pilot.press("c")
        await pilot.pause()
        assert len(setup.transports) == 1  # nothing re-opened
        assert setup.session.connected


def test_reconnect_key_noop_while_connected():
    asyncio.run(_reconnect_key_noop_while_connected())


# -- auto-reconnect with backoff (bead arlobot-otdh) ---------------------------


async def _auto_reconnect_restores_link_without_rearming():
    """Link death → the worker reconnects on its own, but the arm flag
    and DRIVE stay down: a reconnect restores the link only, and the
    new link sees no drive traffic (safety policy)."""
    setup = Setup(reconnect_wait=lambda _s: False)  # backoff sleeps are instant
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        # Drive for real: arm, enter DRIVE, confirm PID on telemetry.
        setup.app.armed = True
        await pilot.press("escape")  # blur the REPL input: hotkeys are app-level
        await pilot.press("d")
        await wait_for(lambda: setup.app.drive_active, "DRIVE on")
        setup.push_status(status_frame(mode=int(codec.Mode.PID)))
        await wait_for(lambda: setup.app._drive_pid_seen, "PID confirmed")

        dead = setup.transport
        dead.script.append(LinkLost("peer gone"))
        await wait_for(lambda: len(setup.transports) == 2, "auto-reconnect attempt")
        await wait_for(lambda: setup.session.connected, "reconnected")
        await wait_for(
            lambda: "disconnected"
            not in plain(setup.app.query_one("#conn-id", Static)),
            "connected header after auto-reconnect",
        )
        # Safety policy: the operator must re-arm and re-enter DRIVE.
        assert setup.app.armed is False
        assert setup.app.drive_active is False
        # Wire truth on the fresh link: no drive traffic may resume there.
        fresh = setup.transports[1]
        assert not written_msgs(fresh, int(codec.MsgId.CMD_VEL))
        assert not written_msgs(fresh, int(codec.MsgId.SET_MODE))


def test_auto_reconnect_restores_link_without_rearming():
    asyncio.run(_auto_reconnect_restores_link_without_rearming())


async def _auto_reconnect_backoff_visible_until_port_busy_stops_it():
    """Failed attempts show the attempt count and countdown on the conn
    line, the ADR-0020 delays grow, and PortBusyError is terminal
    (ADR-0026): the loop stops with a visible log line."""
    parked = threading.Event()
    release = threading.Event()
    delays: list[float] = []

    def wait(seconds: float) -> bool:
        delays.append(seconds)
        if len(delays) == 2:  # park mid-backoff so the UI state is observable
            parked.set()
            release.wait(5.0)
        return False

    setup = Setup(reconnect_wait=wait)
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        setup.fail_queue.extend([ReadTimeout("dead"), ReadTimeout("dead")])
        setup.fail_queue.append(PortBusyError("port busy"))
        setup.transport.script.append(LinkLost("peer gone"))
        await wait_for(lambda: parked.is_set(), "second backoff sleep")
        await wait_for(
            lambda: "attempt 2" in plain(setup.app.query_one("#conn-id", Static)),
            "attempt-2 countdown on the conn line",
        )
        assert "reconnecting" in plain(setup.app.query_one("#conn-id", Static))
        release.set()
        await wait_for(
            lambda: any("port busy" in line for line in transcript(setup.app)),
            "terminal port-busy log line",
        )
        # ADR-0020 schedule, slept in full (slices are 1 s here).
        assert delays == [0.5, 1.0]
        # Terminal: no further attempts, and the failing factory never
        # opened a transport.
        assert len(setup.transports) == 1
        assert not setup.session.connected
        assert "connect failed" in plain(setup.app.query_one("#conn-id", Static))


def test_auto_reconnect_backoff_visible_until_port_busy_stops_it():
    asyncio.run(_auto_reconnect_backoff_visible_until_port_busy_stops_it())


async def _auto_reconnect_cancelled_by_c_retries_immediately():
    """'c' during a pending backoff abandons the wait and retries now:
    exactly one attempt ends up in flight."""
    setup = Setup(
        reconnect_wait=lambda s: setup.app._reconnect_cancel.wait(2.0),
    )
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        setup.fail_queue.append(ReadTimeout("nope"))  # first auto attempt fails
        setup.transport.script.append(LinkLost("peer gone"))
        await wait_for(
            lambda: "attempt 1" in plain(setup.app.query_one("#conn-id", Static)),
            "backoff countdown",
        )
        await pilot.press("escape")
        await pilot.press("c")
        await wait_for(lambda: setup.session.connected, "manual reconnect via c")
        await wait_for(
            lambda: "disconnected"
            not in plain(setup.app.query_one("#conn-id", Static)),
            "connected header after c",
        )
        # The worker woke on the cancel and stopped: only 'c' opened a
        # second transport, and it is the live one.
        await asyncio.sleep(0.05)
        assert len(setup.transports) == 2
        assert setup.transports[0].closed


def test_auto_reconnect_cancelled_by_c_retries_immediately():
    asyncio.run(_auto_reconnect_cancelled_by_c_retries_immediately())


async def _quit_during_backoff_exits_cleanly():
    """Quit while a backoff sleep is pending: the worker wakes on the
    cancel event set by on_unmount and never touches the session again."""
    setup = Setup(
        reconnect_wait=lambda s: setup.app._reconnect_cancel.wait(30.0),
    )
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        setup.fail_queue.append(ReadTimeout("nope"))
        setup.transport.script.append(LinkLost("peer gone"))
        await wait_for(
            lambda: "attempt 1" in plain(setup.app.query_one("#conn-id", Static)),
            "backoff countdown",
        )
        await pilot.press("q")
    # Clean exit: no reconnect behind the closing app, no leaked link.
    assert len(setup.transports) == 1
    assert not setup.session.connected
    assert setup.transport.closed


def test_quit_during_backoff_exits_cleanly():
    asyncio.run(_quit_during_backoff_exits_cleanly())


async def _app_exit_shuts_down_session():
    """on_unmount must stop the reader thread (no leaked threads)."""
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        assert setup.session.connected
    await wait_for(lambda: not setup.session.connected, "reader join")
    assert setup.transport.closed


def test_app_exit_shuts_down_session():
    asyncio.run(_app_exit_shuts_down_session())


async def _quit_stops_motion_through_the_session_reader(capsys):
    """The quit stop pair rides the session's priority path (bead
    arlobot-pfzn): the reader thread — never the UI thread — puts the
    zero/IDLE pair on the wire, it serializes behind the command the
    reader is already executing, and both ACKs land before shutdown()."""
    import threading

    class SlowAckGateTransport(QuietTransport):
        """QuietTransport that parks the read after a gated write for a
        short real-time delay: the reader stays provably busy while the
        quit path hands off the stop pair."""

        def __init__(self, gate_msg_id: int) -> None:
            super().__init__()
            self.gate_msg_id = gate_msg_id
            self.gate_armed = False
            self.entered = threading.Event()

        def write(self, data: bytes) -> None:
            super().write(data)
            try:
                frame = codec.frame_decode(data)
            except codec.CodecError:
                return
            if frame.msg_id == self.gate_msg_id:
                self.gate_armed = True

        def read(self, timeout: float) -> bytes:
            if self.gate_armed:
                self.gate_armed = False
                self.entered.set()
                time.sleep(0.15)  # slow ACK: the reader stays mid-command
            return super().read(timeout)

    clock = FakeClock()
    transports: list[SlowAckGateTransport] = []

    def factory() -> SlowAckGateTransport:
        t = SlowAckGateTransport(int(codec.MsgId.ODOM_CLEAR))
        transports.append(t)
        return t

    session = ConsoleSession(factory, clock=clock, poll_timeout=POLL_TIMEOUT_S)
    app = ConsoleApp(session, endpoint="sim.test:9000", clock=clock)
    async with app.run_test() as pilot:
        await wait_for(lambda: session.connected, "connect")
        app.armed = True
        await pilot.press("escape")  # blur the REPL input: hotkeys are app-level
        await pilot.press("d")
        await wait_for(lambda: app.drive_active, "DRIVE on")
        transports[0].script.append(status_frame(mode=int(codec.Mode.PID)))
        await wait_for(lambda: app._drive_pid_seen, "PID confirmed")
        # Busy the reader: it parks inside this FIFO command's ACK wait,
        # so the quit stops queue for the reader instead of racing it.
        session.submit(int(codec.MsgId.ODOM_CLEAR))
        assert transports[0].entered.wait(10.0), "reader never parked"
        await pilot.press("q")
    # Textual runs the app's unmount during run_test teardown: the quit
    # stop pair must have reached the wire there, before shutdown() and
    # the transport close.
    await wait_for(lambda: not session.connected, "quit shutdown")
    transport = transports[0]
    assert transport.closed
    # Wire truth: the full stop pair reached the link, in DRIVE-exit
    # order, after the command the reader was already executing. The
    # IDLE write is identified by its body — drive-on sent SET_MODE(PID)
    # under the same msg id earlier.
    odom_at = first_written_index(transport, int(codec.MsgId.ODOM_CLEAR))
    zero_at = first_written_index(transport, int(codec.MsgId.CMD_VEL))
    idle_at = next(
        i
        for i, raw in enumerate(transport.written)
        if codec.frame_decode(raw).msg_id == int(codec.MsgId.SET_MODE)
        and codec.set_mode_decode(codec.frame_decode(raw).body).mode
        == int(codec.Mode.IDLE)
    )
    assert odom_at < zero_at < idle_at
    # Both stops were ACKed before shutdown(): no failure lines on stderr.
    assert "DRIVE stop on quit" not in capsys.readouterr().err


def test_quit_stops_motion_through_the_session_reader(capsys):
    asyncio.run(_quit_stops_motion_through_the_session_reader(capsys))


@pytest.mark.parametrize("event_type", ["command_result", "link_failed"])
def test_late_events_during_screen_teardown(event_type):
    async def run():
        setup = Setup()

        class TeardownApp(ConsoleApp):
            def __init__(self):
                super().__init__(setup.session, clock=setup.clock)
                self.event_handled = asyncio.Event()

            def on_console_event_message(self, message):
                try:
                    super().on_console_event_message(message)
                finally:
                    if message.event.kind is ConsoleEventKind.COMMAND_RESULT:
                        self.event_handled.set()

            def on_link_failed_message(self, message):
                try:
                    super().on_link_failed_message(message)
                finally:
                    self.event_handled.set()

            async def _close_all(self):
                await self.query_one("#body").remove()
                if event_type == "command_result":
                    self.session.events.publish(
                        ConsoleEvent(
                            ConsoleEventKind.COMMAND_RESULT,
                            CommandResult(msg_id=int(codec.MsgId.CMD_VEL), seq=31),
                        )
                    )
                else:
                    self.post_message(LinkFailedMessage("late connection failure"))
                try:
                    await asyncio.wait_for(self.event_handled.wait(), timeout=3.0)
                finally:
                    await super()._close_all()

        setup.app = TeardownApp()
        async with setup.app.run_test() as pilot:
            await connected(setup, pilot)
        assert setup.app.event_handled.is_set()
        assert not setup.session.connected
        assert setup.transport.closed

    asyncio.run(run())


# -- CLI entry point (--tcp / --port) -------------------------------------------


def _stub_cli(monkeypatch):
    """Neutralize the socket connect and the app run; capture both."""
    opened: list[tuple[str, int]] = []
    runs: dict[str, str] = {}

    def fake_connect(cls, host, port, connect_timeout=5.0):
        opened.append((host, port))
        return FakeTransport()

    def fake_run(self):
        runs["endpoint"] = self.endpoint
        # main() wires a lazy transport factory; invoke it so the stubbed
        # TcpTransport.connect records the resolved endpoint.
        self.session._transport_factory()

    monkeypatch.setattr(TcpTransport, "connect", classmethod(fake_connect))
    monkeypatch.setattr(ConsoleApp, "run", fake_run)
    return opened, runs


def test_main_tcp_flag(monkeypatch):
    opened, runs = _stub_cli(monkeypatch)
    assert main(["--tcp", "1.2.3.4:5678"]) == 0
    assert opened == [("1.2.3.4", 5678)]
    assert runs["endpoint"] == "1.2.3.4:5678"


def test_main_port_flag(monkeypatch):
    opened, runs = _stub_cli(monkeypatch)
    assert main(["--port", "7777"]) == 0
    assert opened == [("127.0.0.1", 7777)]
    assert runs["endpoint"] == "127.0.0.1:7777"


@pytest.mark.parametrize(
    "argv",
    [[], ["--tcp", "1.2.3.4:5678", "--port", "7777"], ["--tcp", "no-port"]],
)
def test_main_usage_errors_exit_5(monkeypatch, argv):
    _stub_cli(monkeypatch)
    assert main(argv) == 5


# -- safety surface (a4u.9) ----------------------------------------------------


def written_msgs(transport, msg_id: int) -> list[codec.Frame]:
    """Every written frame with ``msg_id`` (wire truth, not UI state)."""
    out = []
    for raw in transport.written:
        frame = codec.frame_decode(raw)
        if frame.msg_id == msg_id:
            out.append(frame)
    return out


def first_written_index(transport, msg_id: int) -> int:
    """Write-order index of the first frame with ``msg_id``.

    Helper instead of a bare ``next(gen)``: a missing frame must surface as
    a descriptive assertion, never as a bare ``StopIteration`` — inside a
    coroutine PEP 479 turns that into an opaque
    ``RuntimeError: coroutine raised StopIteration`` (arlobot-991).
    """
    for i, raw in enumerate(transport.written):
        if codec.frame_decode(raw).msg_id == msg_id:
            return i
    raise AssertionError(
        f"no frame with msg_id 0x{msg_id:02x} among "
        f"{len(transport.written)} written frames"
    )


def transcript(app) -> list[str]:
    return app.query_one(ReplPane).lines


async def _estop_binding_fires_with_input_focused():
    """Ctrl-E beats the focused Input (which binds ctrl+e itself): the
    priority binding is checked at the App before the key is forwarded."""
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        cmdline = setup.app.query_one("#cmdline", Input)
        cmdline.focus()
        cmdline.value = "mode pid"  # typed text must not be swallowed oddly
        await pilot.press("ctrl+e")
        assert cmdline.value == "mode pid"  # the key never reached the Input
        await wait_for(
            lambda: written_msgs(setup.transport, int(codec.MsgId.ESTOP)),
            "ESTOP on the wire",
        )
        assert setup.app._estop_latched
        banner = setup.app.query_one("#estop-banner", Static)
        await wait_for(lambda: "latched" in banner.classes, "banner latch")


def test_estop_binding_fires_with_input_focused():
    asyncio.run(_estop_binding_fires_with_input_focused())


async def _estop_binding_fires_while_queue_busy():
    """Queue BUSY cannot delay ESTOP: with the reader parked mid-command,
    the binding only touches the priority slot (non-blocking), and the
    slot preempts the FIFO the moment the reader is free."""
    import threading

    # Generous event budgets: this test must survive a fully loaded suite
    # (arlobot-991), so every wait is on an event or a wire-truth
    # predicate, never a fixed sleep.
    gate_timeout_s = 30.0

    class GateQuietTransport(QuietTransport):
        """QuietTransport that parks the read after the gated write."""

        def __init__(self) -> None:
            super().__init__()
            self.gate_armed = False
            self.entered = threading.Event()
            self.release = threading.Event()

        def write(self, data: bytes) -> None:
            super().write(data)
            try:
                frame = codec.frame_decode(data)
            except codec.CodecError:
                return
            if frame.msg_id == int(codec.MsgId.SET_MODE):
                self.gate_armed = True

        def read(self, timeout: float) -> bytes:
            if self.gate_armed:
                self.gate_armed = False
                self.entered.set()
                assert self.release.wait(gate_timeout_s), "test never released the gate"
            return super().read(timeout)

    clock = FakeClock()
    transports: list[GateQuietTransport] = []

    def factory() -> GateQuietTransport:
        t = GateQuietTransport()
        transports.append(t)
        return t

    session = ConsoleSession(factory, clock=clock, poll_timeout=POLL_TIMEOUT_S)
    app = ConsoleApp(session, endpoint="sim.test:9000", clock=clock)
    async with app.run_test() as pilot:
        await wait_for(lambda: session.connected, "connect")
        # Park the reader inside a FIFO SET_MODE's await-ACK.
        session.submit(int(codec.MsgId.SET_MODE), b"\x01")
        # The gate must be *entered* (reader parked) before ESTOP is
        # pressed, otherwise "ESTOP while the queue is busy" is not what
        # this test exercises.
        assert transports[0].entered.wait(gate_timeout_s), "reader never parked"
        # Queue a second FIFO command behind the parked one.
        session.submit(int(codec.MsgId.ODOM_CLEAR))
        # ESTOP while everything is busy: the action returns immediately.
        await pilot.press("ctrl+e")
        assert app._estop_optimistic
        transports[0].release.set()
        # Wait for *both* frames before comparing write order. ESTOP is
        # structurally first (the priority slot is checked before the
        # FIFO), but under full-suite load the reader thread may write
        # ODOM_CLEAR an event-loop turn later; comparing indices before
        # it lands raced (arlobot-991).
        await wait_for(
            lambda: written_msgs(transports[0], int(codec.MsgId.ESTOP)),
            "ESTOP on the wire after release",
            timeout=10.0,
        )
        await wait_for(
            lambda: written_msgs(transports[0], int(codec.MsgId.ODOM_CLEAR)),
            "ODOM_CLEAR on the wire after release",
            timeout=10.0,
        )
        estop_at = first_written_index(transports[0], int(codec.MsgId.ESTOP))
        odom_at = first_written_index(transports[0], int(codec.MsgId.ODOM_CLEAR))
        assert estop_at < odom_at  # priority slot beat the queued FIFO


def test_estop_binding_fires_while_queue_busy():
    asyncio.run(_estop_binding_fires_while_queue_busy())


async def _estop_clear_requires_two_presses():
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        await pilot.press("ctrl+e")
        await wait_for(lambda: setup.app._estop_latched, "latch")

        # First estop-clear press: asks for confirmation, sends nothing.
        await pilot.press("ctrl+shift+e")
        assert setup.app._estop_latched
        assert not written_msgs(setup.transport, int(codec.MsgId.ESTOP_CLEAR))
        assert "again" in "\n".join(transcript(setup.app))

        # Second press inside the window: ESTOP_CLEAR goes out; the
        # transport's ACK is what actually clears the latch.
        await pilot.press("ctrl+shift+e")
        await wait_for(
            lambda: written_msgs(setup.transport, int(codec.MsgId.ESTOP_CLEAR)),
            "ESTOP_CLEAR on the wire",
        )
        await wait_for(lambda: not setup.app._estop_latched, "latch clear")


def test_estop_clear_requires_two_presses():
    asyncio.run(_estop_clear_requires_two_presses())


async def _estop_clear_confirm_window_expires():
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        await pilot.press("ctrl+e")
        await wait_for(lambda: setup.app._estop_latched, "latch")
        await pilot.press("ctrl+shift+e")  # first confirmation press
        setup.clock.advance(6.0)  # past ESTOP_CONFIRM_WINDOW_S
        await pilot.press("ctrl+shift+e")  # must re-ask, not clear
        assert setup.app._estop_latched
        assert not written_msgs(setup.transport, int(codec.MsgId.ESTOP_CLEAR))


def test_estop_clear_confirm_window_expires():
    asyncio.run(_estop_clear_confirm_window_expires())


async def _estop_clear_verb_shares_the_confirm_gate():
    """The typed verb runs the same gate as the keybinding (one path)."""
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        await pilot.press("ctrl+e")
        await wait_for(lambda: setup.app._estop_latched, "latch")

        cmdline = setup.app.query_one("#cmdline", Input)
        cmdline.focus()
        cmdline.value = "estop-clear"
        await pilot.press("enter")
        await pilot.pause()
        assert setup.app._estop_latched  # gate asked, verb did not go out
        assert not written_msgs(setup.transport, int(codec.MsgId.ESTOP_CLEAR))

        await pilot.press("ctrl+shift+e")  # confirm via key: passes
        await wait_for(
            lambda: written_msgs(setup.transport, int(codec.MsgId.ESTOP_CLEAR)),
            "ESTOP_CLEAR on the wire",
        )


def test_estop_clear_verb_shares_the_confirm_gate():
    asyncio.run(_estop_clear_verb_shares_the_confirm_gate())


async def _estop_refused_while_disconnected():
    """Ctrl-E with no link logs a refusal instead of crashing the app
    (arlobot-gqmf): an exception in a Textual action tears down the app
    exactly when the operator reaches for the panic key. The optimistic
    latch must not claim a stop the MCU never received either."""
    setup = Setup(auto_connect=False)
    async with setup.app.run_test() as pilot:
        await pilot.pause()
        assert not setup.session.connected
        await pilot.press("ctrl+e")
        await pilot.pause()
        assert setup.app.is_running
        assert not setup.app._estop_optimistic
        assert not setup.app._estop_latched
        banner = setup.app.query_one("#estop-banner", Static)
        assert "latched" not in banner.classes
        assert any("ESTOP refused" in line for line in transcript(setup.app))


def test_estop_refused_while_disconnected():
    asyncio.run(_estop_refused_while_disconnected())


async def _estop_clear_refused_while_disconnected():
    """Ctrl+Shift+E with no link routes through the REPL's catch and
    logs "not connected" rather than raising (AC: ESTOP_CLEAR gap)."""
    setup = Setup(auto_connect=False)
    async with setup.app.run_test() as pilot:
        await pilot.pause()
        await pilot.press("ctrl+shift+e")
        await pilot.pause()
        assert setup.app.is_running
        assert any("not connected" in line for line in transcript(setup.app))


def test_estop_clear_refused_while_disconnected():
    asyncio.run(_estop_clear_refused_while_disconnected())


async def _motion_verbs_require_arm():
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        cmdline = setup.app.query_one("#cmdline", Input)
        for verb in ("mode pid", "cmd 0.5 0.1"):
            cmdline.focus()
            cmdline.value = verb
            await pilot.press("enter")
            await pilot.pause()
            head = verb.split()[0]
            assert f"{head} refused: not armed" in "\n".join(transcript(setup.app))
        assert not written_msgs(setup.transport, int(codec.MsgId.SET_MODE))
        assert not written_msgs(setup.transport, int(codec.MsgId.CMD_VEL))

        # Arming lets them through (wire truth).
        setup.app.armed = True
        cmdline.focus()
        cmdline.value = "mode pid"
        await pilot.press("enter")
        await wait_for(
            lambda: written_msgs(setup.transport, int(codec.MsgId.SET_MODE)),
            "SET_MODE on the wire once armed",
        )


def test_motion_verbs_require_arm():
    asyncio.run(_motion_verbs_require_arm())
