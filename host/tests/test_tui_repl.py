"""test_tui_repl.py — pilot tests for the console REPL pane (a4u.6).

Same scripted-fake pattern as ``test_tui_app.py`` (frozen ``FakeClock``
+ MCU-twin ``QuietTransport`` behind a real ``ConsoleSession``), but the
assertions focus on the transcript: every result line is asserted
against the *same* :mod:`arlobot.cli.format` builders the CLI tests
assert, so CLI/TUI wording identity is proven by construction.

Pending/ACK/NACK paths park the reader deterministically with
``HoldingTransport``: once a command frame is on the wire, ``read``
blocks until the test scripts the MCU's reply (``_await_ack`` returns
on the *first* read timeout, so a plain sleeping fake would retry the
command into a link fault under full-suite load). The scripted reply
echoes the command frame's seq, decoded from the transport's write log.

Transcript transitions that the UI thread renders asynchronously are
awaited with ``wait_for`` (load-scaled window) rather than asserted
after a fixed ``pilot.pause()`` — under load one pause may not be
enough for the key handler and its repaint to land (arlobot-87a).

Skips cleanly when textual or the snapshot plugin is not installed.
"""

from __future__ import annotations

import asyncio
import threading
import time

import pytest

pytest.importorskip("textual")
pytest.importorskip("pytest_textual_snapshot")

from arlobot.cli.format import (
    format_status,
    nack_line,
    pong_line,
    set_mode_accepted,
)
from arlobot.console import ConsoleSession
from arlobot.gen import codec
from arlobot.link import ReadTimeout
from arlobot.tui.app import ConsoleApp
from arlobot.tui.repl import (
    DRIVE_NOTE,
    PENDING_MARKER,
    QUEUED_NOTE,
    ReplInput,
    ReplPane,
)
from bridge_fakes import FakeClock, ack_bytes, hello_ack_bytes
from load_timeouts import timeout_scale
from test_tui_app import (
    POLL_TIMEOUT_S,
    QuietTransport,
    Setup,
    connected,
    status_frame,
)
from test_tui_app import wait_for as _base_wait_for

# One load measurement shared by the module: every ``wait_for`` window
# below is widened with measured scheduler jitter (arlobot-87a), so a
# loaded runner gets the same transcript transitions as a quiet one.
_SCALE = timeout_scale()


async def wait_for(predicate, what: str, timeout: float = 3.0) -> None:
    """``test_tui_app.wait_for`` with a load-scaled default window."""
    await _base_wait_for(predicate, what, timeout * _SCALE)


# -- transport that can park a command in _await_ack ------------------------------


class HoldingTransport(QuietTransport):
    """MCU twin that *holds* an unanswered command instead of timing out.

    HELLO is answered automatically (so ``connect`` works); any other
    written frame marks the command in flight, and ``read`` then blocks
    until :meth:`script_reply` queues the MCU's answer. That keeps the
    reader parked inside ``_await_ack`` with no retry race: the reply
    arrives exactly when the test says so, even under full-suite load.
    """

    def __init__(self) -> None:
        super().__init__()
        self.auto_ack = False  # HELLO is answered explicitly below
        self._inflight = False
        self._wakeup = threading.Event()

    def script_reply(self, frame: bytes) -> None:
        """Queue the MCU's answer to the in-flight command and release."""
        self.script.append(frame)
        self._inflight = False
        self._wakeup.set()

    def write(self, data: bytes) -> None:
        self.written.append(bytes(data))
        frame = codec.frame_decode(data)
        if frame.msg_id == int(codec.MsgId.HELLO):
            self.pending.append(hello_ack_bytes())
            return
        self._inflight = True

    def read(self, timeout: float) -> bytes:
        while self._inflight and not self.script and not self.closed:
            self._wakeup.wait(0.05)
            self._wakeup.clear()
        if self.script:
            item = self.script.popleft()
            if isinstance(item, BaseException):
                raise item
            assert isinstance(item, bytes)
            return item
        if self.pending:
            return self.pending.popleft()
        self.read_timeouts += 1
        if not self.closed:
            time.sleep(max(timeout, 0.001))
        raise ReadTimeout("scripted")


class HoldingSetup(Setup):
    """Setup whose transport can hold a command pending on the wire."""

    def __init__(self) -> None:
        self.clock = FakeClock()
        self.transports: list[HoldingTransport] = []

        def factory() -> HoldingTransport:
            transport = HoldingTransport()
            self.transports.append(transport)
            return transport

        self.session = ConsoleSession(
            factory, clock=self.clock, poll_timeout=POLL_TIMEOUT_S
        )
        self.app = ConsoleApp(
            self.session,
            endpoint="sim.test:9000",
            clock=self.clock,
            auto_connect=True,
        )

    @property
    def transport(self) -> HoldingTransport:
        return self.transports[-1]


# -- helpers -------------------------------------------------------------------


def transcript(app) -> list[str]:
    """Plain-text transcript lines currently shown by the pane."""
    return app.query_one(ReplPane).lines


async def run_cmd(pilot, app, text: str) -> None:
    """Type ``text`` into the command line and submit it."""
    cmdline = app.query_one("#cmdline", ReplInput)
    cmdline.focus()
    cmdline.value = text
    await pilot.press("enter")
    await pilot.pause()


def arm(app) -> None:
    """ARM the app: the motion verbs (mode/cmd) are gated behind ARM (a4u.9)."""
    app.armed = True


def last_frame(transport) -> codec.Frame:
    """Decode the most recent frame the session wrote to the link."""
    return codec.frame_decode(transport.written[-1])


def nack_bytes(msg_id: int, ref_seq: int, err_code: int) -> bytes:
    return codec.frame_encode(
        int(codec.MsgId.NACK),
        0,
        codec.nack_encode(
            codec.NackFields(ref_id=msg_id, ref_seq=ref_seq, err_code=err_code)
        ),
    )


def pong_bytes(echoed_t_ms: int) -> bytes:
    return codec.frame_encode(
        int(codec.MsgId.PONG), 0, codec.pong_encode(codec.PongFields(t_ms=echoed_t_ms))
    )


# -- ACK / NACK / pending paths --------------------------------------------------


async def _ack_wording_matches_cli_builders():
    """A scripted command's ACK line is the CLI builder's exact text."""
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        arm(setup.app)
        await run_cmd(pilot, setup.app, "mode pid")
        await wait_for(
            lambda: set_mode_accepted(int(codec.Mode.PID)) in transcript(setup.app),
            "set_mode ACK line",
        )
        # The exact CLI wording (test_cli_e2e asserts this same string),
        # and no pending marker left over.
        assert "set_mode(PID) accepted" in transcript(setup.app)
        assert PENDING_MARKER not in transcript(setup.app)


def test_ack_wording_matches_cli_builders():
    asyncio.run(_ack_wording_matches_cli_builders())


async def _pending_marker_then_scripted_ack():
    """Marker shows while the ACK is outstanding, then the ACK replaces it."""
    setup = HoldingSetup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)

        arm(setup.app)
        await run_cmd(pilot, setup.app, "mode pid")
        await wait_for(
            lambda: last_frame(setup.transport).msg_id == int(codec.MsgId.SET_MODE),
            "SET_MODE on the wire",
        )
        assert PENDING_MARKER in transcript(setup.app)
        assert "> mode pid" in transcript(setup.app)

        frame = last_frame(setup.transport)
        setup.transport.script_reply(ack_bytes(frame.msg_id, frame.seq))
        await wait_for(
            lambda: set_mode_accepted(int(codec.Mode.PID)) in transcript(setup.app),
            "scripted ACK line",
        )
        assert PENDING_MARKER not in transcript(setup.app)


def test_pending_marker_then_scripted_ack():
    asyncio.run(_pending_marker_then_scripted_ack())


async def _nack_path_renders_cli_rejection_wording():
    """A scripted NACK renders the shared nack_line() wording."""
    setup = HoldingSetup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)

        arm(setup.app)
        await run_cmd(pilot, setup.app, "mode pid")
        await wait_for(
            lambda: last_frame(setup.transport).msg_id == int(codec.MsgId.SET_MODE),
            "SET_MODE on the wire",
        )
        frame = last_frame(setup.transport)
        code = int(codec.NackCode.WRONG_MODE)
        setup.transport.script_reply(nack_bytes(frame.msg_id, frame.seq, code))

        expected = nack_line(int(codec.MsgId.SET_MODE), code)
        await wait_for(lambda: expected in transcript(setup.app), "NACK line")
        assert expected == "SET_MODE rejected: NACK(WRONG_MODE)"
        assert PENDING_MARKER not in transcript(setup.app)


def test_nack_path_renders_cli_rejection_wording():
    asyncio.run(_nack_path_renders_cli_rejection_wording())


async def _second_command_queues_behind_pending():
    """Window-1: a second submit queues (not refuses) behind the first."""
    setup = HoldingSetup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)

        arm(setup.app)
        await run_cmd(pilot, setup.app, "mode pid")
        await wait_for(
            lambda: last_frame(setup.transport).msg_id == int(codec.MsgId.SET_MODE),
            "SET_MODE on the wire",
        )
        await run_cmd(pilot, setup.app, "cmd 0.5 0.1")
        await wait_for(
            lambda: QUEUED_NOTE in transcript(setup.app),
            "queued note for the second command",
        )
        # Exactly one pending marker for the whole window.
        assert transcript(setup.app).count(PENDING_MARKER) == 1

        # First result lands: its line appears, the marker stays (the
        # queued command is now in flight).
        frame = last_frame(setup.transport)
        setup.transport.script_reply(ack_bytes(frame.msg_id, frame.seq))
        await wait_for(
            lambda: set_mode_accepted(int(codec.Mode.PID)) in transcript(setup.app),
            "first ACK",
        )
        await wait_for(
            lambda: last_frame(setup.transport).msg_id == int(codec.MsgId.CMD_VEL),
            "queued CMD_VEL on the wire",
        )
        await wait_for(
            lambda: PENDING_MARKER in transcript(setup.app),
            "pending marker for the in-flight queued command",
        )

        frame = last_frame(setup.transport)
        setup.transport.script_reply(ack_bytes(frame.msg_id, frame.seq))
        await wait_for(
            lambda: "cmd_vel v=+0.500 m/s w=+0.100 rad/s accepted (PID mode)"
            in transcript(setup.app),
            "second ACK",
        )
        assert PENDING_MARKER not in transcript(setup.app)


def test_second_command_queues_behind_pending():
    asyncio.run(_second_command_queues_behind_pending())


# -- drive-stream notice ----------------------------------------------------------


async def _drive_stream_notice_behind_steering():
    """With a fresh teleop CMD_VEL, a FIFO command prints the drive notice."""
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)

        # Arm, enter DRIVE, hold an arrow (Esc blurs the input so the
        # hotkeys reach bindings; the arrow keeps a CMD_VEL fresh).
        await pilot.press("escape")
        await pilot.press("g")
        assert setup.app.armed
        await pilot.press("d")
        # The entry gate (arlobot-47w9.15) holds steering until STATUS
        # confirms PID, so mirror the sim's confirmation before driving.
        setup.push_status(status_frame(mode=int(codec.Mode.PID)))
        await wait_for(lambda: setup.app._drive_pid_seen, "PID confirmed")
        await pilot.press("up")
        await wait_for(
            lambda: any(
                codec.frame_decode(w).msg_id == int(codec.MsgId.CMD_VEL)
                for w in setup.transport.written
            ),
            "teleop CMD_VEL on the wire",
        )
        # The teleop ACK is untracked traffic: no cmd_vel transcript line.
        await pilot.pause()
        assert not any("cmd_vel" in line for line in transcript(setup.app))

        await run_cmd(pilot, setup.app, "mode pid")
        await wait_for(
            lambda: DRIVE_NOTE in transcript(setup.app), "drive-stream notice"
        )
        await wait_for(
            lambda: set_mode_accepted(int(codec.Mode.PID)) in transcript(setup.app),
            "mode ACK after the drive notice",
        )


def test_drive_stream_notice_behind_steering():
    asyncio.run(_drive_stream_notice_behind_steering())


# -- ping / pong -------------------------------------------------------------------


async def _ping_pong_line_uses_shared_builder():
    """PING rides the FIFO; the scripted PONG renders the pong_line() text."""
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        await run_cmd(pilot, setup.app, "ping")
        await wait_for(
            lambda: last_frame(setup.transport).msg_id == int(codec.MsgId.PING),
            "PING on the wire",
        )
        assert PENDING_MARKER in transcript(setup.app)
        # Frozen clock at 1000.0 s → the session stamps t_ms = 1_000_000
        # and the RTT is 0.0.
        setup.transport.script.append(pong_bytes(1_000_000))
        expected = pong_line(1_000_000, 0.0)
        await wait_for(lambda: expected in transcript(setup.app), "pong line")
        assert expected == "pong t_ms=1000000 rtt=0.0 ms"
        assert PENDING_MARKER not in transcript(setup.app)


def test_ping_pong_line_uses_shared_builder():
    asyncio.run(_ping_pong_line_uses_shared_builder())


# -- status / bad input --------------------------------------------------------------


async def _status_verb_prints_shared_format_status():
    setup = Setup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        setup.push_status(status_frame(mode=1, v_meas=0.42, packet_number=7))
        await wait_for(
            lambda: setup.session.store.latest_status is not None, "status ingest"
        )
        await run_cmd(pilot, setup.app, "status")
        expected = format_status(setup.session.store.latest_status)
        await wait_for(lambda: expected in transcript(setup.app), "status line")


def test_status_verb_prints_shared_format_status():
    asyncio.run(_status_verb_prints_shared_format_status())


async def _bad_input_prints_one_error_line_and_never_crashes():
    setup = Setup(auto_connect=False)
    async with setup.app.run_test() as pilot:
        for bad, fragment in [
            ("bogus", "unknown command 'bogus'"),
            ("mode", "usage: mode idle|pid|raw"),
            ("cmd x y", "cmd needs numeric"),
            ("status extra", "usage: status"),
            ("mode nope", "usage: mode idle|pid|raw"),
        ]:
            await run_cmd(pilot, setup.app, bad)
            assert any(
                line.startswith("error:") and fragment in line
                for line in transcript(setup.app)
            ), f"{bad!r} → {transcript(setup.app)}"
        # A disconnected FIFO command reports, not crashes.
        await run_cmd(pilot, setup.app, "estop-clear")
        assert "error: not connected" in transcript(setup.app)
        assert setup.app.is_running


def test_bad_input_prints_one_error_line_and_never_crashes():
    asyncio.run(_bad_input_prints_one_error_line_and_never_crashes())


def test_unexpected_runtime_error_is_not_reported_as_disconnected(monkeypatch):
    async def run():
        setup = Setup(auto_connect=False)
        async with setup.app.run_test():
            pane = setup.app.query_one(ReplPane)

            def fail(_command):
                raise RuntimeError("unexpected dispatch failure")

            monkeypatch.setattr(pane, "_dispatch", fail)
            with pytest.raises(RuntimeError, match="^unexpected dispatch failure$"):
                pane.submit_command("ping")

    asyncio.run(run())


# -- history + Tab completion ---------------------------------------------------------


async def _history_recall_with_up_down():
    setup = Setup(auto_connect=False)
    async with setup.app.run_test() as pilot:
        await run_cmd(pilot, setup.app, "help")
        await run_cmd(pilot, setup.app, "status")
        cmdline = setup.app.query_one("#cmdline", ReplInput)

        await pilot.press("up")
        assert cmdline.value == "status"
        await pilot.press("up")
        assert cmdline.value == "help"
        await pilot.press("up")
        assert cmdline.value == "help"  # clamps at the oldest
        await pilot.press("down")
        assert cmdline.value == "status"
        await pilot.press("down")
        assert cmdline.value == ""  # back to the pre-recall draft


def test_history_recall_with_up_down():
    asyncio.run(_history_recall_with_up_down())


async def _tab_completion_over_verbs_and_mode_args():
    setup = Setup(auto_connect=False)
    async with setup.app.run_test() as pilot:
        cmdline = setup.app.query_one("#cmdline", ReplInput)
        cmdline.focus()

        cmdline.value = "mo"
        await pilot.press("tab")
        assert cmdline.value == "mode "

        cmdline.value = "mode p"
        await pilot.press("tab")
        assert cmdline.value == "mode pid"

        # Ambiguous prefix: first Tab takes the first match, second Tab
        # cycles to the next verb sharing the prefix.
        cmdline.value = "e"
        await pilot.press("tab")
        assert cmdline.value == "estop "
        await pilot.press("tab")
        assert cmdline.value == "estop-clear "


def test_tab_completion_over_verbs_and_mode_args():
    asyncio.run(_tab_completion_over_verbs_and_mode_args())


# -- snapshot --------------------------------------------------------------------------


def test_snapshot_repl_populated(snap_compare):
    """Connected REPL with a help line, a status line, and a settled ACK."""
    setup = Setup()

    async def run_before(pilot) -> None:
        await connected(setup, pilot)
        setup.push_status(status_frame(mode=1, v_meas=0.42, packet_number=7))
        await wait_for(
            lambda: setup.session.store.latest_status is not None, "status ingest"
        )
        await run_cmd(pilot, setup.app, "help")
        await run_cmd(pilot, setup.app, "status")
        arm(setup.app)
        await run_cmd(pilot, setup.app, "mode pid")
        await wait_for(
            lambda: set_mode_accepted(int(codec.Mode.PID)) in transcript(setup.app),
            "ACK line",
        )
        setup.app.armed = False  # keep the snapshot in the disarmed footer state
        await pilot.pause()
        await pilot.pause()

    assert snap_compare(setup.app, run_before=run_before)
