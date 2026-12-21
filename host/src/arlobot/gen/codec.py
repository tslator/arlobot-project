"""codec.py — GENERATED FILE — DO NOT EDIT.

Generated from protocol/spec.yaml by arlobot_codegen (repo-plan-v0 §4).
Frozen authority: docs/specs/arlobot-protocol-v0.md and
docs/specs/safety-v0.md; spec.yaml is their re-expression.

Host-side frame codec: message ids, enums, §7 config-key table with
safety-v0 §7 ROM bounds, §9 timings, CRC-16 (§1.4), COBS framing (§1.1),
and envelope encode/decode (§1.2). Pure stdlib; mirrors the C codec in
firmware/gen/arlobot_codec.c exactly.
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
    PING = 0x03  # both acked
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

    Checks CRC, rejects unknown msg ids and truncated frames; raises
    CodecError with the same status codes as the C codec.
    """
    if not data or data[-1] != FRAME_DELIMITER:
        raise CodecError(CodecStatus.ERR_NO_DELIMITER)
    raw = cobs_decode(data[:-1])
    if len(raw) < 4:
        raise CodecError(CodecStatus.ERR_TRUNCATED)
    crc = crc16_ccitt_false(raw[:-2])
    wire = struct.unpack_from("<H", raw, len(raw) - 2)[0]
    if crc != wire:
        raise CodecError(CodecStatus.ERR_BAD_CRC)
    if raw[0] not in _KNOWN_MSG_IDS:
        raise CodecError(CodecStatus.ERR_UNKNOWN_MSG)
    return Frame(msg_id=raw[0], seq=raw[1], body=bytes(raw[2:-2]))
