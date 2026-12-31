"""codec.py — GENERATED FILE — DO NOT EDIT.

Generated from protocol/spec.yaml by arlobot_codegen (repo-plan-v0 §4).
Frozen authority: docs/specs/arlobot-protocol-v0.md and
docs/specs/safety-v0.md; spec.yaml is their re-expression.

Host-side frame codec: message ids, enums, §7 config-key table with
safety-v0 §7 ROM bounds, §9 timings, CRC-16 (§1.4), COBS framing (§1.1),
envelope encode/decode (§1.2), and per-message frozen field dataclasses
with body encode/decode on the exact §1 little-endian layout (§4/§5.1/§6).
Pure stdlib; mirrors the C codec in firmware/gen/arlobot_codec.c exactly.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass
from enum import IntEnum, IntFlag

# Frame & envelope constants (protocol §1.1/§1.2).
FRAME_DELIMITER = 0x00
FRAME_MAX_PAYLOAD_BYTES = 160
# Pre-COBS payload = msg_id u8 | seq u8 | body | crc16 u16 (§1.2).
FRAME_MAX_BODY_BYTES = FRAME_MAX_PAYLOAD_BYTES - 4
FRAME_SEQ_WIDTH_BITS = 8

# CRC-16 (CRC-16/CCITT-FALSE, protocol §1.4, pinned by amendment v0.3):
# poly 0x1021 MSB-first, init 0xFFFF, xorout 0x0000.
# Known answer: "123456789" -> 0x29B1
CRC16_INIT = 0xFFFF
CRC16_XOROUT = 0x0000


class MsgId(IntEnum):
    """Message ids — protocol §4 message map."""

    HELLO = 0x01  # H acked
    HELLO_ACK = 0x02  # M not acked
    PING = 0x03  # both not acked — answered by PONG (§4)
    PONG = 0x04  # both not acked — echo of PING t_ms (§4)
    ACK = 0x06  # M not acked
    NACK = 0x07  # M not acked
    RESET = 0x08  # H acked — ACK, then reboot (§4)
    NVM_ERASE = 0x09  # H acked — ACK, erase cal + config blobs, reboot (§4)
    CMD_VEL = 0x10  # H acked — PID mode only; refreshes cmd timeout (§4)
    SET_MODE = 0x11  # H acked
    ESTOP = 0x12  # H acked
    ESTOP_CLEAR = 0x13  # H acked
    ODOM_CLEAR = 0x14  # H acked
    ENC_CLEAR = 0x15  # H acked
    STATUS = 0x20  # M not acked — body per §5.1, total 29 bytes
    ODOM = 0x21  # M not acked
    ENCODERS = 0x22  # M not acked
    SAMPLE = 0x23  # M not acked
    CAL_GET_TABLE = 0x30  # H acked — MCU replies 0x31 (§4)
    CAL_TABLE = 0x31  # M not acked — §6 layout (134-byte body incl. header + CRC)
    CAL_WRITE_TABLE = 0x32  # H acked — §6 layout (same as 0x31, embedded CRC)
    CAL_CLEAR = 0x33  # H acked — identity fallback tables (§4)
    RAW_MOTOR = 0x34  # H not acked — RAW mode only; also feeds the RAW watchdog (§4)
    CFG_GET = 0x40  # H acked
    # M not acked — one frame per key; snapshot ends with a frame with key = 0xFFFF (§4)
    CFG_SNAPSHOT = 0x41
    CFG_SET = 0x42  # H acked — applies live, does not persist (§4)
    CFG_SAVE = 0x43  # H acked
    CFG_LOAD = 0x44  # H acked
    CFG_CLEAR = 0x45  # H acked
    # M not acked — Event-driven + on-query send policy (v0.2): pushed whenever the active or latched mask changes; counters accumulate since boot. Mask codes are the safety-v0.md §5 fault taxonomy.
    FAULT = 0x50
    FAULT_GET = 0x51  # H not acked


class NackCode(IntEnum):
    """NACK error codes — protocol §5.3."""

    UNKNOWN_MSG = 1
    BAD_PAYLOAD = 2
    WRONG_MODE = 3
    ESTOP_ACTIVE = 4
    NOT_CALIBRATED = 5
    NVM_ERROR = 6
    BUSY = 7
    RATE_LIMIT = 8
    VERSION_MISMATCH = 9  # HELLO major mismatch (§2)
    NOT_READY = 10  # pre-HELLO
    # v0.2: latched firmware-health fault (safety-v0.md §5); blocks PID/RAW mode entry (§5.2)
    FW_FAULT = 11


class CapBit(IntFlag):
    """HELLO_ACK caps bit masks — protocol §4."""

    SIM = 0x0001
    CAL_TABLES_PRESENT = 0x0002
    HIGH_RATE_SAMPLE = 0x0004


class StatusFlag(IntFlag):
    """STATUS.flags bit masks — protocol §5.1 (u16)."""

    ESTOP_LATCHED = 0x0001
    CMD_TIMEOUT_ACTIVE = 0x0002
    CAL_VALID = 0x0004
    NVM_ERROR = 0x0008
    MOTOR_RELAY_ON = 0x0010
    PID_ENABLED = 0x0020
    NEW_CMD_PENDING = 0x0040
    SIM_ACTIVE = 0x0080
    RESYNCED = 0x0100
    FW_FAULT = 0x0200  # v0.2, safety-v0.md §5: latched firmware-health fault


class Mode(IntEnum):
    """Mode values — protocol §5.2 (SET_MODE arg, STATUS.mode)."""

    IDLE = 0  # relay off, PWM centered 1500 µs
    PID = 1  # relay on, closed-loop rate tracking; CMD_VEL 2 s timeout → ramp to zero
    # relay on, PID bypassed; two-step arm; 200 ms watchdog → zero motors → IDLE
    RAW = 2


# Config keys — protocol §7 (19 x f32), ROM bounds
# from safety-v0.md §7 (inclusive). Violation action per key below.
CFG_SNAPSHOT_KEY = 0xFFFF
CFG_KEY_COUNT = 19


class ConfigKeyId(IntEnum):
    """§7 config key ids."""

    PID_KP_L = 0x0100  # BAD_PAYLOAD on violation
    PID_KI_L = 0x0101  # BAD_PAYLOAD on violation
    PID_KD_L = 0x0102  # BAD_PAYLOAD on violation
    PID_KP_R = 0x0103  # BAD_PAYLOAD on violation
    PID_KI_R = 0x0104  # BAD_PAYLOAD on violation
    PID_KD_R = 0x0105  # BAD_PAYLOAD on violation
    KIN_WHEEL_RADIUS = 0x0200  # BAD_PAYLOAD on violation
    KIN_TRACK_WIDTH = 0x0201  # BAD_PAYLOAD on violation
    KIN_CPR = 0x0202  # BAD_PAYLOAD on violation
    LIM_V_MAX = 0x0300  # BAD_PAYLOAD on violation
    LIM_W_MAX = 0x0301  # BAD_PAYLOAD on violation
    LIM_ACCEL = 0x0302  # BAD_PAYLOAD on violation
    LIM_ACCEL_W = 0x0303  # BAD_PAYLOAD on violation
    TMO_CMD_S = 0x0400  # BAD_PAYLOAD on violation
    TMO_RAW_WATCHDOG_MS = 0x0401  # BAD_PAYLOAD on violation
    TELEM_STATUS_HZ = 0x0500  # RATE_LIMIT on violation
    TELEM_ODOM_HZ = 0x0501  # RATE_LIMIT on violation
    TELEM_ENC_HZ = 0x0502  # RATE_LIMIT on violation
    TELEM_SAMPLE_HZ = 0x0503  # RATE_LIMIT on violation


@dataclass(frozen=True)
class ConfigKeySpec:
    """One §7 config key with its frozen default and safety-v0 §7 bounds."""

    key: int
    name: str
    default: float
    min_value: float
    max_value: float
    on_violation: str
    meaning: str


# §7 config keys with safety-v0 §7 ROM bounds (inclusive), spec order.
CONFIG_KEYS: tuple[ConfigKeySpec, ...] = (
    ConfigKeySpec(
        key=0x0100,
        name="pid.kp_l",
        default=2.95,
        min_value=0.0,
        max_value=100.0,
        on_violation="BAD_PAYLOAD",
        meaning="left wheel PID Kp",
    ),
    ConfigKeySpec(
        key=0x0101,
        name="pid.ki_l",
        default=2.8,
        min_value=0.0,
        max_value=100.0,
        on_violation="BAD_PAYLOAD",
        meaning="left wheel PID Ki",
    ),
    ConfigKeySpec(
        key=0x0102,
        name="pid.kd_l",
        default=0.525,
        min_value=0.0,
        max_value=100.0,
        on_violation="BAD_PAYLOAD",
        meaning="left wheel PID Kd",
    ),
    ConfigKeySpec(
        key=0x0103,
        name="pid.kp_r",
        default=2.9,
        min_value=0.0,
        max_value=100.0,
        on_violation="BAD_PAYLOAD",
        meaning="right wheel PID Kp",
    ),
    ConfigKeySpec(
        key=0x0104,
        name="pid.ki_r",
        default=2.72,
        min_value=0.0,
        max_value=100.0,
        on_violation="BAD_PAYLOAD",
        meaning="right wheel PID Ki",
    ),
    ConfigKeySpec(
        key=0x0105,
        name="pid.kd_r",
        default=0.53,
        min_value=0.0,
        max_value=100.0,
        on_violation="BAD_PAYLOAD",
        meaning="right wheel PID Kd",
    ),
    ConfigKeySpec(
        key=0x0200,
        name="kin.wheel_radius",
        default=0.0775,
        min_value=0.01,
        max_value=0.5,
        on_violation="BAD_PAYLOAD",
        meaning="m",
    ),
    ConfigKeySpec(
        key=0x0201,
        name="kin.track_width",
        default=0.3968,
        min_value=0.05,
        max_value=2.0,
        on_violation="BAD_PAYLOAD",
        meaning="m",
    ),
    ConfigKeySpec(
        key=0x0202,
        name="kin.cpr",
        default=2000.0,
        min_value=100.0,
        max_value=10000.0,
        on_violation="BAD_PAYLOAD",
        meaning="encoder counts/rev (×4 quadrature)",
    ),
    ConfigKeySpec(
        key=0x0300,
        name="lim.v_max",
        default=1.0,
        min_value=0.0,
        max_value=2.0,
        on_violation="BAD_PAYLOAD",
        meaning="m/s",
    ),
    ConfigKeySpec(
        key=0x0301,
        name="lim.w_max",
        default=3.0,
        min_value=0.0,
        max_value=6.0,
        on_violation="BAD_PAYLOAD",
        meaning="rad/s",
    ),
    ConfigKeySpec(
        key=0x0302,
        name="lim.accel",
        default=1.0,
        min_value=0.05,
        max_value=20.0,
        on_violation="BAD_PAYLOAD",
        meaning="m/s² per-sample accel limit",
    ),
    ConfigKeySpec(
        key=0x0303,
        name="lim.accel_w",
        default=3.0,
        min_value=0.05,
        max_value=40.0,
        on_violation="BAD_PAYLOAD",
        meaning="rad/s² per-sample accel limit",
    ),
    ConfigKeySpec(
        key=0x0400,
        name="tmo.cmd_s",
        default=2.0,
        min_value=0.2,
        max_value=10.0,
        on_violation="BAD_PAYLOAD",
        meaning="PID-mode command timeout, s",
    ),
    ConfigKeySpec(
        key=0x0401,
        name="tmo.raw_watchdog_ms",
        default=200.0,
        min_value=50.0,
        max_value=500.0,
        on_violation="BAD_PAYLOAD",
        meaning="RAW watchdog, ms; ROM bounds [50, 500] per safety-v0 §7 (C5, 2026-12-20)",
    ),
    ConfigKeySpec(
        key=0x0500,
        name="telem.status_hz",
        default=10.0,
        min_value=0.0,
        max_value=50.0,
        on_violation="RATE_LIMIT",
        meaning="0 = off, cap 50; bridge forces ≥ 1 during an active session (B6, §3.2)",
    ),
    ConfigKeySpec(
        key=0x0501,
        name="telem.odom_hz",
        default=50.0,
        min_value=0.0,
        max_value=100.0,
        on_violation="RATE_LIMIT",
        meaning="0 = off, cap 100",
    ),
    ConfigKeySpec(
        key=0x0502,
        name="telem.enc_hz",
        default=0.0,
        min_value=0.0,
        max_value=100.0,
        on_violation="RATE_LIMIT",
        meaning="0 = off, cap 100",
    ),
    ConfigKeySpec(
        key=0x0503,
        name="telem.sample_hz",
        default=0.0,
        min_value=0.0,
        max_value=100.0,
        on_violation="RATE_LIMIT",
        meaning="0 = off, cap 100",
    ),
)

CONFIG_BY_KEY: dict[int, ConfigKeySpec] = {c.key: c for c in CONFIG_KEYS}

# Timing constants — protocol §9 timing summary.
TIMING_ACK_EXPECTED_MS = 100
TIMING_ACK_EXPECTED_SLOW_MS = 500
TIMING_ACK_SLOW_MESSAGES: tuple[str, ...] = ("CFG_SAVE", "CAL_WRITE_TABLE")
TIMING_COMMAND_RETRIES = 3
TIMING_RAW_WATCHDOG_MS = 200
TIMING_PID_CMD_TIMEOUT_S = 2.0
TIMING_DECODER_BYTE_GAP_FLUSH_MS = 50
TIMING_HOST_LINK_LOSS_MS = 500
TIMING_RECONNECT_BACKOFF_S: tuple[float, ...] = (0.5, 1.0, 2.0)
TIMING_RECONNECT_BACKOFF_CAP_S = 5.0
# telemetry_t_ms: u32 ms since boot, wrap-safe delta math


class CodecStatus(IntEnum):
    """Codec status codes: 0 = ok, negative = error (mirrors arlo_status)."""

    OK = 0
    ERR_NULL = -1
    ERR_TOO_LONG = -2
    ERR_NO_SPACE = -3
    ERR_NO_DELIMITER = -4
    ERR_TRUNCATED = -5
    ERR_BAD_COBS = -6
    ERR_BAD_CRC = -7
    ERR_UNKNOWN_MSG = -8


class CodecError(Exception):
    """Frame codec failure carrying a CodecStatus."""

    def __init__(self, status: CodecStatus) -> None:
        super().__init__(status.name)
        self.status = status


# CRC-16/CRC-16/CCITT-FALSE byte table (poly 0x1021, MSB-first).
_CRC16_TABLE: tuple[int, ...] = (
    0x0000,
    0x1021,
    0x2042,
    0x3063,
    0x4084,
    0x50A5,
    0x60C6,
    0x70E7,
    0x8108,
    0x9129,
    0xA14A,
    0xB16B,
    0xC18C,
    0xD1AD,
    0xE1CE,
    0xF1EF,
    0x1231,
    0x0210,
    0x3273,
    0x2252,
    0x52B5,
    0x4294,
    0x72F7,
    0x62D6,
    0x9339,
    0x8318,
    0xB37B,
    0xA35A,
    0xD3BD,
    0xC39C,
    0xF3FF,
    0xE3DE,
    0x2462,
    0x3443,
    0x0420,
    0x1401,
    0x64E6,
    0x74C7,
    0x44A4,
    0x5485,
    0xA56A,
    0xB54B,
    0x8528,
    0x9509,
    0xE5EE,
    0xF5CF,
    0xC5AC,
    0xD58D,
    0x3653,
    0x2672,
    0x1611,
    0x0630,
    0x76D7,
    0x66F6,
    0x5695,
    0x46B4,
    0xB75B,
    0xA77A,
    0x9719,
    0x8738,
    0xF7DF,
    0xE7FE,
    0xD79D,
    0xC7BC,
    0x48C4,
    0x58E5,
    0x6886,
    0x78A7,
    0x0840,
    0x1861,
    0x2802,
    0x3823,
    0xC9CC,
    0xD9ED,
    0xE98E,
    0xF9AF,
    0x8948,
    0x9969,
    0xA90A,
    0xB92B,
    0x5AF5,
    0x4AD4,
    0x7AB7,
    0x6A96,
    0x1A71,
    0x0A50,
    0x3A33,
    0x2A12,
    0xDBFD,
    0xCBDC,
    0xFBBF,
    0xEB9E,
    0x9B79,
    0x8B58,
    0xBB3B,
    0xAB1A,
    0x6CA6,
    0x7C87,
    0x4CE4,
    0x5CC5,
    0x2C22,
    0x3C03,
    0x0C60,
    0x1C41,
    0xEDAE,
    0xFD8F,
    0xCDEC,
    0xDDCD,
    0xAD2A,
    0xBD0B,
    0x8D68,
    0x9D49,
    0x7E97,
    0x6EB6,
    0x5ED5,
    0x4EF4,
    0x3E13,
    0x2E32,
    0x1E51,
    0x0E70,
    0xFF9F,
    0xEFBE,
    0xDFDD,
    0xCFFC,
    0xBF1B,
    0xAF3A,
    0x9F59,
    0x8F78,
    0x9188,
    0x81A9,
    0xB1CA,
    0xA1EB,
    0xD10C,
    0xC12D,
    0xF14E,
    0xE16F,
    0x1080,
    0x00A1,
    0x30C2,
    0x20E3,
    0x5004,
    0x4025,
    0x7046,
    0x6067,
    0x83B9,
    0x9398,
    0xA3FB,
    0xB3DA,
    0xC33D,
    0xD31C,
    0xE37F,
    0xF35E,
    0x02B1,
    0x1290,
    0x22F3,
    0x32D2,
    0x4235,
    0x5214,
    0x6277,
    0x7256,
    0xB5EA,
    0xA5CB,
    0x95A8,
    0x8589,
    0xF56E,
    0xE54F,
    0xD52C,
    0xC50D,
    0x34E2,
    0x24C3,
    0x14A0,
    0x0481,
    0x7466,
    0x6447,
    0x5424,
    0x4405,
    0xA7DB,
    0xB7FA,
    0x8799,
    0x97B8,
    0xE75F,
    0xF77E,
    0xC71D,
    0xD73C,
    0x26D3,
    0x36F2,
    0x0691,
    0x16B0,
    0x6657,
    0x7676,
    0x4615,
    0x5634,
    0xD94C,
    0xC96D,
    0xF90E,
    0xE92F,
    0x99C8,
    0x89E9,
    0xB98A,
    0xA9AB,
    0x5844,
    0x4865,
    0x7806,
    0x6827,
    0x18C0,
    0x08E1,
    0x3882,
    0x28A3,
    0xCB7D,
    0xDB5C,
    0xEB3F,
    0xFB1E,
    0x8BF9,
    0x9BD8,
    0xABBB,
    0xBB9A,
    0x4A75,
    0x5A54,
    0x6A37,
    0x7A16,
    0x0AF1,
    0x1AD0,
    0x2AB3,
    0x3A92,
    0xFD2E,
    0xED0F,
    0xDD6C,
    0xCD4D,
    0xBDAA,
    0xAD8B,
    0x9DE8,
    0x8DC9,
    0x7C26,
    0x6C07,
    0x5C64,
    0x4C45,
    0x3CA2,
    0x2C83,
    0x1CE0,
    0x0CC1,
    0xEF1F,
    0xFF3E,
    0xCF5D,
    0xDF7C,
    0xAF9B,
    0xBFBA,
    0x8FD9,
    0x9FF8,
    0x6E17,
    0x7E36,
    0x4E55,
    0x5E74,
    0x2E93,
    0x3EB2,
    0x0ED1,
    0x1EF0,
)


def crc16_ccitt_false(data: bytes, crc: int = CRC16_INIT) -> int:
    """CRC-16 over data, table-driven, byte-at-a-time (§1.4)."""
    for byte in data:
        idx = ((crc >> 8) ^ byte) & 0xFF
        crc = ((crc << 8) ^ _CRC16_TABLE[idx]) & 0xFFFF
    return crc ^ 0x0000


@dataclass(frozen=True)
class Frame:
    """Decoded envelope: msg_id, seq, and body bytes (§1.2)."""

    msg_id: int
    seq: int
    body: bytes


_KNOWN_MSG_IDS: frozenset[int] = frozenset(int(m) for m in MsgId)


def cobs_encode(data: bytes) -> bytes:
    """COBS-encode data (§1.1); returns the encoded block (no delimiter)."""
    out = bytearray([0x00])
    code_idx = 0
    code = 1
    for byte in data:
        if byte == 0x00:
            out[code_idx] = code
            code = 1
            code_idx = len(out)
            out.append(0x00)
        else:
            out.append(byte)
            code += 1
            if code == 0xFF:
                out[code_idx] = code
                code = 1
                code_idx = len(out)
                out.append(0x00)
    out[code_idx] = code
    return bytes(out)


def cobs_decode(block: bytes) -> bytes:
    """COBS-decode a block (no delimiter); raises CodecError."""
    if not block:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    out = bytearray()
    i = 0
    n = len(block)
    while i < n:
        code = block[i]
        i += 1
        if code == 0x00:
            raise CodecError(CodecStatus.ERR_BAD_COBS)
        for _ in range(1, code):
            if i >= n:
                raise CodecError(CodecStatus.ERR_TRUNCATED)
            out.append(block[i])
            i += 1
        if code != 0xFF and i < n:
            # implicit zero between groups (never after the last)
            out.append(0x00)
    return bytes(out)


def frame_encode(msg_id: int, seq: int, body: bytes = b"") -> bytes:
    """Encode one frame: COBS(msg_id | seq | body | crc16 LE) + 0x00

    delimiter (§1.1/§1.2). Raises CodecError on an over-long body.
    """
    if not 0 <= msg_id <= 0xFF or not 0 <= seq <= 0xFF:
        raise ValueError("msg_id and seq must fit in one byte")
    if len(body) > FRAME_MAX_BODY_BYTES:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    raw = bytearray([msg_id, seq])
    raw.extend(body)
    raw.extend(struct.pack("<H", crc16_ccitt_false(bytes(raw))))
    return cobs_encode(bytes(raw)) + bytes((FRAME_DELIMITER,))


def frame_decode(data: bytes) -> Frame:
    """Decode one delimited frame (data must end with the 0x00 delimiter).

    Checks CRC, rejects unknown msg ids, truncated frames, and payloads
    over the §1 cap; raises CodecError with the same status codes as
    the C codec.
    """
    if not data or data[-1] != FRAME_DELIMITER:
        raise CodecError(CodecStatus.ERR_NO_DELIMITER)
    raw = cobs_decode(data[:-1])
    if len(raw) > FRAME_MAX_PAYLOAD_BYTES:
        raise CodecError(CodecStatus.ERR_NO_SPACE)
    if len(raw) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    crc = crc16_ccitt_false(raw[:-2])
    wire = struct.unpack_from("<H", raw, len(raw) - 2)[0]
    if crc != wire:
        raise CodecError(CodecStatus.ERR_BAD_CRC)
    if raw[0] not in _KNOWN_MSG_IDS:
        raise CodecError(CodecStatus.ERR_UNKNOWN_MSG)
    return Frame(msg_id=raw[0], seq=raw[1], body=bytes(raw[2:-2]))


# Per-message field codecs (§4/§5.1/§6): each message gets a frozen
# dataclass of its fields plus a codec pair over the exact §1
# little-endian body bytes. Decode requires the exact body length:
# a short body raises ERR_TRUNCATED, a long body ERR_TOO_LONG
# (mirrors the C codec).

HELLO_BODY_BYTES = 18


@dataclass(frozen=True)
class HelloFields:
    """Fields of HELLO (§4 message map)."""

    major: int
    minor: int
    host_id: str


_HELLO_BODY = struct.Struct("<BB16s")


def hello_encode(fields: HelloFields) -> bytes:
    """Pack HelloFields into the 18-byte HELLO body (§1 little-endian)."""
    host_id_bytes = fields.host_id.encode("ascii")
    if len(host_id_bytes) != 16:
        raise ValueError("host_id must be exactly 16 ASCII characters")
    return _HELLO_BODY.pack(fields.major, fields.minor, host_id_bytes)


def hello_decode(body: bytes) -> HelloFields:
    """Unpack HELLO body bytes into HelloFields (exact length)."""
    if len(body) < 18:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 18:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _HELLO_BODY.unpack(body)
    return HelloFields(major=v[0], minor=v[1], host_id=v[2].decode("ascii"))


HELLO_ACK_BODY_BYTES = 24


@dataclass(frozen=True)
class HelloAckFields:
    """Fields of HELLO_ACK (§4 message map)."""

    major: int
    minor: int
    fw_maj: int
    fw_min: int
    fw_patch: int
    board_id: int
    caps: int
    max_sample_hz: int
    git_hash: str
    build_date: int


_HELLO_ACK_BODY = struct.Struct("<BBBBBIHB8sI")


def hello_ack_encode(fields: HelloAckFields) -> bytes:
    """Pack HelloAckFields into the 24-byte HELLO_ACK body (§1 little-endian)."""
    git_hash_bytes = fields.git_hash.encode("ascii")
    if len(git_hash_bytes) != 8:
        raise ValueError("git_hash must be exactly 8 ASCII characters")
    return _HELLO_ACK_BODY.pack(
        fields.major,
        fields.minor,
        fields.fw_maj,
        fields.fw_min,
        fields.fw_patch,
        fields.board_id,
        fields.caps,
        fields.max_sample_hz,
        git_hash_bytes,
        fields.build_date,
    )


def hello_ack_decode(body: bytes) -> HelloAckFields:
    """Unpack HELLO_ACK body bytes into HelloAckFields (exact length)."""
    if len(body) < 24:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 24:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _HELLO_ACK_BODY.unpack(body)
    return HelloAckFields(
        major=v[0],
        minor=v[1],
        fw_maj=v[2],
        fw_min=v[3],
        fw_patch=v[4],
        board_id=v[5],
        caps=v[6],
        max_sample_hz=v[7],
        git_hash=v[8].decode("ascii"),
        build_date=v[9],
    )


PING_BODY_BYTES = 4


@dataclass(frozen=True)
class PingFields:
    """Fields of PING (§4 message map)."""

    t_ms: int


_PING_BODY = struct.Struct("<I")


def ping_encode(fields: PingFields) -> bytes:
    """Pack PingFields into the 4-byte PING body (§1 little-endian)."""
    return _PING_BODY.pack(fields.t_ms)


def ping_decode(body: bytes) -> PingFields:
    """Unpack PING body bytes into PingFields (exact length)."""
    if len(body) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 4:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _PING_BODY.unpack(body)
    return PingFields(t_ms=v[0])


PONG_BODY_BYTES = 4


@dataclass(frozen=True)
class PongFields:
    """Fields of PONG (§4 message map)."""

    t_ms: int


_PONG_BODY = struct.Struct("<I")


def pong_encode(fields: PongFields) -> bytes:
    """Pack PongFields into the 4-byte PONG body (§1 little-endian)."""
    return _PONG_BODY.pack(fields.t_ms)


def pong_decode(body: bytes) -> PongFields:
    """Unpack PONG body bytes into PongFields (exact length)."""
    if len(body) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 4:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _PONG_BODY.unpack(body)
    return PongFields(t_ms=v[0])


ACK_BODY_BYTES = 2


@dataclass(frozen=True)
class AckFields:
    """Fields of ACK (§4 message map)."""

    ref_id: int
    ref_seq: int


_ACK_BODY = struct.Struct("<BB")


def ack_encode(fields: AckFields) -> bytes:
    """Pack AckFields into the 2-byte ACK body (§1 little-endian)."""
    return _ACK_BODY.pack(fields.ref_id, fields.ref_seq)


def ack_decode(body: bytes) -> AckFields:
    """Unpack ACK body bytes into AckFields (exact length)."""
    if len(body) < 2:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 2:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _ACK_BODY.unpack(body)
    return AckFields(ref_id=v[0], ref_seq=v[1])


NACK_BODY_BYTES = 3


@dataclass(frozen=True)
class NackFields:
    """Fields of NACK (§4 message map)."""

    ref_id: int
    ref_seq: int
    err_code: int


_NACK_BODY = struct.Struct("<BBB")


def nack_encode(fields: NackFields) -> bytes:
    """Pack NackFields into the 3-byte NACK body (§1 little-endian)."""
    return _NACK_BODY.pack(fields.ref_id, fields.ref_seq, fields.err_code)


def nack_decode(body: bytes) -> NackFields:
    """Unpack NACK body bytes into NackFields (exact length)."""
    if len(body) < 3:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 3:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _NACK_BODY.unpack(body)
    return NackFields(ref_id=v[0], ref_seq=v[1], err_code=v[2])


RESET_BODY_BYTES = 4
RESET_MAGIC = 0xDEADBEEF


@dataclass(frozen=True)
class ResetFields:
    """Fields of RESET (§4 message map)."""

    magic: int


_RESET_BODY = struct.Struct("<I")


def reset_encode(fields: ResetFields) -> bytes:
    """Pack ResetFields into the 4-byte RESET body (§1 little-endian)."""
    return _RESET_BODY.pack(fields.magic)


def reset_decode(body: bytes) -> ResetFields:
    """Unpack RESET body bytes into ResetFields (exact length)."""
    if len(body) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 4:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _RESET_BODY.unpack(body)
    return ResetFields(magic=v[0])


NVM_ERASE_BODY_BYTES = 4
NVM_ERASE_MAGIC = 0xC0FFEE00


@dataclass(frozen=True)
class NvmEraseFields:
    """Fields of NVM_ERASE (§4 message map)."""

    magic: int


_NVM_ERASE_BODY = struct.Struct("<I")


def nvm_erase_encode(fields: NvmEraseFields) -> bytes:
    """Pack NvmEraseFields into the 4-byte NVM_ERASE body (§1 little-endian)."""
    return _NVM_ERASE_BODY.pack(fields.magic)


def nvm_erase_decode(body: bytes) -> NvmEraseFields:
    """Unpack NVM_ERASE body bytes into NvmEraseFields (exact length)."""
    if len(body) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 4:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _NVM_ERASE_BODY.unpack(body)
    return NvmEraseFields(magic=v[0])


CMD_VEL_BODY_BYTES = 8


@dataclass(frozen=True)
class CmdVelFields:
    """Fields of CMD_VEL (§4 message map)."""

    v_m_s: float
    w_rad_s: float


_CMD_VEL_BODY = struct.Struct("<ff")


def cmd_vel_encode(fields: CmdVelFields) -> bytes:
    """Pack CmdVelFields into the 8-byte CMD_VEL body (§1 little-endian)."""
    return _CMD_VEL_BODY.pack(fields.v_m_s, fields.w_rad_s)


def cmd_vel_decode(body: bytes) -> CmdVelFields:
    """Unpack CMD_VEL body bytes into CmdVelFields (exact length)."""
    if len(body) < 8:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 8:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _CMD_VEL_BODY.unpack(body)
    return CmdVelFields(v_m_s=v[0], w_rad_s=v[1])


SET_MODE_BODY_BYTES = 1


@dataclass(frozen=True)
class SetModeFields:
    """Fields of SET_MODE (§4 message map)."""

    mode: int


_SET_MODE_BODY = struct.Struct("<B")


def set_mode_encode(fields: SetModeFields) -> bytes:
    """Pack SetModeFields into the 1-byte SET_MODE body (§1 little-endian)."""
    return _SET_MODE_BODY.pack(fields.mode)


def set_mode_decode(body: bytes) -> SetModeFields:
    """Unpack SET_MODE body bytes into SetModeFields (exact length)."""
    if len(body) < 1:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 1:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _SET_MODE_BODY.unpack(body)
    return SetModeFields(mode=v[0])


ESTOP_BODY_BYTES = 0


@dataclass(frozen=True)
class EstopFields:
    """Fields of ESTOP (§4 message map)."""


def estop_encode(fields: EstopFields) -> bytes:
    """Pack EstopFields into the 0-byte ESTOP body (§1 little-endian)."""
    return b""


def estop_decode(body: bytes) -> EstopFields:
    """Unpack ESTOP body bytes into EstopFields (exact length)."""
    if len(body) > 0:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    return EstopFields()


ESTOP_CLEAR_BODY_BYTES = 4
ESTOP_CLEAR_MAGIC = 0x53544F50


@dataclass(frozen=True)
class EstopClearFields:
    """Fields of ESTOP_CLEAR (§4 message map)."""

    magic: int


_ESTOP_CLEAR_BODY = struct.Struct("<I")


def estop_clear_encode(fields: EstopClearFields) -> bytes:
    """Pack EstopClearFields into the 4-byte ESTOP_CLEAR body (§1 little-endian)."""
    return _ESTOP_CLEAR_BODY.pack(fields.magic)


def estop_clear_decode(body: bytes) -> EstopClearFields:
    """Unpack ESTOP_CLEAR body bytes into EstopClearFields (exact length)."""
    if len(body) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 4:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _ESTOP_CLEAR_BODY.unpack(body)
    return EstopClearFields(magic=v[0])


ODOM_CLEAR_BODY_BYTES = 0


@dataclass(frozen=True)
class OdomClearFields:
    """Fields of ODOM_CLEAR (§4 message map)."""


def odom_clear_encode(fields: OdomClearFields) -> bytes:
    """Pack OdomClearFields into the 0-byte ODOM_CLEAR body (§1 little-endian)."""
    return b""


def odom_clear_decode(body: bytes) -> OdomClearFields:
    """Unpack ODOM_CLEAR body bytes into OdomClearFields (exact length)."""
    if len(body) > 0:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    return OdomClearFields()


ENC_CLEAR_BODY_BYTES = 0


@dataclass(frozen=True)
class EncClearFields:
    """Fields of ENC_CLEAR (§4 message map)."""


def enc_clear_encode(fields: EncClearFields) -> bytes:
    """Pack EncClearFields into the 0-byte ENC_CLEAR body (§1 little-endian)."""
    return b""


def enc_clear_decode(body: bytes) -> EncClearFields:
    """Unpack ENC_CLEAR body bytes into EncClearFields (exact length)."""
    if len(body) > 0:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    return EncClearFields()


STATUS_BODY_BYTES = 29


@dataclass(frozen=True)
class StatusFields:
    """Fields of STATUS (§4 message map)."""

    mode: int
    flags: int
    cmd_age_ms: int
    v_cmd: float
    w_cmd: float
    v_meas: float
    w_meas: float
    uptime_ms: int
    packet_number: int
    resync_count: int


_STATUS_BODY = struct.Struct("<BHHffffIHH")


def status_encode(fields: StatusFields) -> bytes:
    """Pack StatusFields into the 29-byte STATUS body (§1 little-endian)."""
    return _STATUS_BODY.pack(
        fields.mode,
        fields.flags,
        fields.cmd_age_ms,
        fields.v_cmd,
        fields.w_cmd,
        fields.v_meas,
        fields.w_meas,
        fields.uptime_ms,
        fields.packet_number,
        fields.resync_count,
    )


def status_decode(body: bytes) -> StatusFields:
    """Unpack STATUS body bytes into StatusFields (exact length)."""
    if len(body) < 29:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 29:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _STATUS_BODY.unpack(body)
    return StatusFields(
        mode=v[0],
        flags=v[1],
        cmd_age_ms=v[2],
        v_cmd=v[3],
        w_cmd=v[4],
        v_meas=v[5],
        w_meas=v[6],
        uptime_ms=v[7],
        packet_number=v[8],
        resync_count=v[9],
    )


ODOM_BODY_BYTES = 32


@dataclass(frozen=True)
class OdomFields:
    """Fields of ODOM (§4 message map)."""

    x: float
    y: float
    theta: float
    v: float
    w: float
    enc_l: int
    enc_r: int
    t_ms: int


_ODOM_BODY = struct.Struct("<fffffiiI")


def odom_encode(fields: OdomFields) -> bytes:
    """Pack OdomFields into the 32-byte ODOM body (§1 little-endian)."""
    return _ODOM_BODY.pack(
        fields.x,
        fields.y,
        fields.theta,
        fields.v,
        fields.w,
        fields.enc_l,
        fields.enc_r,
        fields.t_ms,
    )


def odom_decode(body: bytes) -> OdomFields:
    """Unpack ODOM body bytes into OdomFields (exact length)."""
    if len(body) < 32:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 32:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _ODOM_BODY.unpack(body)
    return OdomFields(
        x=v[0],
        y=v[1],
        theta=v[2],
        v=v[3],
        w=v[4],
        enc_l=v[5],
        enc_r=v[6],
        t_ms=v[7],
    )


ENCODERS_BODY_BYTES = 20


@dataclass(frozen=True)
class EncodersFields:
    """Fields of ENCODERS (§4 message map)."""

    enc_l: int
    enc_r: int
    cps_l: int
    cps_r: int
    t_ms: int


_ENCODERS_BODY = struct.Struct("<iiiiI")


def encoders_encode(fields: EncodersFields) -> bytes:
    """Pack EncodersFields into the 20-byte ENCODERS body (§1 little-endian)."""
    return _ENCODERS_BODY.pack(
        fields.enc_l,
        fields.enc_r,
        fields.cps_l,
        fields.cps_r,
        fields.t_ms,
    )


def encoders_decode(body: bytes) -> EncodersFields:
    """Unpack ENCODERS body bytes into EncodersFields (exact length)."""
    if len(body) < 20:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 20:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _ENCODERS_BODY.unpack(body)
    return EncodersFields(enc_l=v[0], enc_r=v[1], cps_l=v[2], cps_r=v[3], t_ms=v[4])


SAMPLE_BODY_BYTES = 16


@dataclass(frozen=True)
class SampleFields:
    """Fields of SAMPLE (§4 message map)."""

    t_ms: int
    pwm_l_us: int
    pwm_r_us: int
    cps_l: int
    cps_r: int
    tgt_cps_l: int
    tgt_cps_r: int


_SAMPLE_BODY = struct.Struct("<Ihhhhhh")


def sample_encode(fields: SampleFields) -> bytes:
    """Pack SampleFields into the 16-byte SAMPLE body (§1 little-endian)."""
    return _SAMPLE_BODY.pack(
        fields.t_ms,
        fields.pwm_l_us,
        fields.pwm_r_us,
        fields.cps_l,
        fields.cps_r,
        fields.tgt_cps_l,
        fields.tgt_cps_r,
    )


def sample_decode(body: bytes) -> SampleFields:
    """Unpack SAMPLE body bytes into SampleFields (exact length)."""
    if len(body) < 16:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 16:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _SAMPLE_BODY.unpack(body)
    return SampleFields(
        t_ms=v[0],
        pwm_l_us=v[1],
        pwm_r_us=v[2],
        cps_l=v[3],
        cps_r=v[4],
        tgt_cps_l=v[5],
        tgt_cps_r=v[6],
    )


CAL_GET_TABLE_BODY_BYTES = 0


@dataclass(frozen=True)
class CalGetTableFields:
    """Fields of CAL_GET_TABLE (§4 message map)."""


def cal_get_table_encode(fields: CalGetTableFields) -> bytes:
    """Pack CalGetTableFields into the 0-byte CAL_GET_TABLE body (§1 little-endian)."""
    return b""


def cal_get_table_decode(body: bytes) -> CalGetTableFields:
    """Unpack CAL_GET_TABLE body bytes into CalGetTableFields (exact length)."""
    if len(body) > 0:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    return CalGetTableFields()


CAL_TABLE_BODY_BYTES = 134


@dataclass(frozen=True)
class CalTableFields:
    """Fields of CAL_TABLE (§4 message map)."""

    n_left: int
    n_right: int
    reserved: tuple[int, ...]
    pwm_l_us: tuple[int, ...]
    cps_l: tuple[int, ...]
    pwm_r_us: tuple[int, ...]
    cps_r: tuple[int, ...]
    table_crc: int


_CAL_TABLE_BODY = struct.Struct("<BB2B16h16h16h16hH")


def cal_table_encode(fields: CalTableFields) -> bytes:
    """Pack CalTableFields into the 134-byte CAL_TABLE body (§1 little-endian)."""
    return _CAL_TABLE_BODY.pack(
        fields.n_left,
        fields.n_right,
        *fields.reserved,
        *fields.pwm_l_us,
        *fields.cps_l,
        *fields.pwm_r_us,
        *fields.cps_r,
        fields.table_crc,
    )


def cal_table_decode(body: bytes) -> CalTableFields:
    """Unpack CAL_TABLE body bytes into CalTableFields (exact length)."""
    if len(body) < 134:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 134:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _CAL_TABLE_BODY.unpack(body)
    return CalTableFields(
        n_left=v[0],
        n_right=v[1],
        reserved=tuple(v[2:4]),
        pwm_l_us=tuple(v[4:20]),
        cps_l=tuple(v[20:36]),
        pwm_r_us=tuple(v[36:52]),
        cps_r=tuple(v[52:68]),
        table_crc=v[68],
    )


CAL_WRITE_TABLE_BODY_BYTES = 134


@dataclass(frozen=True)
class CalWriteTableFields:
    """Fields of CAL_WRITE_TABLE (§4 message map)."""

    n_left: int
    n_right: int
    reserved: tuple[int, ...]
    pwm_l_us: tuple[int, ...]
    cps_l: tuple[int, ...]
    pwm_r_us: tuple[int, ...]
    cps_r: tuple[int, ...]
    table_crc: int


_CAL_WRITE_TABLE_BODY = struct.Struct("<BB2B16h16h16h16hH")


def cal_write_table_encode(fields: CalWriteTableFields) -> bytes:
    """Pack CalWriteTableFields into the 134-byte CAL_WRITE_TABLE body (§1 little-endian)."""
    return _CAL_WRITE_TABLE_BODY.pack(
        fields.n_left,
        fields.n_right,
        *fields.reserved,
        *fields.pwm_l_us,
        *fields.cps_l,
        *fields.pwm_r_us,
        *fields.cps_r,
        fields.table_crc,
    )


def cal_write_table_decode(body: bytes) -> CalWriteTableFields:
    """Unpack CAL_WRITE_TABLE body bytes into CalWriteTableFields (exact length)."""
    if len(body) < 134:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 134:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _CAL_WRITE_TABLE_BODY.unpack(body)
    return CalWriteTableFields(
        n_left=v[0],
        n_right=v[1],
        reserved=tuple(v[2:4]),
        pwm_l_us=tuple(v[4:20]),
        cps_l=tuple(v[20:36]),
        pwm_r_us=tuple(v[36:52]),
        cps_r=tuple(v[52:68]),
        table_crc=v[68],
    )


CAL_CLEAR_BODY_BYTES = 4
CAL_CLEAR_MAGIC = 0x43414C30


@dataclass(frozen=True)
class CalClearFields:
    """Fields of CAL_CLEAR (§4 message map)."""

    magic: int


_CAL_CLEAR_BODY = struct.Struct("<I")


def cal_clear_encode(fields: CalClearFields) -> bytes:
    """Pack CalClearFields into the 4-byte CAL_CLEAR body (§1 little-endian)."""
    return _CAL_CLEAR_BODY.pack(fields.magic)


def cal_clear_decode(body: bytes) -> CalClearFields:
    """Unpack CAL_CLEAR body bytes into CalClearFields (exact length)."""
    if len(body) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 4:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _CAL_CLEAR_BODY.unpack(body)
    return CalClearFields(magic=v[0])


RAW_MOTOR_BODY_BYTES = 4


@dataclass(frozen=True)
class RawMotorFields:
    """Fields of RAW_MOTOR (§4 message map)."""

    pwm_l_us: int
    pwm_r_us: int


_RAW_MOTOR_BODY = struct.Struct("<hh")


def raw_motor_encode(fields: RawMotorFields) -> bytes:
    """Pack RawMotorFields into the 4-byte RAW_MOTOR body (§1 little-endian)."""
    return _RAW_MOTOR_BODY.pack(fields.pwm_l_us, fields.pwm_r_us)


def raw_motor_decode(body: bytes) -> RawMotorFields:
    """Unpack RAW_MOTOR body bytes into RawMotorFields (exact length)."""
    if len(body) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 4:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _RAW_MOTOR_BODY.unpack(body)
    return RawMotorFields(pwm_l_us=v[0], pwm_r_us=v[1])


CFG_GET_BODY_BYTES = 2


@dataclass(frozen=True)
class CfgGetFields:
    """Fields of CFG_GET (§4 message map)."""

    key: int


_CFG_GET_BODY = struct.Struct("<H")


def cfg_get_encode(fields: CfgGetFields) -> bytes:
    """Pack CfgGetFields into the 2-byte CFG_GET body (§1 little-endian)."""
    return _CFG_GET_BODY.pack(fields.key)


def cfg_get_decode(body: bytes) -> CfgGetFields:
    """Unpack CFG_GET body bytes into CfgGetFields (exact length)."""
    if len(body) < 2:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 2:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _CFG_GET_BODY.unpack(body)
    return CfgGetFields(key=v[0])


CFG_SNAPSHOT_BODY_BYTES = 6


@dataclass(frozen=True)
class CfgSnapshotFields:
    """Fields of CFG_SNAPSHOT (§4 message map)."""

    key: int
    value: float


_CFG_SNAPSHOT_BODY = struct.Struct("<Hf")


def cfg_snapshot_encode(fields: CfgSnapshotFields) -> bytes:
    """Pack CfgSnapshotFields into the 6-byte CFG_SNAPSHOT body (§1 little-endian)."""
    return _CFG_SNAPSHOT_BODY.pack(fields.key, fields.value)


def cfg_snapshot_decode(body: bytes) -> CfgSnapshotFields:
    """Unpack CFG_SNAPSHOT body bytes into CfgSnapshotFields (exact length)."""
    if len(body) < 6:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 6:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _CFG_SNAPSHOT_BODY.unpack(body)
    return CfgSnapshotFields(key=v[0], value=v[1])


CFG_SET_BODY_BYTES = 6


@dataclass(frozen=True)
class CfgSetFields:
    """Fields of CFG_SET (§4 message map)."""

    key: int
    value: float


_CFG_SET_BODY = struct.Struct("<Hf")


def cfg_set_encode(fields: CfgSetFields) -> bytes:
    """Pack CfgSetFields into the 6-byte CFG_SET body (§1 little-endian)."""
    return _CFG_SET_BODY.pack(fields.key, fields.value)


def cfg_set_decode(body: bytes) -> CfgSetFields:
    """Unpack CFG_SET body bytes into CfgSetFields (exact length)."""
    if len(body) < 6:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 6:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _CFG_SET_BODY.unpack(body)
    return CfgSetFields(key=v[0], value=v[1])


CFG_SAVE_BODY_BYTES = 4
CFG_SAVE_MAGIC = 0x43464753


@dataclass(frozen=True)
class CfgSaveFields:
    """Fields of CFG_SAVE (§4 message map)."""

    magic: int


_CFG_SAVE_BODY = struct.Struct("<I")


def cfg_save_encode(fields: CfgSaveFields) -> bytes:
    """Pack CfgSaveFields into the 4-byte CFG_SAVE body (§1 little-endian)."""
    return _CFG_SAVE_BODY.pack(fields.magic)


def cfg_save_decode(body: bytes) -> CfgSaveFields:
    """Unpack CFG_SAVE body bytes into CfgSaveFields (exact length)."""
    if len(body) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 4:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _CFG_SAVE_BODY.unpack(body)
    return CfgSaveFields(magic=v[0])


CFG_LOAD_BODY_BYTES = 4
CFG_LOAD_MAGIC = 0x4346474C


@dataclass(frozen=True)
class CfgLoadFields:
    """Fields of CFG_LOAD (§4 message map)."""

    magic: int


_CFG_LOAD_BODY = struct.Struct("<I")


def cfg_load_encode(fields: CfgLoadFields) -> bytes:
    """Pack CfgLoadFields into the 4-byte CFG_LOAD body (§1 little-endian)."""
    return _CFG_LOAD_BODY.pack(fields.magic)


def cfg_load_decode(body: bytes) -> CfgLoadFields:
    """Unpack CFG_LOAD body bytes into CfgLoadFields (exact length)."""
    if len(body) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 4:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _CFG_LOAD_BODY.unpack(body)
    return CfgLoadFields(magic=v[0])


CFG_CLEAR_BODY_BYTES = 4
CFG_CLEAR_MAGIC = 0x43464743


@dataclass(frozen=True)
class CfgClearFields:
    """Fields of CFG_CLEAR (§4 message map)."""

    magic: int


_CFG_CLEAR_BODY = struct.Struct("<I")


def cfg_clear_encode(fields: CfgClearFields) -> bytes:
    """Pack CfgClearFields into the 4-byte CFG_CLEAR body (§1 little-endian)."""
    return _CFG_CLEAR_BODY.pack(fields.magic)


def cfg_clear_decode(body: bytes) -> CfgClearFields:
    """Unpack CFG_CLEAR body bytes into CfgClearFields (exact length)."""
    if len(body) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 4:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _CFG_CLEAR_BODY.unpack(body)
    return CfgClearFields(magic=v[0])


FAULT_BODY_BYTES = 16


@dataclass(frozen=True)
class FaultFields:
    """Fields of FAULT (§4 message map)."""

    active_mask: int
    latched_mask: int
    event_count: int
    near_miss_count: int
    enc_spike_count: int
    cmd_reject_count: int
    t_ms: int


_FAULT_BODY = struct.Struct("<HHHHHHI")


def fault_encode(fields: FaultFields) -> bytes:
    """Pack FaultFields into the 16-byte FAULT body (§1 little-endian)."""
    return _FAULT_BODY.pack(
        fields.active_mask,
        fields.latched_mask,
        fields.event_count,
        fields.near_miss_count,
        fields.enc_spike_count,
        fields.cmd_reject_count,
        fields.t_ms,
    )


def fault_decode(body: bytes) -> FaultFields:
    """Unpack FAULT body bytes into FaultFields (exact length)."""
    if len(body) < 16:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    if len(body) > 16:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    v = _FAULT_BODY.unpack(body)
    return FaultFields(
        active_mask=v[0],
        latched_mask=v[1],
        event_count=v[2],
        near_miss_count=v[3],
        enc_spike_count=v[4],
        cmd_reject_count=v[5],
        t_ms=v[6],
    )


FAULT_GET_BODY_BYTES = 0


@dataclass(frozen=True)
class FaultGetFields:
    """Fields of FAULT_GET (§4 message map)."""


def fault_get_encode(fields: FaultGetFields) -> bytes:
    """Pack FaultGetFields into the 0-byte FAULT_GET body (§1 little-endian)."""
    return b""


def fault_get_decode(body: bytes) -> FaultGetFields:
    """Unpack FAULT_GET body bytes into FaultGetFields (exact length)."""
    if len(body) > 0:
        raise CodecError(CodecStatus.ERR_TOO_LONG)
    return FaultGetFields()
