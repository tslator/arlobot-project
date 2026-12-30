"""test_link_session.py — window-1 session client against a scripted peer.

Covers the H0 session/retry requirement: HELLO gate + major-version
refusal (§2), seq counter (free-running, wraps, §1.2), ACK/NACK matching
with the frozen 100 ms/500 ms budgets and ≤3 retries (§3.1–§3.2),
telemetry interleaving, fire-and-forget sends (§3.4), link-loss
propagation, and the ADR-0020 reconnect backoff schedule.
"""

from __future__ import annotations

from collections import deque

import pytest
from arlobot.gen import codec
from arlobot.link import (
    AckTimeoutError,
    LinkClient,
    LinkFaultError,
    LinkLost,
    PortBusyError,
    ReadTimeout,
    TransportError,
    VersionMismatchError,
    backoff_delays,
    connect_with_backoff,
)

TIMEOUT = object()  # script marker: this read times out


class FakeTransport:
    """Scripted transport: reads pop a script item, writes are recorded."""

    def __init__(self, script: list[object] | None = None) -> None:
        self.script: deque[object] = deque(script or [])
        self.written: list[bytes] = []
        self.closed = False
        self.read_timeouts = 0
        self.read_budgets: list[float] = []

    def read(self, timeout: float) -> bytes:
        self.read_budgets.append(timeout)
        if not self.script:
            self.read_timeouts += 1
            raise ReadTimeout("script exhausted")
        item = self.script.popleft()
        if item is TIMEOUT:
            self.read_timeouts += 1
            raise ReadTimeout("scripted")
        if isinstance(item, BaseException):
            raise item
        assert isinstance(item, bytes)
        return item

    def write(self, data: bytes) -> None:
        self.written.append(bytes(data))

    def close(self) -> None:
        self.closed = True


def ack_bytes(ref_id: int, ref_seq: int) -> bytes:
    body = codec.ack_encode(codec.AckFields(ref_id=ref_id, ref_seq=ref_seq))
    return codec.frame_encode(int(codec.MsgId.ACK), 0, body)


def nack_bytes(ref_id: int, ref_seq: int, err: int) -> bytes:
    body = codec.nack_encode(
        codec.NackFields(ref_id=ref_id, ref_seq=ref_seq, err_code=err)
    )
    return codec.frame_encode(int(codec.MsgId.NACK), 0, body)


def hello_ack_bytes(major: int = 0, minor: int = 6) -> bytes:
    body = codec.hello_ack_encode(
        codec.HelloAckFields(
            major=major,
            minor=minor,
            fw_maj=0,
            fw_min=0,
            fw_patch=0,
            board_id=0x51C7_0001,  # frozen sim constant (protocol §2 C1)
            caps=int(codec.CapBit.SIM),
            max_sample_hz=100,
            git_hash="sim00000",
            build_date=0,
        )
    )
    return codec.frame_encode(int(codec.MsgId.HELLO_ACK), 0, body)


def status_bytes(packet_number: int = 0) -> bytes:
    body = codec.status_encode(
        codec.StatusFields(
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
    )
    return codec.frame_encode(int(codec.MsgId.STATUS), 0, body)


def cfg_snapshot_bytes(key: int = 0x0001, value: float = 1.0) -> bytes:
    body = codec.cfg_snapshot_encode(codec.CfgSnapshotFields(key=key, value=value))
    return codec.frame_encode(int(codec.MsgId.CFG_SNAPSHOT), 0, body)


def make_client(
    script: list[object] | None = None,
) -> tuple[LinkClient, FakeTransport]:
    transport = FakeTransport(script)
    return LinkClient(transport), transport


class TestHello:
    def test_success(self) -> None:
        client, transport = make_client([hello_ack_bytes()])
        ack = client.hello()
        assert ack.board_id == 0x51C7_0001
        assert client.hello_ack is ack
        # Exactly one HELLO frame on the wire, seq 0, §4 body.
        assert len(transport.written) == 1
        sent = codec.frame_decode(transport.written[0])
        assert sent.msg_id == int(codec.MsgId.HELLO)
        assert sent.seq == 0
        fields = codec.hello_decode(sent.body)
        assert fields.major == 0 and fields.minor == 6
        assert len(fields.host_id) == 16

    def test_nack_version_mismatch_refuses(self) -> None:
        client, _ = make_client(
            [
                nack_bytes(
                    int(codec.MsgId.HELLO),
                    0,
                    int(codec.NackCode.VERSION_MISMATCH),
                )
            ]
        )
        with pytest.raises(VersionMismatchError, match="VERSION_MISMATCH"):
            client.hello()

    def test_ack_major_mismatch_refuses(self) -> None:
        client, _ = make_client([hello_ack_bytes(major=1)])
        with pytest.raises(VersionMismatchError):
            client.hello()

    def test_host_id_length_enforced(self) -> None:
        with pytest.raises(ValueError):
            LinkClient(FakeTransport(), host_id="too-short")


class TestCommand:
    def test_ack(self) -> None:
        body = codec.set_mode_encode(codec.SetModeFields(mode=1))
        client, transport = make_client([ack_bytes(int(codec.MsgId.SET_MODE), 0)])
        result = client.command(int(codec.MsgId.SET_MODE), body)
        assert result.ok
        assert result.seq == 0
        sent = codec.frame_decode(transport.written[0])
        assert sent.msg_id == int(codec.MsgId.SET_MODE)
        assert sent.body == body

    def test_nack_is_a_result_not_an_exception(self) -> None:
        client, _ = make_client(
            [nack_bytes(int(codec.MsgId.CMD_VEL), 0, int(codec.NackCode.WRONG_MODE))]
        )
        result = client.command(int(codec.MsgId.CMD_VEL), b"\x00" * 8)
        assert not result.ok
        assert result.nack_code == int(codec.NackCode.WRONG_MODE)

    def test_slow_ack_commands_succeed(self) -> None:
        # CFG_SAVE / CAL_WRITE_TABLE take the 500 ms budget (§3.2 v0.1);
        # the scripted peer ACKs immediately either way.
        for msg_id in (codec.MsgId.CFG_SAVE, codec.MsgId.CAL_WRITE_TABLE):
            client, _ = make_client([ack_bytes(int(msg_id), 0)])
            assert client.command(int(msg_id)).ok

    def test_slow_set_is_exactly_the_two_commit_commands(self) -> None:
        # The generated codec is the single source of truth (§3.2 v0.1):
        # only CFG_SAVE and CAL_WRITE_TABLE leave the 100 ms budget.
        assert set(codec.TIMING_ACK_SLOW_MESSAGES) == {"CFG_SAVE", "CAL_WRITE_TABLE"}
        assert codec.TIMING_ACK_EXPECTED_SLOW_MS == 500
        assert codec.TIMING_ACK_EXPECTED_MS == 100

    def _read_budgets(self, msg_id: int) -> list[float]:
        """Per-attempt read budgets for one command: a frozen clock plus
        an empty script (every read times out) makes each budget exactly
        the configured ACK timeout, and the retries exhaust to
        LinkFaultError after 1 send + ≤3 retries (§3.1)."""
        transport = FakeTransport([])
        client = LinkClient(transport, clock=lambda: 0.0)
        with pytest.raises(LinkFaultError):
            client.command(int(msg_id))
        assert len(transport.written) == 1 + codec.TIMING_COMMAND_RETRIES
        return transport.read_budgets

    def test_slow_commands_get_the_500ms_budget(self) -> None:
        for name in codec.TIMING_ACK_SLOW_MESSAGES:
            budgets = self._read_budgets(int(codec.MsgId[name]))
            assert budgets == [0.5] * (1 + codec.TIMING_COMMAND_RETRIES), name

    def test_all_other_commands_get_the_100ms_budget(self) -> None:
        slow = {int(codec.MsgId[n]) for n in codec.TIMING_ACK_SLOW_MESSAGES}
        for msg_id in codec.MsgId:
            if int(msg_id) in slow:
                continue
            budgets = self._read_budgets(int(msg_id))
            assert budgets == [0.1] * (1 + codec.TIMING_COMMAND_RETRIES), msg_id.name

    def test_retry_resends_identical_frame(self) -> None:
        client, transport = make_client(
            [TIMEOUT, ack_bytes(int(codec.MsgId.SET_MODE), 0)]
        )
        result = client.command(int(codec.MsgId.SET_MODE), b"\x00")
        assert result.ok
        assert len(transport.written) == 2
        assert transport.written[0] == transport.written[1]  # same seq

    def test_retries_exhaust_to_link_fault(self) -> None:
        client, transport = make_client([TIMEOUT] * 99)
        with pytest.raises(LinkFaultError):
            client.command(int(codec.MsgId.SET_MODE), b"\x00")
        # 1 initial send + 3 retries (§3.2 "≤ 3"), then report.
        assert len(transport.written) == 1 + codec.TIMING_COMMAND_RETRIES

    def test_ack_timeout_is_a_link_fault(self) -> None:
        # Callers that only catch LinkFaultError keep working unchanged.
        assert issubclass(AckTimeoutError, LinkFaultError)

    def test_retries_override_sends_a_single_attempt(self) -> None:
        # A latency-first caller (teleop CMD_VEL, console session) trades
        # the retry budget for speed: one send, then AckTimeoutError.
        client, transport = make_client([TIMEOUT] * 99)
        with pytest.raises(AckTimeoutError):
            client.command(int(codec.MsgId.CMD_VEL), b"\x00" * 8, retries=0)
        assert len(transport.written) == 1

    def test_retries_override_still_awaits_an_arriving_ack(self) -> None:
        client, _ = make_client([ack_bytes(int(codec.MsgId.CMD_VEL), 0)])
        assert client.command(int(codec.MsgId.CMD_VEL), b"\x00" * 8, retries=0).ok

    def test_retries_override_is_capped_at_the_spec_budget(self) -> None:
        # §3.2 caps retries at 3: an override above the cap cannot widen
        # the frozen budget.
        client, transport = make_client([TIMEOUT] * 99)
        with pytest.raises(LinkFaultError):
            client.command(int(codec.MsgId.SET_MODE), b"\x00", retries=9)
        assert len(transport.written) == 1 + codec.TIMING_COMMAND_RETRIES

    def test_telemetry_interleaved_before_ack(self) -> None:
        status = codec.frame_encode(int(codec.MsgId.STATUS), 0, b"\x00" * 29)
        client, _ = make_client([status, ack_bytes(int(codec.MsgId.SET_MODE), 0)])
        assert client.command(int(codec.MsgId.SET_MODE), b"\x00").ok
        frames = client.poll()
        assert [f.msg_id for f in frames] == [int(codec.MsgId.STATUS)]

    def test_seq_increments_and_wraps(self) -> None:
        client, _ = make_client(
            [
                ack_bytes(int(codec.MsgId.SET_MODE), 0xFE),
                ack_bytes(int(codec.MsgId.SET_MODE), 0xFF),
                ack_bytes(int(codec.MsgId.SET_MODE), 0x00),
            ]
        )
        client._seq = 0xFE
        for expected in (0xFE, 0xFF, 0x00):  # free-running u8 wrap (§1.2)
            result = client.command(int(codec.MsgId.SET_MODE), b"\x00")
            assert result.ok and result.seq == expected
        assert client.seq == 0x01

    def test_send_unacked_bypasses_window(self) -> None:
        client, transport = make_client([])  # any read would time out
        seq = client.send_unacked(int(codec.MsgId.RAW_MOTOR), b"\x01\x02")
        assert seq == 0
        assert transport.read_timeouts == 0
        sent = codec.frame_decode(transport.written[0])
        assert sent.msg_id == int(codec.MsgId.RAW_MOTOR)

    def test_link_lost_propagates_immediately(self) -> None:
        client, _ = make_client([LinkLost("unplug")])
        with pytest.raises(LinkLost):
            client.command(int(codec.MsgId.SET_MODE), b"\x00")

    def test_close_closes_transport(self) -> None:
        client, transport = make_client()
        client.close()
        assert transport.closed


class TestCoalescedFrames:
    """Frames coalesced with the matching response in one transport read
    are preserved for ``poll``, not dropped (arlobot-47w9.6)."""

    def test_ack_then_status_in_one_read(self) -> None:
        client, _ = make_client(
            [ack_bytes(int(codec.MsgId.SET_MODE), 0) + status_bytes()]
        )
        assert client.command(int(codec.MsgId.SET_MODE), b"\x00").ok
        frames = client.poll()
        assert [f.msg_id for f in frames] == [int(codec.MsgId.STATUS)]

    def test_status_then_ack_in_one_read(self) -> None:
        # Guard: pre-match telemetry was already queued; the fix must
        # not regress that path.
        client, _ = make_client(
            [status_bytes() + ack_bytes(int(codec.MsgId.SET_MODE), 0)]
        )
        assert client.command(int(codec.MsgId.SET_MODE), b"\x00").ok
        frames = client.poll()
        assert [f.msg_id for f in frames] == [int(codec.MsgId.STATUS)]

    def test_ack_then_multiple_telemetry_in_one_read(self) -> None:
        client, _ = make_client(
            [
                ack_bytes(int(codec.MsgId.SET_MODE), 0)
                + status_bytes()
                + cfg_snapshot_bytes()
            ]
        )
        assert client.command(int(codec.MsgId.SET_MODE), b"\x00").ok
        frames = client.poll()
        assert [f.msg_id for f in frames] == [
            int(codec.MsgId.STATUS),
            int(codec.MsgId.CFG_SNAPSHOT),
        ]

    def test_hello_ack_then_status_in_one_read(self) -> None:
        # The expect-frame path (HELLO) preserves post-match frames too.
        client, _ = make_client([hello_ack_bytes() + status_bytes()])
        assert client.hello().board_id == 0x51C7_0001
        frames = client.poll()
        assert [f.msg_id for f in frames] == [int(codec.MsgId.STATUS)]


class TestPoll:
    def test_poll_never_reads_with_a_zero_budget(self) -> None:
        # Regression (arlobot-7gi): when the wall clock crossed the poll
        # deadline between iterations, poll handed read(0.0) to the
        # transport — a TCP socket then goes non-blocking and the
        # resulting EAGAIN surfaced as spurious link loss under load.
        status = codec.frame_encode(int(codec.MsgId.STATUS), 0, b"\x00" * 29)
        budgets: list[float] = []

        class DriftTransport:
            """Every read returns one STATUS frame and records its budget."""

            def read(self, timeout: float) -> bytes:
                budgets.append(timeout)
                return status

            def write(self, data: bytes) -> None:
                pass

            def close(self) -> None:
                pass

        # Scripted clock (deadline base, flush, budget, feed, check …):
        # the 0.05 deadline is reached exactly when the second read's
        # budget is computed — the old race window that produced 0.0.
        ticks = iter([0.0, 0.0, 0.0, 0.04, 0.049, 0.049, 0.05, 0.06, 0.06])
        client = LinkClient(DriftTransport(), clock=lambda: next(ticks))
        frames = client.poll(0.05)
        assert [f.msg_id for f in frames] == [int(codec.MsgId.STATUS)] * 2
        assert budgets and all(b > 0.0 for b in budgets)


class TestReconnect:
    def test_backoff_schedule(self) -> None:
        delays = backoff_delays()
        assert [next(delays) for _ in range(6)] == [0.5, 1.0, 2.0, 4.0, 5.0, 5.0]

    def test_reconnect_backoff_then_success(self) -> None:
        slept: list[float] = []
        attempts = {"n": 0}

        def connect_fn() -> LinkClient:
            attempts["n"] += 1
            if attempts["n"] < 3:
                raise LinkLost("port gone")
            client, _ = make_client()
            return client

        client = connect_with_backoff(connect_fn, sleep=slept.append)
        assert isinstance(client, LinkClient)
        assert slept == [0.5, 1.0]  # ADR-0020: 0.5 s → 1 s → …

    def test_port_busy_is_terminal(self) -> None:
        slept: list[float] = []

        def connect_fn() -> LinkClient:
            raise PortBusyError("/dev/ttyACM0")

        with pytest.raises(PortBusyError, match="port busy — use --via-bridge"):
            connect_with_backoff(connect_fn, sleep=slept.append)
        assert slept == []  # never a silent retry (ADR-0026 decision 2)

    def test_max_attempts_gives_up(self) -> None:
        slept: list[float] = []

        def connect_fn() -> LinkClient:
            raise TransportError("still down")

        with pytest.raises(TransportError):
            connect_with_backoff(connect_fn, sleep=slept.append, max_attempts=2)
        assert slept == [0.5]
