"""test_tui_teleop.py — held-key teleop: model unit tests + app behavior.

Two layers:

* :class:`~arlobot.tui.teleop.TeleopModel` is pure (injected clock), so the
  eight-direction matrix, the 0.4 s deadline expiry, and preset scaling are
  tested directly — this is the in-app companion to the arlobot-a4u.4
  spike matrix (terminals repeat Key events, never report release).
* The app tests reuse the scripted-fake pattern from ``test_tui_app``
  (frozen :class:`FakeClock` + MCU-twin transport) with the wall-clock
  ticker neutralized (``teleop_tick_interval=3600``): tests call
  ``_teleop_tick()`` by hand after advancing the fake clock, so every
  CMD_VEL on the fake wire is deterministic.

Skips cleanly when textual or the snapshot plugin is not installed.
"""

from __future__ import annotations

import asyncio

import pytest

pytest.importorskip("textual")
pytest.importorskip("pytest_textual_snapshot")

from arlobot.console import ConsoleSession
from arlobot.gen import codec
from arlobot.link import LinkLost
from arlobot.tui.app import ConsoleApp
from arlobot.tui.repl import ReplInput, ReplPane
from arlobot.tui.status import StatusPane
from arlobot.tui.teleop import (
    FIRST_REPEAT_GRACE_S,
    HELD_DEADLINE_S,
    PRESETS,
    ZERO,
    TeleopModel,
)
from bridge_fakes import FakeClock
from test_tui_app import (
    POLL_TIMEOUT_S,
    QuietTransport,
    Setup,
    connected,
    plain,
    status_frame,
    wait_for,
)

SET_MODE = int(codec.MsgId.SET_MODE)
CMD_VEL = int(codec.MsgId.CMD_VEL)


# -- TeleopModel unit tests (pure, no Textual) --------------------------------


class TestTeleopModel:
    """The eight-direction matrix + deadline semantics (spike a4u.4)."""

    def model(self, clock: FakeClock, preset: str = "2") -> TeleopModel:
        return TeleopModel(clock, preset=preset)

    @pytest.mark.parametrize(
        ("keys", "v", "w"),
        [
            (("up",), 1, 0),
            (("down",), -1, 0),
            (("left",), 0, 1),
            (("right",), 0, -1),
            (("up", "left"), 1, 1),
            (("up", "right"), 1, -1),
            (("down", "left"), -1, 1),
            (("down", "right"), -1, -1),
        ],
    )
    def test_all_eight_directions(self, keys, v, w) -> None:
        """Diagonals fall out of two distinct held arrows (AC: matrix)."""
        clock = FakeClock()
        model = self.model(clock)  # preset 2 = (0.10 m/s, 0.6 rad/s)
        for key in keys:
            model.press(key)
        cmd = model.command()
        assert cmd.v_m_s == pytest.approx(v * 0.10)
        assert cmd.w_rad_s == pytest.approx(w * 0.6)

    def test_deadline_expiry_drops_held_key(self) -> None:
        clock = FakeClock()
        model = self.model(clock)
        model.press("up")
        model.press("up")  # first repeat confirms the hold → tight deadline
        clock.advance(HELD_DEADLINE_S - 0.1)
        assert model.expire() == []  # still held within the deadline
        clock.advance(0.2)  # now past 0.4 s without a repeat event
        assert model.expire() == ["up"]
        assert model.command() == ZERO

    def test_first_repeat_grace_survives_the_auto_repeat_delay(self) -> None:
        """A fresh press must not expire before desktop auto-repeat starts.

        Desktops wait ~0.5–0.66 s after the first press before repeating;
        a flat 0.4 s deadline made every held arrow stutter off then on.
        """
        clock = FakeClock()
        model = self.model(clock)
        model.press("up")
        clock.advance(HELD_DEADLINE_S + 0.1)  # past the tight deadline…
        assert model.expire() == []  # …but inside the first-repeat grace
        clock.advance(FIRST_REPEAT_GRACE_S - HELD_DEADLINE_S - 0.1 + 0.01)
        assert model.expire() == ["up"]  # a bare tap stops after the grace
        assert model.command() == ZERO

    def test_repeat_inside_grace_tightens_the_deadline(self) -> None:
        clock = FakeClock()
        model = self.model(clock)
        model.press("up")
        clock.advance(0.5)  # typical auto-repeat delay
        model.press("up")  # repeat confirms the hold
        clock.advance(HELD_DEADLINE_S + 0.01)
        assert model.expire() == ["up"]

    def test_repeat_event_refreshes_the_deadline(self) -> None:
        clock = FakeClock()
        model = self.model(clock)
        model.press("up")
        clock.advance(0.3)
        model.press("up")  # auto-repeat keeps the key in the set
        clock.advance(0.3)
        assert model.expire() == []
        assert model.command().v_m_s == pytest.approx(0.10)

    @pytest.mark.parametrize("key", ["1", "2", "3"])
    def test_preset_magnitudes(self, key: str) -> None:
        clock = FakeClock()
        model = self.model(clock, preset=key)
        model.press("up")
        cmd = model.command()
        assert cmd.v_m_s == pytest.approx(PRESETS[key].v_m_s)
        model.press("left")
        cmd = model.command()
        assert cmd.w_rad_s == pytest.approx(PRESETS[key].w_rad_s)

    def test_interleaved_arrows_keep_per_key_timing(self) -> None:
        """Interleaved repeats (the spike's diagonal finding) hold both."""
        clock = FakeClock()
        model = self.model(clock)
        for _ in range(4):  # up/left interleaved at 30 ms, like auto-repeat
            model.press("up")
            clock.advance(0.03)
            model.press("left")
            clock.advance(0.03)
        assert set(model.held) == {"up", "left"}
        cmd = model.command()
        assert (cmd.v_m_s, cmd.w_rad_s) == pytest.approx((0.10, 0.6))
        clock.advance(HELD_DEADLINE_S + 0.01)
        assert sorted(model.expire()) == ["left", "up"]
        assert model.command() == ZERO


# -- app fixtures --------------------------------------------------------------


class TeleopSetup(Setup):
    """Setup with the wall-clock ticker neutralized (ticks driven by hand)."""

    def __init__(
        self,
        *,
        auto_connect: bool = True,
        auto_reconnect: bool = True,
        transport_cls: type = QuietTransport,
    ) -> None:
        self.clock = FakeClock()
        self.transports: list[QuietTransport] = []

        def factory() -> QuietTransport:
            transport = transport_cls()  # type: ignore[call-arg]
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
            teleop_tick_interval=3600.0,  # never fires on wall-clock time
        )


def written_msgs(transport: QuietTransport, msg_id: int) -> list[codec.Frame]:
    """Every written frame with ``msg_id`` (wire truth, not UI state)."""
    out = []
    for raw in transport.written:
        frame = codec.frame_decode(raw)
        if frame.msg_id == msg_id:
            out.append(frame)
    return out


def cmd_vels(transport: QuietTransport):
    return [codec.cmd_vel_decode(f.body) for f in written_msgs(transport, CMD_VEL)]


def modes(transport: QuietTransport) -> list[int]:
    return [
        codec.set_mode_decode(f.body).mode for f in written_msgs(transport, SET_MODE)
    ]


async def arm_and_drive(setup: TeleopSetup, pilot) -> None:
    """Connected → armed → DRIVE, with the sim's PID entry confirmed.

    The real sim answers SET_MODE(pid) with STATUS.mode=PID; the entry
    gate (arlobot-47w9.15) holds steering back until that confirmation,
    so scripted tests must supply it like the sim would.
    """
    await connected(setup, pilot)
    await pilot.press("escape")  # blur the input so printables reach bindings
    await pilot.press("g")
    await pilot.press("d")
    assert setup.app.drive_active
    await wait_for(
        lambda: modes(setup.transport) == [int(codec.Mode.PID)],
        "SET_MODE pid on the wire",
    )
    setup.push_status(status_frame(mode=int(codec.Mode.PID)))
    await wait_for(lambda: setup.app._drive_pid_seen, "PID confirmed via STATUS")


# -- app behavior tests ----------------------------------------------------------


async def _drive_refused_when_disarmed():
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        await pilot.press("escape")
        await pilot.press("d")
        assert setup.app.drive_active is False
        lines = "\n".join(setup.app.query_one(ReplPane).lines)
        assert "not armed" in lines


def test_drive_refused_when_disarmed():
    asyncio.run(_drive_refused_when_disarmed())


async def _drive_refused_when_disconnected():
    setup = TeleopSetup(auto_connect=False)
    async with setup.app.run_test() as pilot:
        await pilot.press("escape")
        await pilot.press("g")
        await pilot.press("d")
        assert setup.app.drive_active is False


def test_drive_refused_when_disconnected():
    asyncio.run(_drive_refused_when_disconnected())


async def _held_key_sends_preset_then_zero_on_expiry():
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")  # press sends immediately (preset 1)
        vels = cmd_vels(setup.transport)
        assert len(vels) == 1
        assert (vels[0].v_m_s, vels[0].w_rad_s) == pytest.approx((0.05, 0.0))

        # Bare tap (no repeat): drives through the first-repeat grace,
        # then the expiry tick sends the explicit zero.
        setup.clock.advance(FIRST_REPEAT_GRACE_S + 0.01)
        setup.app._teleop_tick()  # release detection: deadline passed
        # The zero rides the latest-value slot: wait for the reader to flush.
        await wait_for(
            lambda: len(cmd_vels(setup.transport)) == 2, "zero CMD_VEL on the wire"
        )
        vels = cmd_vels(setup.transport)
        assert len(vels) == 2  # one explicit zero, then silence
        assert vels[1].v_m_s == pytest.approx(0.0)
        assert vels[1].w_rad_s == pytest.approx(0.0)

        setup.app._teleop_tick()  # already zero: nothing more to send
        assert len(cmd_vels(setup.transport)) == 2


def test_held_key_sends_preset_then_zero_on_expiry():
    asyncio.run(_held_key_sends_preset_then_zero_on_expiry())


async def _diagonal_from_two_held_arrows():
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        await pilot.press("left")  # both within the deadline → diagonal
        vels = cmd_vels(setup.transport)
        assert (vels[-1].v_m_s, vels[-1].w_rad_s) == pytest.approx((0.05, 0.3))
        assert set(setup.app._teleop.held) == {"up", "left"}


def test_diagonal_from_two_held_arrows():
    asyncio.run(_diagonal_from_two_held_arrows())


async def _preset_switch_rescales_held_command():
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        await pilot.press("3")  # (0.20, 1.0) while 'up' is still held
        vels = cmd_vels(setup.transport)
        assert len(vels) == 2
        assert vels[-1].v_m_s == pytest.approx(0.20)


def test_preset_switch_rescales_held_command():
    asyncio.run(_preset_switch_rescales_held_command())


async def _exit_drive_sends_zero_and_idle():
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        await pilot.press("d")  # toggle DRIVE off
        assert setup.app.drive_active is False
        await wait_for(
            lambda: cmd_vels(setup.transport)[-1].v_m_s == pytest.approx(0.0),
            "zero CMD_VEL on the wire",
        )
        await wait_for(
            lambda: modes(setup.transport)
            == [int(codec.Mode.PID), int(codec.Mode.IDLE)],
            "SET_MODE idle on the wire",
        )


def test_exit_drive_sends_zero_and_idle():
    asyncio.run(_exit_drive_sends_zero_and_idle())


async def _sim_leaving_pid_ends_drive():
    """Mode desync (the >2 s pause bug): the sim auto-exits PID, and the
    TUI must drop DRIVE instead of pushing CMD_VEL into WRONG_MODE."""
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        setup.push_status(status_frame(mode=int(codec.Mode.PID)))
        await wait_for(lambda: setup.app._drive_pid_seen, "PID reported")
        setup.push_status(status_frame(mode=int(codec.Mode.IDLE)))
        await wait_for(lambda: not setup.app.drive_active, "drive exit on desync")
        lines = "\n".join(setup.app.query_one(ReplPane).lines)
        assert "sim left PID mode" in lines
        # The sim already left PID: no redundant zero CMD_VEL / SET_MODE
        # on the wire (they would only earn NACKs).
        assert not written_msgs(setup.transport, CMD_VEL)
        assert modes(setup.transport) == [int(codec.Mode.PID)]


def test_sim_leaving_pid_ends_drive():
    asyncio.run(_sim_leaving_pid_ends_drive())


async def _idle_status_echo_does_not_end_fresh_drive():
    """An IDLE STATUS still in flight when SET_MODE(pid) goes out must
    not undo the drive it precedes (only a PID→IDLE *transition* ends it)."""
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        await pilot.press("escape")
        await pilot.press("g")
        await pilot.press("d")
        await wait_for(
            lambda: modes(setup.transport) == [int(codec.Mode.PID)],
            "SET_MODE pid on the wire",
        )
        setup.push_status(status_frame(mode=int(codec.Mode.IDLE)))  # stale echo
        setup.push_status(status_frame(mode=int(codec.Mode.PID)))
        await wait_for(lambda: setup.app._drive_pid_seen, "PID reported")
        assert setup.app.drive_active


def test_idle_status_echo_does_not_end_fresh_drive():
    asyncio.run(_idle_status_echo_does_not_end_fresh_drive())


async def _steering_holds_until_pid_confirmed():
    """Steering must not jump the queued SET_MODE(pid): the CMD_VEL slot
    outranks the FIFO, so an early press would reach a still-IDLE sim as
    WRONG_MODE (arlobot-47w9.15 AC 1). The held key drives as soon as
    STATUS confirms PID."""
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        await pilot.press("escape")
        await pilot.press("g")
        await pilot.press("d")
        await wait_for(
            lambda: modes(setup.transport) == [int(codec.Mode.PID)],
            "SET_MODE pid on the wire",
        )
        await pilot.press("up")
        assert not written_msgs(setup.transport, CMD_VEL)  # held back
        setup.push_status(status_frame(mode=int(codec.Mode.PID)))
        await wait_for(lambda: setup.app._drive_pid_seen, "PID confirmed")
        setup.app._teleop_tick()  # the still-held key now drives
        await wait_for(
            lambda: bool(cmd_vels(setup.transport)), "CMD_VEL after confirmation"
        )
        assert cmd_vels(setup.transport)[0].v_m_s > 0.0


def test_steering_holds_until_pid_confirmed():
    asyncio.run(_steering_holds_until_pid_confirmed())


class PidNackTransport(QuietTransport):
    """MCU twin that refuses every SET_MODE (models not-armed/ESTOP at entry)."""

    def respond(self, frame: codec.Frame) -> None:
        if frame.msg_id == SET_MODE:
            body = codec.nack_encode(
                codec.NackFields(
                    ref_id=frame.msg_id,
                    ref_seq=frame.seq,
                    err_code=int(codec.NackCode.WRONG_MODE),
                )
            )
            self.pending.append(codec.frame_encode(int(codec.MsgId.NACK), 0, body))
            return
        super().respond(frame)


async def _pid_entry_nack_ends_drive():
    """A rejected PID transition must leave DRIVE inactive with a clear
    reason on screen (arlobot-47w9.15 AC 2), not a silently dead stick."""
    setup = TeleopSetup(transport_cls=PidNackTransport)
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        await pilot.press("escape")
        await pilot.press("g")
        await pilot.press("d")
        await wait_for(lambda: not setup.app.drive_active, "DRIVE off after NACK")
        lines = "\n".join(setup.app.query_one(ReplPane).lines)
        assert "rejected PID" in lines


def test_pid_entry_nack_ends_drive():
    asyncio.run(_pid_entry_nack_ends_drive())


async def _teardown_before_pid_confirmed():
    """Toggling DRIVE off inside the entry window leaves no motion behind:
    no CMD_VEL at all (nothing nonzero ever went out, and the sim never
    entered PID), and the IDLE request still goes out as the catch-all
    (arlobot-47w9.15 AC 4)."""
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        await pilot.press("escape")
        await pilot.press("g")
        await pilot.press("d")
        await wait_for(
            lambda: modes(setup.transport) == [int(codec.Mode.PID)],
            "SET_MODE pid on the wire",
        )
        await pilot.press("up")  # held back by the entry gate
        await pilot.press("d")  # toggle off before confirmation
        assert not setup.app.drive_active
        assert not written_msgs(setup.transport, CMD_VEL)
        assert modes(setup.transport) == [int(codec.Mode.PID), int(codec.Mode.IDLE)]


def test_teardown_before_pid_confirmed():
    asyncio.run(_teardown_before_pid_confirmed())


async def _idle_drive_sends_zero_keepalive():
    """An idle DRIVE stream keeps the sim's 2 s PID timeout fed with a
    zero CMD_VEL once per DRIVE_KEEPALIVE_S — not once per tick."""

    async def beat(setup: TeleopSetup) -> None:
        """One ingested STATUS: keeps the §3.2 RX-silence link check from
        tripping over the fake-clock jumps this test must make."""
        setup.push_status(status_frame(mode=int(codec.Mode.PID)))
        await wait_for(
            lambda: setup.session.store.snapshot().last_frame_time
            == setup.app._clock(),
            "STATUS ingested",
        )

    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        assert not written_msgs(setup.transport, CMD_VEL)
        await beat(setup)
        setup.clock.advance(1.0)
        setup.app._teleop_tick()
        await wait_for(
            lambda: len(cmd_vels(setup.transport)) == 1, "keepalive zero on the wire"
        )
        vels = cmd_vels(setup.transport)
        assert (vels[0].v_m_s, vels[0].w_rad_s) == (0.0, 0.0)
        setup.app._teleop_tick()  # same period: no repeat
        assert len(cmd_vels(setup.transport)) == 1
        await beat(setup)
        setup.clock.advance(1.0)
        setup.app._teleop_tick()
        await wait_for(
            lambda: len(cmd_vels(setup.transport)) == 2, "second keepalive on the wire"
        )
        assert setup.app.drive_active


def test_idle_drive_sends_zero_keepalive():
    asyncio.run(_idle_drive_sends_zero_keepalive())


async def _disarm_exits_drive():
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("g")  # disarm while driving
        assert setup.app.drive_active is False
        await wait_for(
            lambda: cmd_vels(setup.transport)[-1].v_m_s == pytest.approx(0.0),
            "zero CMD_VEL on the wire",
        )


def test_disarm_exits_drive():
    asyncio.run(_disarm_exits_drive())


async def _estop_latch_aborts_drive_stream():
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        setup.push_status(
            status_frame(mode=1, flags=int(codec.StatusFlag.ESTOP_LATCHED))
        )
        await wait_for(lambda: not setup.app.drive_active, "estop abort")
        await wait_for(
            lambda: cmd_vels(setup.transport)[-1].v_m_s == pytest.approx(0.0),
            "zero CMD_VEL on the wire",
        )
        # abort does NOT send SET_MODE: ESTOP itself forces IDLE on the MCU
        assert modes(setup.transport) == [int(codec.Mode.PID)]


def test_estop_latch_aborts_drive_stream():
    asyncio.run(_estop_latch_aborts_drive_stream())


async def _abort_teleop_seam_for_estop_binding():
    """The a4u.9 seam: abort kills the stream and zeroes the command."""
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        setup.app.abort_teleop("estop binding")
        assert setup.app.drive_active is False
        assert setup.app._teleop.held == ()
        await wait_for(
            lambda: cmd_vels(setup.transport)[-1].v_m_s == pytest.approx(0.0),
            "zero CMD_VEL on the wire",
        )
        vels = cmd_vels(setup.transport)
        assert vels[-1].v_m_s == pytest.approx(0.0)
        assert vels[-1].w_rad_s == pytest.approx(0.0)


def test_abort_teleop_seam_for_estop_binding():
    asyncio.run(_abort_teleop_seam_for_estop_binding())


async def _link_loss_drops_drive_without_sending():
    setup = TeleopSetup(auto_reconnect=False)
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        n_vels = len(cmd_vels(setup.transport))
        setup.push_status(LinkLost("cable out"))
        await wait_for(lambda: not setup.app.drive_active, "drive torn down")
        # no link: nothing further may be written
        assert len(cmd_vels(setup.transport)) == n_vels
        # the loss is surfaced: status pane shows the lost indicator and
        # the transcript says the link died
        await wait_for(
            lambda: "lost" in plain(setup.app.query_one("#status", StatusPane)),
            "lost indicator in status pane",
        )
        lines = "\n".join(setup.app.query_one(ReplPane).lines)
        assert "disconnected" in lines


def test_link_loss_event_drops_drive_and_surfaces():
    asyncio.run(_link_loss_event_drops_drive_and_surfaces())


async def _link_loss_event_drops_drive_and_surfaces():
    """Silence path: the reader's link-loss edge (LINK_LOST event, not a
    transport exception) tears the drive down and lights the status pane."""
    setup = TeleopSetup(auto_reconnect=False)
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        await wait_for(lambda: cmd_vels(setup.transport), "first CMD_VEL")
        # The beat must be *ingested* before the clock jumps, not merely
        # popped from the script: the reader stamps the store with
        # ``self._clock()`` after the pop, so a frame still in flight when
        # the clock advances is recorded at the post-advance time and the
        # (then frozen) clock can never exceed the silence window again.
        # A distinct packet_number is the discriminator that proves this
        # frame landed — the script draining proves nothing.
        setup.push_status(status_frame(mode=1, packet_number=1))
        await wait_for(
            lambda: (
                (s := setup.session.store.latest_status) is not None
                and s.packet_number == 1
            ),
            "STATUS ingested",
        )
        # Freeze the wire: advance past the host link-loss window so the
        # reader's check_link_loss publishes LINK_LOST.
        setup.clock.advance(5.0)
        await wait_for(lambda: not setup.app.drive_active, "drive torn down")
        assert setup.session.store.link_lost
        await wait_for(
            lambda: "lost" in plain(setup.app.query_one("#status", StatusPane)),
            "lost indicator in status pane",
        )
        lines = "\n".join(setup.app.query_one(ReplPane).lines)
        assert "DRIVE aborted: link lost" in lines


def test_estop_binding_during_drive_kills_stream():
    asyncio.run(_estop_binding_during_drive_kills_stream())


async def _estop_binding_during_drive_kills_stream():
    """Ctrl-E during DRIVE: priority-slot ESTOP + immediate stream death,
    with the held key still down (the binding outranks the teleop)."""
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        await wait_for(lambda: cmd_vels(setup.transport), "first CMD_VEL")
        await pilot.press("ctrl+e")
        assert not setup.app.drive_active
        await wait_for(
            lambda: written_msgs(setup.transport, int(codec.MsgId.ESTOP)),
            "ESTOP on the wire",
        )
        assert setup.app._estop_optimistic or setup.app._estop_latched


def test_link_loss_drops_drive_without_sending():
    asyncio.run(_link_loss_drops_drive_without_sending())


async def _status_pane_shows_teleop_row_only_while_driving():
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        pane = setup.app.query_one("#status", StatusPane)
        setup.push_status(status_frame(mode=0))
        await wait_for(lambda: pane.snapshot is not None, "status ingest")
        assert "drive" not in plain(pane)

        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        setup.push_status(status_frame(mode=1, v_meas=0.04, w_meas=0.0))
        await wait_for(
            lambda: pane.snapshot is not None
            and pane.snapshot.latest_status is not None
            and pane.snapshot.latest_status.v_meas == pytest.approx(0.04),
            "second status ingest",
        )
        text = plain(pane)
        assert "drive" in text and "drops" in text and "Hz" in text


def test_status_pane_shows_teleop_row_only_while_driving():
    asyncio.run(_status_pane_shows_teleop_row_only_while_driving())


async def _teleop_press_repaints_status_without_a_status_frame():
    """The held indicator must track the keypress, not the STATUS cadence.

    The fake transport pushes no STATUS frames here, so any repaint of the
    teleop row can only come from the keypress (or the expiry tick)
    itself. Before the fix the row lagged the next STATUS frame by up to
    a full STATUS period, which on a slow link looked like the arrow
    "not registering".
    """
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        pane = setup.app.query_one("#status", StatusPane)

        await pilot.press("up")  # preset 1: v = 0.05 m/s
        text = plain(pane)
        assert "held up" in text
        assert "v +0.05→" in text  # command readout, not just the key

        setup.clock.advance(FIRST_REPEAT_GRACE_S + 0.01)
        setup.app._teleop_tick()  # expiry repaints too (held → —, v → 0)
        assert "held —" in plain(pane)
        assert "v +0.00→" in plain(pane)


def test_teleop_press_repaints_status_without_a_status_frame():
    asyncio.run(_teleop_press_repaints_status_without_a_status_frame())


# -- focus traps (arrows must reach teleop whatever has focus) -----------------
#
# Both focusable panes swallow arrows before any app binding is consulted:
# ReplInput binds up/down to history (Input binds left/right to the
# cursor), and RichLog inherits ScrollView's four-way scroll bindings as
# soon as it is clicked. The drive-on claim of priority arrow bindings
# (ConsoleApp._watch_drive_active) must beat both; drive-off must not.


async def _arrows_drive_while_command_line_focused():
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        setup.app.query_one(ReplInput).focus()
        await pilot.pause()
        await pilot.press("up")
        assert "up" in setup.app._teleop.held
        vels = cmd_vels(setup.transport)
        assert vels and vels[-1].v_m_s == pytest.approx(0.05)


def test_arrows_drive_while_command_line_focused():
    asyncio.run(_arrows_drive_while_command_line_focused())


async def _arrows_drive_while_console_log_focused():
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        setup.app.query_one("#console-log").focus()
        await pilot.pause()
        await pilot.press("left")
        assert "left" in setup.app._teleop.held
        vels = cmd_vels(setup.transport)
        assert vels and vels[-1].w_rad_s == pytest.approx(0.3)


def test_arrows_drive_while_console_log_focused():
    asyncio.run(_arrows_drive_while_console_log_focused())


async def _arrows_return_to_input_history_when_drive_off():
    """Drive-off releases the claim: the input keeps up/down history."""
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        inp = setup.app.query_one(ReplInput)
        inp.focus()
        inp.push_history("status")
        await pilot.pause()
        await pilot.press("up")
        assert setup.app._teleop.held == ()
        assert inp.value == "status"


def test_arrows_return_to_input_history_when_drive_off():
    asyncio.run(_arrows_return_to_input_history_when_drive_off())


async def _escape_blurs_the_console_log():
    """Esc releases any focus, not just the command line (log-scroll trap)."""
    setup = TeleopSetup()
    async with setup.app.run_test() as pilot:
        await connected(setup, pilot)
        setup.app.query_one("#console-log").focus()
        await pilot.pause()
        await pilot.press("escape")
        assert setup.app.focused is None


def test_escape_blurs_the_console_log():
    asyncio.run(_escape_blurs_the_console_log())


# -- quit-while-driving stop path (arlobot-47w9.4) ------------------------------


class CloseSnapshotTransport(QuietTransport):
    """QuietTransport that records how many frames were written at close().

    Lets the quit tests prove the stop pair reached the wire *before*
    the link closed, not merely that it was attempted.
    """

    def __init__(self, *args, **kwargs) -> None:
        super().__init__(*args, **kwargs)
        self.written_at_close: int | None = None

    def close(self) -> None:
        if self.written_at_close is None:
            self.written_at_close = len(self.written)
        super().close()


class SilentTransport(QuietTransport):
    """QuietTransport whose MCU twin stops answering once silenced.

    With ``silence=True`` every later write goes unanswered, so the quit
    stop pair deterministically exhausts its ACK budget and the failure
    reporting path is what the test observes.
    """

    def __init__(self, *args, **kwargs) -> None:
        super().__init__(*args, **kwargs)
        self.silence = False

    def respond(self, frame: codec.Frame) -> None:
        if self.silence:
            return
        super().respond(frame)


def frame_indices(transport: QuietTransport, msg_id: int) -> list[int]:
    """Write positions of every frame with ``msg_id`` (ordering proofs)."""
    return [
        i
        for i, raw in enumerate(transport.written)
        if codec.frame_decode(raw).msg_id == msg_id
    ]


async def _quit_while_driving_stops_before_close():
    """Normal quit during DRIVE: zero CMD_VEL + SET_MODE(IDLE) reach the
    wire before the transport closes, in the DRIVE-exit order
    (arlobot-47w9.4 AC 1).

    The stop goes straight through the client while the reader thread is
    still polling, so the reader may steal a stop command's ACK and force
    a retry — the wire assertions below are deliberately about frames
    written, not about how many exchanges completed cleanly.
    """
    setup = TeleopSetup(transport_cls=CloseSnapshotTransport)
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        # Wait for the nonzero CMD_VEL *and* its ACK to be consumed, so
        # the reader's exchange is finished before the quit begins.
        await wait_for(
            lambda: cmd_vels(setup.transport) and not setup.transport.pending,
            "CMD_VEL sent and ACKed",
        )
        await pilot.press("q")
    transport = setup.transport
    assert transport.closed
    assert transport.written_at_close is not None
    last_vel = cmd_vels(transport)[-1]
    assert (last_vel.v_m_s, last_vel.w_rad_s) == (0.0, 0.0)
    assert modes(transport)[-1] == int(codec.Mode.IDLE)
    zero_idx = frame_indices(transport, CMD_VEL)[-1]
    idle_idx = frame_indices(transport, SET_MODE)[-1]
    assert zero_idx < transport.written_at_close  # zero before close
    assert idle_idx < transport.written_at_close  # IDLE before close
    assert zero_idx < idle_idx  # zero first, then IDLE (mirrors _exit_drive)


def test_quit_while_driving_stops_before_close():
    asyncio.run(_quit_while_driving_stops_before_close())


async def _quit_when_disconnected_sends_nothing():
    """Quit after the link already died: nothing may be written (the stop
    path must no-op, not raise), and teardown stays clean
    (arlobot-47w9.4 AC 2)."""
    setup = TeleopSetup(auto_reconnect=False, transport_cls=CloseSnapshotTransport)
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        await wait_for(lambda: cmd_vels(setup.transport), "first CMD_VEL")
        setup.push_status(LinkLost("peer gone"))
        await wait_for(lambda: not setup.session.connected, "reader stopped")
        assert not setup.app.drive_active
        n_written = len(setup.transport.written)
        await pilot.press("q")
    assert setup.transport.closed
    assert len(setup.transport.written) == n_written  # quit wrote nothing


def test_quit_when_disconnected_sends_nothing():
    asyncio.run(_quit_when_disconnected_sends_nothing())


async def _quit_stop_failure_is_reported(capsys):
    """Unanswered stop commands are reported on stderr (the transcript is
    gone by unmount) even though the frames still hit the wire, and the
    quit itself completes (arlobot-47w9.4 AC 1, bounded failure path)."""
    setup = TeleopSetup(transport_cls=SilentTransport)
    async with setup.app.run_test() as pilot:
        await arm_and_drive(setup, pilot)
        await pilot.press("up")
        await wait_for(
            lambda: cmd_vels(setup.transport) and not setup.transport.pending,
            "CMD_VEL sent and ACKed",
        )
        setup.transport.silence = True  # the sim stops answering
        await pilot.press("q")
    assert setup.transport.closed
    err = capsys.readouterr().err
    assert "DRIVE stop on quit: zero CMD_VEL failed" in err
    assert "DRIVE stop on quit: SET_MODE idle failed" in err
    # The frames were still written (retries) before the link closed.
    assert cmd_vels(setup.transport)[-1].v_m_s == pytest.approx(0.0)
    assert modes(setup.transport)[-1] == int(codec.Mode.IDLE)


def test_quit_stop_failure_is_reported(capsys):
    asyncio.run(_quit_stop_failure_is_reported(capsys))


# -- snapshot --------------------------------------------------------------------


def test_snapshot_teleop_drive_row(snap_compare):
    """Connected + DRIVE with a held arrow: teleop row in the status pane."""
    setup = TeleopSetup()

    async def run_before(pilot) -> None:
        await connected(setup, pilot)
        await pilot.press("escape")
        await pilot.press("g")
        await pilot.press("d")
        await pilot.press("up")
        setup.push_status(status_frame(mode=1, v_meas=0.04, w_meas=0.0))
        pane = pilot.app.query_one("#status", StatusPane)
        await wait_for(
            lambda: pane.snapshot is not None
            and pane.snapshot.latest_status is not None,
            "status ingest",
        )
        await pilot.pause()
        await pilot.pause()

    assert snap_compare(setup.app, run_before=run_before)
