"""test_console_session.py — console core unit tests (no hardware, no sleeps).

Reuses the ``bridge_fakes`` scripted-peer pattern: a fake clock advanced
by hand and a fake MCU-twin transport, plus two small gate wrappers that
park the reader thread mid-command so command-path ordering (priority
preemption, latest-value overwrite, PONG RTT) is asserted
deterministically instead of raced:

* HELLO lifecycle: connect runs the gate, version mismatch is terminal
  and leaves nothing open;
* reader thread: STATUS → store + event, 500 ms loss flag with
  recovery, clean shutdown (including parked mid-poll);
* command paths: FIFO serialization (window-1), ESTOP priority-slot
  preemption, CMD_VEL latest-value drop-intermediate;
* TelemetryStore: cadence rate, loss-window boundary/edges, PONG RTT.
"""

from __future__ import annotations

import threading
import time
from collections.abc import Callable

import pytest
from arlobot.console import (
    ConsoleEvent,
    ConsoleEventKind,
    ConsoleNotConnectedError,
    ConsoleSession,
    TelemetryStore,
)
from arlobot.gen import codec
from arlobot.link import LinkLost, ReadTimeout, VersionMismatchError
from bridge_fakes import (
    FakeClock,
    FakeTransport,
    hello_ack_bytes,
    sent_msgs,
    status_bytes,
)


def pong_bytes(t_ms: int = 0) -> bytes:
    body = codec.pong_encode(codec.PongFields(t_ms=t_ms))
    return codec.frame_encode(int(codec.MsgId.PONG), 0, body)


def wait_until(
    pred: Callable[[], bool], *, timeout: float = 2.0, what: str = "condition"
) -> None:
    """Real-time bounded wait (the *session* clock stays fake)."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if pred():
            return
        time.sleep(0.002)
    raise AssertionError(f"timed out waiting for {what}")


class EventRecorder:
    """Thread-safe event sink with wait helpers."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self.events: list[ConsoleEvent] = []

    def __call__(self, event: ConsoleEvent) -> None:
        with self._lock:
            self.events.append(event)

    def count(self, kind: ConsoleEventKind) -> int:
        with self._lock:
            return sum(1 for e in self.events if e.kind is kind)

    def of(self, kind: ConsoleEventKind) -> list[ConsoleEvent]:
        with self._lock:
            return [e for e in self.events if e.kind is kind]

    def wait_count(self, kind: ConsoleEventKind, n: int) -> None:
        wait_until(
            lambda: self.count(kind) >= n,
            what=f"{n}x {kind.name} event",
        )


class GateTransport(FakeTransport):
    """FakeTransport that parks the *first read after a write of
    ``gate_msg_id``* until the test releases it — the reader is then
    provably mid-command while the test enqueues more work."""

    def __init__(self, gate_msg_id: int, **kwargs: object) -> None:
        super().__init__(**kwargs)
        self.gate_msg_id = gate_msg_id
        self.entered = threading.Event()
        self.release = threading.Event()
        self._armed = False

    def write(self, data: bytes) -> None:
        super().write(data)
        try:
            frame = codec.frame_decode(data)
        except codec.CodecError:
            return
        if frame.msg_id == self.gate_msg_id:
            self._armed = True

    def read(self, timeout: float) -> bytes:
        if self._armed:
            self._armed = False
            self.entered.set()
            assert self.release.wait(5.0), "test never released the gate"
        return super().read(timeout)


class ParkingTransport(FakeTransport):
    """FakeTransport whose reads park on ``stop_event`` once armed —
    simulates a real transport parked inside ``poll``'s read."""

    def __init__(self, stop_event: threading.Event, **kwargs: object) -> None:
        super().__init__(**kwargs)
        self._stop = stop_event
        self.block_reads = False

    def read(self, timeout: float) -> bytes:
        if self.block_reads:
            self._stop.wait(5.0)
            raise ReadTimeout("released by stop")
        return super().read(timeout)


def make_session(
    transport: FakeTransport, clock: FakeClock
) -> tuple[ConsoleSession, EventRecorder]:
    session = ConsoleSession(lambda: transport, clock=clock, poll_timeout=0.0)
    recorder = EventRecorder()
    session.subscribe(recorder)
    return session, recorder


@pytest.fixture
def env() -> tuple[FakeTransport, FakeClock, EventRecorder, ConsoleSession]:
    clock = FakeClock()
    transport = FakeTransport()
    session, recorder = make_session(transport, clock)
    session.connect()
    yield transport, clock, recorder, session
    session.shutdown()


class TestHelloLifecycle:
    def test_connect_runs_hello_and_announces(self, env) -> None:
        transport, _clock, recorder, session = env
        assert session.hello_ack is not None
        assert session.connected
        assert transport.written  # HELLO went out
        assert codec.frame_decode(transport.written[0]).msg_id == int(codec.MsgId.HELLO)
        recorder.wait_count(ConsoleEventKind.CONNECTED, 1)
        assert recorder.of(ConsoleEventKind.CONNECTED)[0].payload is session.hello_ack

    def test_version_mismatch_is_terminal_and_cleans_up(self) -> None:
        clock = FakeClock()
        transport = FakeTransport(script=[hello_ack_bytes(major=1)])
        session, recorder = make_session(transport, clock)
        with pytest.raises(
            VersionMismatchError, match=r"^peer protocol major 1 refused \(host is 0\)$"
        ):
            session.connect()
        assert transport.closed  # nothing left open
        assert not session.connected
        assert recorder.count(ConsoleEventKind.CONNECTED) == 0
        session.shutdown()  # safe on a never-connected session

    def test_shutdown_joins_thread_and_closes(self, env) -> None:
        transport, _clock, recorder, session = env
        thread = session._thread
        assert thread is not None and thread.is_alive()
        session.shutdown()
        assert not thread.is_alive()
        assert transport.closed
        assert not session.connected
        recorder.wait_count(ConsoleEventKind.DISCONNECTED, 1)
        session.shutdown()  # idempotent: one DISCONNECTED only
        assert recorder.count(ConsoleEventKind.DISCONNECTED) == 1

    def test_shutdown_while_reader_parked_mid_poll(self) -> None:
        clock = FakeClock()
        transport = ParkingTransport(threading.Event())
        session = ConsoleSession(lambda: transport, clock=clock, poll_timeout=0.0)
        session.connect()
        transport._stop = session._stop  # parked reads release on shutdown
        transport.block_reads = True
        session.shutdown()  # stop event releases the parked read
        assert transport.closed
        assert not session.connected

    def test_commands_require_connection(self) -> None:
        clock = FakeClock()
        session, _recorder = make_session(FakeTransport(), clock)
        with pytest.raises(
            ConsoleNotConnectedError, match="^ConsoleSession is not connected$"
        ) as exc_info:
            session.submit(int(codec.MsgId.CFG_SAVE))
        assert isinstance(exc_info.value, RuntimeError)
        with pytest.raises(
            ConsoleNotConnectedError, match="^ConsoleSession is not connected$"
        ):
            session.send_estop()
        with pytest.raises(
            ConsoleNotConnectedError, match="^ConsoleSession is not connected$"
        ):
            session.send_cmd_vel(0.1, 0.0)


class TestReaderTelemetry:
    def test_status_feeds_store_and_event(self, env) -> None:
        transport, clock, recorder, session = env
        transport.script.append(status_bytes(packet_number=7))
        recorder.wait_count(ConsoleEventKind.STATUS_UPDATED, 1)
        assert session.store.latest_status is not None
        assert session.store.latest_status.packet_number == 7
        # Second STATUS 200 ms later → cadence rate 5 Hz.
        clock.advance(0.2)
        transport.script.append(status_bytes(packet_number=8))
        recorder.wait_count(ConsoleEventKind.STATUS_UPDATED, 2)
        assert session.store.frame_rate_hz == pytest.approx(5.0)
        assert session.store.last_frame_time == clock.now

    def test_loss_flag_after_500ms_and_recovery(self, env) -> None:
        transport, clock, recorder, session = env
        transport.script.append(status_bytes())
        recorder.wait_count(ConsoleEventKind.STATUS_UPDATED, 1)
        clock.advance(0.501)
        recorder.wait_count(ConsoleEventKind.LINK_LOST, 1)
        assert session.store.link_lost
        # Recovery: a fresh STATUS clears the flag (no extra event kind).
        clock.advance(0.05)
        transport.script.append(status_bytes(packet_number=9))
        wait_until(lambda: not session.store.link_lost, what="link_lost flag to clear")
        assert recorder.count(ConsoleEventKind.LINK_LOST) == 1  # one edge only
        assert session.store.latest_status is not None
        assert session.store.latest_status.packet_number == 9

    def test_transport_death_disconnects_and_closes(self) -> None:
        clock = FakeClock()
        transport = FakeTransport()
        session, recorder = make_session(transport, clock)
        session.connect()
        transport.script.append(LinkLost("cable out"))
        recorder.wait_count(ConsoleEventKind.DISCONNECTED, 1)
        assert session.store.link_lost
        assert not session.connected  # reader exited
        assert transport.closed  # reader's teardown closed it
        session.shutdown()

    def test_bad_callback_does_not_kill_reader(self, env) -> None:
        transport, _clock, _recorder, session = env

        def bad(_event: ConsoleEvent) -> None:
            raise RuntimeError("subscriber bug")

        session.subscribe(bad)
        transport.script.append(status_bytes(packet_number=3))
        wait_until(
            lambda: session.store.latest_status is not None,
            what="store update despite bad callback",
        )
        assert session.connected


class TestCommandPaths:
    def test_fifo_serializes_commands(self, env) -> None:
        transport, _clock, recorder, session = env
        ids = [int(codec.MsgId.ESTOP_CLEAR), int(codec.MsgId.CFG_SAVE)]
        for msg_id in ids:
            session.submit(msg_id)
        recorder.wait_count(ConsoleEventKind.COMMAND_RESULT, 2)
        results = [e.payload for e in recorder.of(ConsoleEventKind.COMMAND_RESULT)]
        assert [r.msg_id for r in results] == ids  # FIFO order, one at a time
        assert all(r.ok for r in results)
        assert results[0].seq < results[1].seq  # shared free-running seq
        sent = [mid for mid, _seq in sent_msgs(transport)]
        assert sent.index(ids[0]) < sent.index(ids[1])

    def test_estop_priority_slot_preempts_fifo(self) -> None:
        clock = FakeClock()
        gate = GateTransport(int(codec.MsgId.ESTOP_CLEAR))
        session, recorder = make_session(gate, clock)
        session.connect()
        session.submit(int(codec.MsgId.ESTOP_CLEAR))  # A: reader parks here
        session.submit(int(codec.MsgId.CFG_SAVE))  # B: queued behind
        assert gate.entered.wait(2.0)
        session.send_estop()  # priority slot, set while A is in flight
        gate.release.set()
        recorder.wait_count(ConsoleEventKind.COMMAND_RESULT, 3)
        sent = [mid for mid, _seq in sent_msgs(gate)]
        i_a = sent.index(int(codec.MsgId.ESTOP_CLEAR))
        i_e = sent.index(int(codec.MsgId.ESTOP))
        i_b = sent.index(int(codec.MsgId.CFG_SAVE))
        assert i_a < i_e < i_b  # ESTOP jumped the FIFO
        results = [e.payload for e in recorder.of(ConsoleEventKind.COMMAND_RESULT)]
        assert [r.msg_id for r in results] == [
            int(codec.MsgId.ESTOP_CLEAR),
            int(codec.MsgId.ESTOP),
            int(codec.MsgId.CFG_SAVE),
        ]

    def test_cmd_vel_slot_keeps_only_latest_value(self) -> None:
        clock = FakeClock()
        gate = GateTransport(int(codec.MsgId.ESTOP_CLEAR))
        session, recorder = make_session(gate, clock)
        session.connect()
        session.submit(int(codec.MsgId.ESTOP_CLEAR))  # park the reader
        assert gate.entered.wait(2.0)
        for v in (1.0, 2.0, 3.0):  # teleop stream: intermediates must drop
            session.send_cmd_vel(v, 0.0)
        gate.release.set()
        recorder.wait_count(ConsoleEventKind.COMMAND_RESULT, 2)  # A + one CMD_VEL
        cmd_vels = [
            codec.cmd_vel_decode(codec.frame_decode(raw).body)
            for raw in gate.written
            if codec.frame_decode(raw).msg_id == int(codec.MsgId.CMD_VEL)
        ]
        assert len(cmd_vels) == 1  # never a replay queue
        assert cmd_vels[0].v_m_s == pytest.approx(3.0)

    def test_cmd_vel_slot_counts_dropped_intermediates(self) -> None:
        """The drop counter feeds the TUI teleop row (bead arlobot-a4u.7)."""
        clock = FakeClock()
        gate = GateTransport(int(codec.MsgId.ESTOP_CLEAR))
        session, _recorder = make_session(gate, clock)
        session.connect()
        session.submit(int(codec.MsgId.ESTOP_CLEAR))  # park the reader
        assert gate.entered.wait(2.0)
        assert session.cmd_vel_drops == 0
        for v in (1.0, 2.0, 3.0):  # two overwrites before the reader wakes
            session.send_cmd_vel(v, 0.0)
        assert session.cmd_vel_drops == 2
        gate.release.set()
        # The consumed slot is not a drop: still 2 after the send drains.
        _recorder.wait_count(ConsoleEventKind.COMMAND_RESULT, 2)
        assert session.cmd_vel_drops == 2

    def test_ping_records_pong_rtt(self) -> None:
        clock = FakeClock()
        gate = GateTransport(int(codec.MsgId.PING))
        session, _recorder = make_session(gate, clock)
        session.connect()
        session.ping()
        assert gate.entered.wait(2.0)  # reader parked after sending PING
        clock.advance(0.025)
        gate.script.append(pong_bytes(t_ms=0))
        gate.release.set()
        wait_until(lambda: session.store.last_pong_rtt_s is not None, what="PONG RTT")
        assert session.store.last_pong_rtt_s == pytest.approx(0.025)


class TestTelemetryStore:
    def test_frame_rate_tracks_status_cadence(self) -> None:
        store = TelemetryStore()
        store.note_link_up(0.0)
        for i in range(1, 6):
            store.record_status(_status(i), i * 0.2)
        assert store.frame_rate_hz == pytest.approx(5.0)

    def test_loss_window_boundary_and_edges(self) -> None:
        store = TelemetryStore()
        store.note_link_up(0.0)
        assert not store.check_link_loss(0.5)  # boundary: not yet (> rule)
        assert store.check_link_loss(0.501)  # edge
        assert not store.check_link_loss(0.9)  # one edge per episode
        assert store.link_lost
        assert store.record_status(_status(1), 0.601)  # reports recovery
        assert not store.link_lost
        assert not store.record_telemetry(0.7)  # already recovered

    def test_note_link_down_forces_flag(self) -> None:
        store = TelemetryStore()
        store.note_link_up(0.0)
        store.note_link_down()
        assert store.link_lost

    def test_pong_rtt_and_snapshot(self) -> None:
        store = TelemetryStore()
        store.note_link_up(0.0)
        store.record_pong_rtt(0.012, 0.1)
        snap = store.snapshot()
        assert snap.last_pong_rtt_s == 0.012
        assert snap.latest_status is None
        assert not snap.link_lost
        assert snap.last_frame_time == 0.0


def _status(packet_number: int) -> codec.StatusFields:
    return codec.StatusFields(
        mode=0,
        flags=0,
        cmd_age_ms=0,
        v_cmd=0.0,
        w_cmd=0.0,
        v_meas=0.0,
        w_meas=0.0,
        uptime_ms=0,
        packet_number=packet_number,
        resync_count=0,
    )
