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
import time

import pytest

pytest.importorskip("textual")
pytest.importorskip("pytest_textual_snapshot")

from arlobot.console import ConsoleSession
from arlobot.gen import codec
from arlobot.link import TcpTransport
from arlobot.tui.app import ConsoleApp, main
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

    def __init__(self, *, auto_connect: bool = True) -> None:
        self.clock = FakeClock()
        self.transports: list[FakeTransport] = []

        def factory() -> QuietTransport:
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
    """Silence past the loss window flips the health dot to red 'lost'."""
    from arlobot.console.telemetry import LINK_LOSS_S

    setup = Setup()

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
