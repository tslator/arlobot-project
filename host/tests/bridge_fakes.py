"""bridge_fakes.py — shared fakes for the bridge-core tests.

Scripted-peer pattern from ``test_link_session.py`` (no hardware, no
simulator needed for the policy tests): a fake clock the tests advance
by hand, and a transport that behaves like a well-behaved MCU twin —
every frame the bridge writes is answered in kind (HELLO → HELLO_ACK,
CFG_GET → CFG_SNAPSHOT + ACK, anything else → ACK with the matching
ref_id/ref_seq). Replies queue up and are drained by the next ``read``,
so a poll can never steal a future command's ACK.

Explicit ``script`` entries (frame bytes or exceptions) take priority
over the auto-replies — that is how tests inject telemetry or kill the
link mid-session.
"""

from __future__ import annotations

from collections import deque

from arlobot.gen import codec
from arlobot.link import ReadTimeout

STATUS_HZ_KEY = int(codec.ConfigKeyId.TELEM_STATUS_HZ)


class FakeClock:
    """Manually advanced monotonic clock."""

    def __init__(self, now: float = 1000.0) -> None:
        self.now = now

    def __call__(self) -> float:
        return self.now

    def advance(self, dt: float) -> None:
        self.now += dt


class FakeTransport:
    """Scripted MCU-twin transport: auto-ACKs writes, reads the script
    first, then queued auto-replies, else times out."""

    def __init__(
        self,
        script: list[object] | None = None,
        *,
        status_hz: float = 5.0,
        auto_ack: bool = True,
    ) -> None:
        self.script: deque[object] = deque(script or [])
        self.pending: deque[bytes] = deque()
        self.written: list[bytes] = []
        self.closed = False
        self.read_timeouts = 0
        self.auto_ack = auto_ack
        # Live config mirror: CFG_SET updates it, CFG_GET reports it.
        self.status_hz = status_hz

    def read(self, timeout: float) -> bytes:
        if self.script:
            item = self.script.popleft()
            if isinstance(item, BaseException):
                raise item
            assert isinstance(item, bytes)
            return item
        if self.pending:
            return self.pending.popleft()
        self.read_timeouts += 1
        raise ReadTimeout("scripted")

    def write(self, data: bytes) -> None:
        self.written.append(bytes(data))
        if not self.auto_ack:
            return
        try:
            frame = codec.frame_decode(data)
        except codec.CodecError:
            return  # not a frame (relay pass-through test): no reply
        self.respond(frame)

    def respond(self, frame: codec.Frame) -> None:
        """Queue the MCU-twin reply to one decoded request frame."""
        if frame.msg_id == int(codec.MsgId.HELLO):
            self.pending.append(hello_ack_bytes())
            return
        if frame.msg_id == int(codec.MsgId.CFG_GET):
            key = codec.cfg_get_decode(frame.body).key
            value = self.status_hz if key == STATUS_HZ_KEY else 0.0
            self.pending.append(cfg_snapshot_bytes(value, key))
        elif frame.msg_id == int(codec.MsgId.CFG_SET):
            fields = codec.cfg_set_decode(frame.body)
            if fields.key == STATUS_HZ_KEY:
                self.status_hz = float(fields.value)
        self.pending.append(ack_bytes(frame.msg_id, frame.seq))

    def close(self) -> None:
        self.closed = True


class ScriptedLink:
    """link_factory stand-in: each call pops the next scripted outcome.

    Outcomes are either a dict of :class:`FakeTransport` kwargs (a fresh
    successful session) or an exception to raise (transport failure,
    :class:`PortBusyError`, ...). When exhausted the factory keeps
    failing, like a peer that is still down. Records every transport it
    produced.
    """

    def __init__(self, *outcomes: object) -> None:
        self.outcomes: deque[object] = deque(outcomes)
        self.transports: list[FakeTransport] = []
        self.calls = 0

    def __call__(self) -> FakeTransport:
        self.calls += 1
        if self.outcomes:
            outcome = self.outcomes.popleft()
        else:  # exhausted: keep failing like a dead peer
            outcome = ReadTimeout("link factory exhausted")
        if isinstance(outcome, BaseException):
            raise outcome
        transport = FakeTransport(**outcome)  # type: ignore[arg-type]
        self.transports.append(transport)
        return transport

    @property
    def last(self) -> FakeTransport:
        return self.transports[-1]


# -- frame builders ---------------------------------------------------------


def ack_bytes(ref_id: int, ref_seq: int) -> bytes:
    body = codec.ack_encode(codec.AckFields(ref_id=ref_id, ref_seq=ref_seq))
    return codec.frame_encode(int(codec.MsgId.ACK), 0, body)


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


def status_bytes(packet_number: int = 0, mode: int = 0) -> bytes:
    body = codec.status_encode(
        codec.StatusFields(
            mode=mode,
            flags=0,
            cmd_age_ms=0,
            v_cmd=0.0,
            w_cmd=0.0,
            v_meas=0.0,
            w_meas=0.0,
            uptime_ms=1000,
            packet_number=packet_number,
            resync_count=0,
        )
    )
    return codec.frame_encode(int(codec.MsgId.STATUS), 0, body)


def odom_bytes(t_ms: int = 0) -> bytes:
    body = codec.odom_encode(
        codec.OdomFields(
            x=1.0, y=2.0, theta=0.5, v=0.3, w=0.1, enc_l=10, enc_r=11, t_ms=t_ms
        )
    )
    return codec.frame_encode(int(codec.MsgId.ODOM), 0, body)


def encoders_bytes(t_ms: int = 0) -> bytes:
    body = codec.encoders_encode(
        codec.EncodersFields(enc_l=10, enc_r=11, cps_l=12, cps_r=13, t_ms=t_ms)
    )
    return codec.frame_encode(int(codec.MsgId.ENCODERS), 0, body)


def sample_bytes(t_ms: int = 0) -> bytes:
    body = codec.sample_encode(
        codec.SampleFields(
            t_ms=t_ms,
            pwm_l_us=100,
            pwm_r_us=100,
            cps_l=12,
            cps_r=13,
            tgt_cps_l=12,
            tgt_cps_r=13,
        )
    )
    return codec.frame_encode(int(codec.MsgId.SAMPLE), 0, body)


def malformed_telemetry_bytes(msg_id: int) -> bytes:
    """CRC-valid envelope of ``msg_id`` with a body too short to decode.

    4 bytes is below the exact length of every telemetry body (§4), so
    the frame passes framing/CRC but fails its codec decoder — the
    "malformed" case the loss detector must not credit as liveness.
    """
    return codec.frame_encode(msg_id, 0, b"\x00" * 4)


def cfg_snapshot_bytes(value: float, key: int = STATUS_HZ_KEY) -> bytes:
    body = codec.cfg_snapshot_encode(codec.CfgSnapshotFields(key=key, value=value))
    return codec.frame_encode(int(codec.MsgId.CFG_SNAPSHOT), 0, body)


def connect_script(status_hz: float = 5.0) -> list[bytes]:
    """Static wire bytes for one connect (HELLO_ACK, CFG_SNAPSHOT, ACK).

    For pty-backed tests that must preload the MCU side of the handshake
    in one go; the scripted fake answers dynamically instead.
    """
    return [
        hello_ack_bytes(),
        cfg_snapshot_bytes(status_hz),
        ack_bytes(int(codec.MsgId.CFG_GET), 1),
    ]


def sent_msgs(transport: FakeTransport) -> list[tuple[int, int]]:
    """(msg_id, seq) of every frame the bridge wrote to ``transport``."""
    out = []
    for raw in transport.written:
        frame = codec.frame_decode(raw)
        out.append((frame.msg_id, frame.seq))
    return out


def cfg_set_values(transport: FakeTransport, key: int = STATUS_HZ_KEY) -> list[float]:
    """Values of every CFG_SET for ``key`` written to ``transport``."""
    values = []
    for raw in transport.written:
        frame = codec.frame_decode(raw)
        if frame.msg_id == int(codec.MsgId.CFG_SET):
            fields = codec.cfg_set_decode(frame.body)
            if fields.key == key:
                values.append(fields.value)
    return values
