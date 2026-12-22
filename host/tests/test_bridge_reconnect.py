"""test_bridge_reconnect.py — the v0.6 §3.2 reconnect policy.

Frozen schedule (ADR-0020, ``arlobot.link.backoff_delays``): first retry
after 0.5 s, then 1 s → 2 s, capped at 5 s. Every attempt is a **fresh
session**: re-open (re-``flock`` for serial) + re-``HELLO`` + B6
re-apply, and nothing buffered is ever replayed. ``PortBusyError``
(port stolen) and ``VersionMismatchError`` (firmware major changed) stay
terminal even mid-reconnect (ADR-0026 decision 2).
"""

from __future__ import annotations

import pytest
from arlobot.bridge import BridgeSupervisor, LinkState, RecordingSink
from arlobot.bridge.b6 import TELEM_FLOOR_HZ
from arlobot.gen import codec
from arlobot.link import LinkLost, PortBusyError, VersionMismatchError
from bridge_fakes import (
    FakeClock,
    ScriptedLink,
    cfg_set_values,
    sent_msgs,
)


def make_supervisor(
    link: ScriptedLink, clock: FakeClock, sink: RecordingSink
) -> BridgeSupervisor:
    return BridgeSupervisor(link, sink=sink, clock=clock, poll_timeout=0.0)


def drop_link(link: ScriptedLink, sup: BridgeSupervisor) -> None:
    """Force the current session into STALE via a transport failure."""
    link.last.script.append(LinkLost("peer died"))
    sup.step()
    assert sup.state is LinkState.STALE


class TestBackoffSchedule:
    def test_0p5_1_2_then_cap_at_5(self) -> None:
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 5.0})  # then always refuses
        sup = make_supervisor(link, clock, sink)
        sup.connect_once()
        drop_link(link, sup)
        t0 = clock.now
        # Attempt times relative to the loss: 0.5, +1, +2, +4, +5, +5.
        expected = [0.5, 1.5, 3.5, 7.5, 12.5, 17.5]
        for i, target in enumerate(expected):
            clock.advance(target - (clock.now - t0))
            sup.step()
            assert link.calls == i + 2, f"attempt {i} at {target}s"
            assert sup.state is LinkState.STALE
        # No attempt before the scheduled instant (checked implicitly:
        # each step above fired exactly at its target).

    def test_no_attempt_before_first_delay_elapses(self) -> None:
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 5.0})
        sup = make_supervisor(link, clock, sink)
        sup.connect_once()
        drop_link(link, sup)
        clock.advance(0.499)
        sup.step()
        assert link.calls == 1  # only the initial connect so far


class TestFreshSessionOnReconnect:
    def test_reconnect_redoes_hello_and_b6(self) -> None:
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 5.0}, {"status_hz": 0.0})
        sup = make_supervisor(link, clock, sink)
        sup.connect_once()
        drop_link(link, sup)
        assert sink.stale_edges == [True]
        clock.advance(0.5)  # first backoff step
        sup.step()
        assert sup.state is LinkState.LINK_UP
        assert sink.stale_edges == [True, False]
        msgs = sent_msgs(link.last)
        assert msgs[0] == (int(codec.MsgId.HELLO), 0)  # fresh session, seq 0
        # B6 re-apply: the new session read the floor and raised it again.
        assert cfg_set_values(link.last) == [TELEM_FLOOR_HZ]

    def test_no_frames_replayed_after_reconnect(self) -> None:
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 5.0}, {"status_hz": 5.0})
        sup = make_supervisor(link, clock, sink)
        sup.connect_once()
        sup.submit_cmd_vel(0.8, 0.4)  # in flight when the link dies
        drop_link(link, sup)
        clock.advance(0.5)
        sup.step()
        assert sup.state is LinkState.LINK_UP
        # The new session carries HELLO/CFG_GET only — no stale cmd_vel.
        ids = [m for m, _ in sent_msgs(link.last)]
        assert int(codec.MsgId.CMD_VEL) not in ids

    def test_reconnect_refused_keeps_backing_off(self) -> None:
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 5.0})
        sup = make_supervisor(link, clock, sink)
        sup.connect_once()
        drop_link(link, sup)
        clock.advance(0.5)
        sup.step()  # attempt fails (factory exhausted → transport error)
        assert sup.state is LinkState.STALE
        assert link.calls == 2
        clock.advance(0.4)
        sup.step()
        assert link.calls == 2  # too early: the next delay is 1 s
        clock.advance(0.6)
        sup.step()
        assert link.calls == 3


class TestTerminalFailuresDuringReconnect:
    def test_port_busy_is_terminal(self) -> None:
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 5.0}, PortBusyError("/dev/ttyACM0"))
        sup = make_supervisor(link, clock, sink)
        sup.connect_once()
        drop_link(link, sup)
        clock.advance(0.5)
        with pytest.raises(PortBusyError, match="port busy — use --via-bridge"):
            sup.step()

    def test_version_mismatch_is_terminal(self) -> None:
        clock = FakeClock()
        sink = RecordingSink()
        link = ScriptedLink({"status_hz": 5.0}, VersionMismatchError("major 1"))
        sup = make_supervisor(link, clock, sink)
        sup.connect_once()
        drop_link(link, sup)
        clock.advance(0.5)
        with pytest.raises(VersionMismatchError):
            sup.step()
