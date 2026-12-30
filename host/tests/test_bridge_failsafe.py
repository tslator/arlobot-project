"""test_bridge_failsafe.py — link-loss fail-safe and B6 telemetry floor.

Protocol §3.2 / plan §7.1 behaviors, driven by the injected fake clock
(no sleeps, no hardware):

* 500 ms without telemetry → STALE: ``cmd_vel`` zeroed **once**,
  ``status.stale=true`` published at >= 1 Hz, ``odom`` stopped;
* telemetry refreshes the loss detector, but only telemetry whose body
  decodes cleanly: CRC-valid-but-malformed frames are not liveness
  evidence and cannot suppress the stale transition;
* ``cmd_vel`` infeed is ignored while stale and nothing is replayed
  after a reconnect (no buffer exists — [E134] is structural);
* B6: ``telem.status_hz`` read at HELLO and raised to the 4 Hz floor
  live-only when below it (never ``CFG_SAVE``); muted-heartbeat re-raise
  before declaring loss when the bridge's own commands are still ACKed;
  guarded restore on normal teardown (v0.6 concurrent-modification rule);
* the floor rate feeds the 500 ms detector with margin: a STATUS-only
  session at exactly the floor never goes stale, while the retired 1 Hz
  rate provably oscillates stale (why the floor moved to 4 Hz).
"""

from __future__ import annotations

import pytest
from arlobot.bridge import BridgeSupervisor, LinkState, RecordingSink
from arlobot.bridge.b6 import TELEM_FLOOR_HZ
from arlobot.gen import codec
from arlobot.link import LinkLost, ReadTimeout
from bridge_fakes import (
    FakeClock,
    ScriptedLink,
    cfg_set_values,
    encoders_bytes,
    malformed_telemetry_bytes,
    odom_bytes,
    sample_bytes,
    sent_msgs,
    status_bytes,
)


def make_supervisor(
    link: ScriptedLink, clock: FakeClock, sink: RecordingSink
) -> BridgeSupervisor:
    return BridgeSupervisor(link, sink=sink, clock=clock, poll_timeout=0.0)


@pytest.fixture
def env() -> tuple[ScriptedLink, FakeClock, RecordingSink, BridgeSupervisor]:
    clock = FakeClock()
    sink = RecordingSink()
    link = ScriptedLink({"status_hz": 5.0})
    sup = make_supervisor(link, clock, sink)
    sup.connect_once()
    return link, clock, sink, sup


class TestLinkLoss:
    def test_500ms_silence_zeroes_once_and_marks_stale(self, env) -> None:
        _link, clock, sink, sup = env
        assert sup.state is LinkState.LINK_UP
        clock.advance(0.499)
        sup.step()
        assert sup.state is LinkState.LINK_UP  # not yet at the 500 ms bound
        clock.advance(0.002)
        sup.step()
        assert sup.state is LinkState.STALE
        assert sink.zero_cmd_vel_calls == 1
        assert sink.stale_edges == [True]
        # Further steps in the same episode never re-zero (once per episode).
        clock.advance(0.1)
        sup.step()
        assert sink.zero_cmd_vel_calls == 1

    def test_telemetry_refreshes_the_loss_detector(self, env) -> None:
        link, clock, sink, sup = env
        link.last.script.extend(
            [status_bytes(i) for i in range(6)]
        )  # one STATUS per step
        for _ in range(6):
            clock.advance(0.3)  # 300 ms gaps: each alone is under 500 ms
            sup.step()
        assert sup.state is LinkState.LINK_UP
        assert sink.zero_cmd_vel_calls == 0
        assert any(s is not None and not stale for s, stale in sink.statuses)

    def test_any_telemetry_class_counts_not_only_status(self, env) -> None:
        link, clock, _sink, sup = env
        link.last.script.append(odom_bytes())
        clock.advance(0.4)
        sup.step()  # ODOM refreshes the detector
        clock.advance(0.4)
        sup.step()
        assert sup.state is LinkState.LINK_UP

    def test_decodable_encoders_and_sample_refresh_the_detector(self, env) -> None:
        # ENCODERS/SAMPLE are never published, but a clean decode still
        # counts as liveness evidence (validation-only decode).
        link, clock, _sink, sup = env
        link.last.script.append(encoders_bytes())
        clock.advance(0.4)
        sup.step()
        assert sup.state is LinkState.LINK_UP
        link.last.script.append(sample_bytes())
        clock.advance(0.4)
        sup.step()
        assert sup.state is LinkState.LINK_UP

    @pytest.mark.parametrize(
        "msg_id",
        [
            int(codec.MsgId.STATUS),
            int(codec.MsgId.ODOM),
            int(codec.MsgId.ENCODERS),
            int(codec.MsgId.SAMPLE),
        ],
    )
    def test_malformed_telemetry_does_not_refresh_the_detector(
        self, env, msg_id: int
    ) -> None:
        # CRC-valid but body-invalid: skipped from publishing *and* not
        # liveness evidence, so the 500 ms window still expires.
        link, clock, sink, sup = env
        link.last.script.append(malformed_telemetry_bytes(msg_id))
        clock.advance(0.6)
        sup.step()
        assert sup.state is LinkState.STALE
        assert sink.zero_cmd_vel_calls == 1
        assert sink.statuses == []  # malformed frames publish nothing

    def test_malformed_only_stream_cannot_suppress_stale(self, env) -> None:
        link, clock, sink, sup = env
        link.last.script.extend(
            [malformed_telemetry_bytes(int(codec.MsgId.STATUS))] * 8
        )
        for _ in range(8):  # a frame every 100 ms: none of them counts
            clock.advance(0.1)
            sup.step()
        assert sup.state is LinkState.STALE
        assert sink.zero_cmd_vel_calls == 1

    def test_mixed_stream_refreshes_only_on_valid_frames(self, env) -> None:
        link, clock, sink, sup = env
        pattern = [
            malformed_telemetry_bytes(int(codec.MsgId.STATUS)),
            status_bytes(1),
            malformed_telemetry_bytes(int(codec.MsgId.ODOM)),
            status_bytes(2),
        ]
        link.last.script.extend(pattern * 2)
        for _ in range(8):  # 200 ms steps: valid frames every 400 ms hold the link
            clock.advance(0.2)
            sup.step()
        assert sup.state is LinkState.LINK_UP
        assert len(sink.statuses) == 4  # only the decodable STATUS frames
        # Validity stops, malformed frames keep flowing: loss fires.
        link.last.script.extend(
            [malformed_telemetry_bytes(int(codec.MsgId.STATUS))] * 3
        )
        clock.advance(0.6)
        sup.step()
        assert sup.state is LinkState.STALE

    def test_link_lost_exception_enters_stale(self, env) -> None:
        link, _clock, sink, sup = env
        link.last.script.append(LinkLost("peer died"))
        sup.step()
        assert sup.state is LinkState.STALE
        assert sink.zero_cmd_vel_calls == 1

    def test_stale_status_keeps_publishing_at_1hz(self, env) -> None:
        link, clock, sink, sup = env
        link.last.script.append(status_bytes(packet_number=7))
        sup.step()  # capture a last-known status
        clock.advance(0.6)
        sup.step()  # → STALE
        stale_before = sum(1 for _, s in sink.statuses if s)
        clock.advance(1.0)
        sup.step()
        clock.advance(1.0)
        sup.step()
        stale_after = sum(1 for _, s in sink.statuses if s)
        assert stale_after - stale_before == 2  # one per second while stale
        last_status, last_stale = sink.statuses[-1]
        assert last_stale and last_status is not None
        assert last_status.packet_number == 7  # last-known values, flagged stale

    def test_no_status_publish_before_first_frame(self) -> None:
        # A session that never saw STATUS publishes nothing until the
        # loss detector fires (then stale heartbeats carry status=None).
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 5.0})
        sup = BridgeSupervisor(link, sink=sink, clock=clock, poll_timeout=0.0)
        sup.connect_once()
        sup.step()
        assert sink.statuses == []
        clock.advance(0.6)
        sup.step()  # → STALE (no status publish on the transition itself)
        clock.advance(1.0)
        sup.step()  # first stale heartbeat
        assert sink.statuses[-1] == (None, True)


class TestCmdVelGating:
    def test_cmd_vel_forwarded_while_link_up(self, env) -> None:
        link, _clock, _sink, sup = env
        sup.submit_cmd_vel(0.5, 0.25)
        sup.step()
        msgs = sent_msgs(link.last)
        assert (int(codec.MsgId.CMD_VEL), 2) in msgs  # HELLO=0, CFG_GET=1
        frame = codec.frame_decode(link.last.written[-1])
        fields = codec.cmd_vel_decode(frame.body)
        assert (fields.v_m_s, fields.w_rad_s) == pytest.approx((0.5, 0.25))

    def test_latest_value_only_no_buffering(self, env) -> None:
        link, _clock, _sink, sup = env
        sup.submit_cmd_vel(0.1, 0.0)
        sup.submit_cmd_vel(0.2, 0.0)
        sup.submit_cmd_vel(0.3, 0.0)  # only this one may reach the wire
        sup.step()
        cmd_frames = [
            codec.cmd_vel_decode(codec.frame_decode(w).body)
            for w in link.last.written
            if codec.frame_decode(w).msg_id == int(codec.MsgId.CMD_VEL)
        ]
        assert len(cmd_frames) == 1
        assert cmd_frames[0].v_m_s == pytest.approx(0.3)

    def test_cmd_vel_ignored_while_stale_and_never_replayed(self, env) -> None:
        link, clock, sink, sup = env
        sup.enter_stale("test")
        sup.submit_cmd_vel(0.9, 0.9)  # must be dropped, not queued
        # Reconnect with a fresh scripted session on the backoff boundary.
        link.outcomes.append({"status_hz": 5.0})
        clock.advance(0.5)
        sup.step()
        assert sup.state is LinkState.LINK_UP
        sup.step()
        sup.step()
        assert not any(m == int(codec.MsgId.CMD_VEL) for m, _ in sent_msgs(link.last))
        assert sink.zero_cmd_vel_calls == 1  # fresh session: no spurious zero

    def test_pending_cmd_dropped_on_entering_stale(self, env) -> None:
        link, clock, _sink, sup = env
        sup.submit_cmd_vel(0.7, 0.0)  # pending, not yet stepped out
        sup.enter_stale("test")
        link.outcomes.append({"status_hz": 5.0})
        clock.advance(0.5)
        sup.step()
        assert sup.state is LinkState.LINK_UP
        sup.step()
        assert not any(m == int(codec.MsgId.CMD_VEL) for m, _ in sent_msgs(link.last))


class TestB6TelemetryFloor:
    def test_status_hz_zero_is_raised_live_at_hello(self) -> None:
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 0.0})
        sup = BridgeSupervisor(link, sink=sink, clock=clock, poll_timeout=0.0)
        sup.connect_once()
        assert cfg_set_values(link.last) == [TELEM_FLOOR_HZ]
        # Never CFG_SAVE (nvram §10): the raise is live-only.
        assert not any(m == int(codec.MsgId.CFG_SAVE) for m, _ in sent_msgs(link.last))

    def test_nonzero_status_hz_is_left_alone(self, env) -> None:
        link, _clock, _sink, _sup = env  # connected with status_hz=5.0
        assert cfg_set_values(link.last) == []

    def test_muted_heartbeat_reraises_before_declaring_loss(self, env) -> None:
        link, clock, _sink, sup = env
        # A command ACKed after the last telemetry proves the link is
        # alive: STATUS silence is a muted heartbeat (another client set
        # telem.status_hz=0), so the floor is re-raised first (§3.2 B6).
        clock.advance(0.1)  # the ACK lands after the last telemetry
        sup.submit_cmd_vel(0.4, 0.0)
        sup.step()  # sends CMD_VEL, auto-ACKed at t0+0.1
        clock.advance(0.6)  # STATUS silent past the 500 ms bound
        sup.step()
        assert sup.state is LinkState.LINK_UP  # NOT declared lost
        assert cfg_set_values(link.last) == [TELEM_FLOOR_HZ]  # the re-raise went out
        # If STATUS stays silent, the next window declares loss.
        clock.advance(0.6)
        sup.step()
        assert sup.state is LinkState.STALE

    def test_restore_on_shutdown_only_when_bridge_still_owns_value(self) -> None:
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 0.0})
        sup = BridgeSupervisor(link, sink=sink, clock=clock, poll_timeout=0.0)
        sup.connect_once()
        # The fake's live value followed the bridge's CFG_SET (still the
        # floor), so teardown restores the saved previous value (0.0).
        sup.shutdown()
        assert cfg_set_values(link.last) == [TELEM_FLOOR_HZ, 0.0]  # raise, then restore

    def test_restore_skipped_when_third_party_changed_value(self) -> None:
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 0.0})
        sup = BridgeSupervisor(link, sink=sink, clock=clock, poll_timeout=0.0)
        sup.connect_once()
        # A console client raised the rate to 10 in the meantime: the
        # bridge must leave the third-party value untouched (v0.6).
        link.last.status_hz = 10.0
        sup.shutdown()
        assert cfg_set_values(link.last) == [TELEM_FLOOR_HZ]  # only the original raise


class TestMinimumRateHeartbeat:
    """B6 floor vs the 500 ms detector (protocol §3.2).

    The floor exists to *feed* the detector with margin: at the floor
    rate a healthy STATUS-only session must stay LINK_UP, while the
    retired 1 Hz rate provably trips stale — the reason the floor moved
    to 4 Hz (4 Hz => 250 ms gap, 2x margin under the 500 ms deadline).
    """

    def test_floor_value_is_pinned(self) -> None:
        # Contract pin: the agreed floor is 4 Hz. An accidental revert
        # to 1.0 fails here *and* in the minimum-rate test below.
        assert TELEM_FLOOR_HZ == 4.0

    def test_status_only_at_floor_never_goes_stale(self, env) -> None:
        # A healthy peer streaming ONLY STATUS at exactly the floor rate
        # (one frame every 1/TELEM_FLOOR_HZ) across 5 s of fake time:
        # the supervisor must never enter stale.
        link, clock, sink, sup = env
        tick = 0.125  # supervisor polls finer than the STATUS period
        period = 1.0 / TELEM_FLOOR_HZ
        per_period = round(period / tick)
        periods = int(5.0 / period)
        # One STATUS at the end of each period; quiet polls in between.
        script: list[object] = []
        for i in range(periods):
            script.extend([ReadTimeout("quiet step")] * (per_period - 1))
            script.append(status_bytes(i))
        link.last.script.extend(script)
        for _ in range(periods * per_period):
            clock.advance(tick)
            sup.step()
            assert sup.state is LinkState.LINK_UP
        assert sink.zero_cmd_vel_calls == 0
        assert sink.stale_edges == []
        assert len(sink.statuses) == periods  # every STATUS published fresh

    def test_one_hz_stream_trips_stale_under_500ms_detector(self, env) -> None:
        # Documents WHY the floor moved: a healthy peer streaming STATUS
        # at the retired 1 Hz rate still leaves 1000 ms gaps, which the
        # unchanged 500 ms detector cannot tolerate — stale fires before
        # the next (healthy) STATUS ever arrives.
        link, clock, sink, sup = env
        tick = 0.125
        script: list[object] = []
        for i in range(4):  # 4 s of 1 Hz STATUS
            script.extend([ReadTimeout("quiet step")] * (8 - 1))
            script.append(status_bytes(i))
        link.last.script.extend(script)
        tripped_at = None
        for step in range(32):
            clock.advance(tick)
            sup.step()
            if sup.state is LinkState.STALE:
                tripped_at = (step + 1) * tick
                break
        assert tripped_at is not None  # the 1 Hz rate cannot hold the link
        assert tripped_at <= 0.5 + tick  # fires on the first 1 s gap
        assert sink.zero_cmd_vel_calls == 1

    def test_total_silence_goes_stale_within_deadline_plus_one_tick(self, env) -> None:
        # Actual link failure: no telemetry at all, and no ACKed commands
        # to feed the muted-heartbeat path — stale must fire at the 500 ms
        # deadline, late by at most one supervisor tick.
        link, clock, sink, sup = env
        tick = 0.125  # exactly representable: 4 ticks == 0.5 s
        for _ in range(4):  # up to exactly 500 ms: still LINK_UP (inclusive)
            clock.advance(tick)
            sup.step()
            assert sup.state is LinkState.LINK_UP
        clock.advance(tick)  # first tick past the deadline
        sup.step()
        assert sup.state is LinkState.STALE
        assert sink.zero_cmd_vel_calls == 1
        assert sink.stale_edges == [True]
        # The muted path never fired: nothing was ACKed after the last telemetry.
        assert cfg_set_values(link.last) == []
