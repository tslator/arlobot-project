"""render_vectors.py — emit protocol/vectors/*.json golden vectors from the spec.

Golden conformance vectors per repo-plan-v0 §2: one JSON file per message
(filename derived from the spec message name), plus envelope_edge.json
(seq wrap and CRC-placement pairs), negatives.json (P3b: bad CRC, truncated
frame, unknown message id, oversized payload — each case carries the
expected codec rejection and the protocol NACK code sourced from the spec's
nack_error_code enum) and index.json (manifest). Each golden case carries
{message, seq, fields, hex_payload (pre-COBS, incl. crc16), hex_wire
(COBS+delimiter)}; seq is a dedicated key so replays reproduce the exact
envelope (§1.2).

Coverage: every message id in the spec has >= 1 golden vector (enforced at
render time). Field values are non-trivial and hit the boundaries the frozen
docs define (u8/u16/u32/i16/i32 extremes, §6 PWM layout bounds [1000, 2000],
§7 ROM caps for CMD_VEL, 16-entry cal arrays, snapshot key 0xFFFF).

CRC-16 (§1.4) and COBS (§1.1) semantics are re-implemented here identically
to the generated codecs (render_codec_py.py / render_codec_c.py) and are
cross-checked against host/src/arlobot/gen/codec.py.

Determinism: spec-file order, explicit case tables, no timestamps.
Dependencies: stdlib + PyYAML only (repo-plan-v0 D3).
"""

from __future__ import annotations

import json
import struct
from typing import Any

from .spec import Field, Message, Spec

# Envelope fixed overhead: msg_id u8 + seq u8 + crc16 u16 (§1.2 layout).
ENVELOPE_OVERHEAD = 4

# struct format per scalar field type (§1 little-endian, IEEE-754 float32).
_STRUCT_FMT = {
    "u8": "<B",
    "u16": "<H",
    "u32": "<I",
    "i16": "<h",
    "i32": "<i",
    "f32": "<f",
}

# §6: table_crc covers the four 16-entry calibration point arrays.
CAL_TABLE_NAMES = ("CAL_TABLE", "CAL_WRITE_TABLE")
TABLE_CRC_ARRAYS = ("pwm_l_us", "cps_l", "pwm_r_us", "cps_r")

# §6 calibration point arrays (16 entries each; PWM layout bounds [1000, 2000]
# us, cps within [0, 8000]). Monotonic ramps, distinct left/right values.
CAL_PWM_L = [
    1000,
    1066,
    1133,
    1200,
    1266,
    1333,
    1400,
    1466,
    1533,
    1600,
    1666,
    1733,
    1800,
    1866,
    1933,
    2000,
]
CAL_CPS_L = [
    0,
    500,
    1000,
    1500,
    2000,
    2500,
    3000,
    3500,
    4000,
    4500,
    5000,
    5500,
    6000,
    6500,
    7000,
    7500,
]
CAL_PWM_R = [
    1000,
    1070,
    1140,
    1210,
    1280,
    1350,
    1420,
    1490,
    1560,
    1630,
    1700,
    1770,
    1840,
    1910,
    1980,
    2000,
]
CAL_CPS_R = [
    0,
    480,
    960,
    1440,
    1920,
    2400,
    2880,
    3360,
    3840,
    4320,
    4800,
    5280,
    5760,
    6240,
    6720,
    7200,
]
CAL_ZERO = [0] * 16


def _crc_params(spec: Spec) -> tuple[int, int, int]:
    """(poly, init, xorout) from the pinned §1.4 crc16 section."""
    crc = spec.crc16
    if bool(crc["refin"]) or bool(crc["refout"]):
        raise ValueError("render_vectors: reflected CRC-16 is not supported")
    if int(crc["width"]) != 16:
        raise ValueError("render_vectors: only width-16 CRC-16 is supported")
    return int(crc["poly"]), int(crc["init"]), int(crc["xorout"])


def crc16_ccitt_false(data: bytes, poly: int, init: int, xorout: int) -> int:
    """CRC-16 (§1.4), bitwise MSB-first — identical semantics to the codecs."""
    crc = init
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ poly) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc ^ xorout


def cobs_encode(data: bytes, delimiter: int) -> bytes:
    """COBS-encode data (§1.1) and append the frame delimiter."""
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
    out.append(delimiter)
    return bytes(out)


def _f32_exact(value: float) -> float:
    """Round a value to its exact IEEE-754 float32 image (JSON round-trips)."""
    return struct.unpack("<f", struct.pack("<f", float(value)))[0]


def _encode_field(field: Field, value: Any) -> bytes:
    """Encode one field value to body bytes (§1 byte order, §5.1/§6 layout)."""
    if field.type == "char":
        if not isinstance(value, str):
            raise ValueError(f"{field.name}: char field needs a string")
        data = value.encode("ascii")
        if field.array is not None and len(data) != field.array:
            raise ValueError(
                f"{field.name}: string must be exactly {field.array} bytes"
            )
        return data
    fmt = _STRUCT_FMT[field.type]
    if field.array is not None:
        if not isinstance(value, list) or len(value) != field.array:
            raise ValueError(f"{field.name}: need a list of {field.array} values")
        return b"".join(struct.pack(fmt, v) for v in value)
    if isinstance(value, float) and field.type != "f32":
        raise ValueError(f"{field.name}: float value for non-f32 field")
    return struct.pack(fmt, value)


def encode_body(msg: Message, fields: dict[str, Any]) -> bytes:
    """Encode a field dict to body bytes in spec field order (§5.1/§6).

    Public helper: the P3b corpus self-check replays golden vectors through
    the generated Python codec and needs the same body encoding the golden
    emitter uses.
    """
    return b"".join(_encode_field(f, fields[f.name]) for f in msg.fields)


def decode_body(msg: Message, body: bytes) -> dict[str, Any]:
    """Decode body bytes into a field dict (inverse of encode_body).

    Public helper for the P3b corpus self-check: decode(hex_wire).body ->
    fields must equal the golden fields.
    """
    out: dict[str, Any] = {}
    offset = 0
    for f in msg.fields:
        fmt = _STRUCT_FMT[f.type] if f.type != "char" else None
        size = 1 if f.type == "char" else struct.calcsize(fmt)
        count = f.array if f.array is not None else 1
        if f.type == "char":
            out[f.name] = body[offset : offset + size * count].decode("ascii")
        elif f.array is None:
            out[f.name] = struct.unpack_from(fmt, body, offset)[0]
        else:
            out[f.name] = [
                struct.unpack_from(fmt, body, offset + i * size)[0]
                for i in range(count)
            ]
        offset += size * count
    if offset != len(body):
        raise ValueError(f"{msg.name}: body is {len(body)} B, fields need {offset} B")
    return out


# Golden case table: message name -> cases, each {"seq", "fields", "note"?}.
# Fields with a pinned spec value (RESET/NVM_ERASE/… magics) may be omitted
# here and are filled from the spec. Values are chosen non-trivial and hit the
# boundaries the frozen docs define; see notes per case.
CASES: dict[str, list[dict[str, Any]]] = {
    "HELLO": [
        {"seq": 1, "fields": {"major": 1, "minor": 0, "host_id": "arlobot-host-A01"}},
        {
            "seq": 2,
            "fields": {"major": 0, "minor": 9, "host_id": "0123456789abcdef"},
            "note": "zero major + u8-max minor probe (pre-HELLO path, §2)",
        },
    ],
    "HELLO_ACK": [
        {
            "seq": 0,
            "fields": {
                "major": 1,
                "minor": 0,
                "fw_maj": 0,
                "fw_min": 3,
                "fw_patch": 7,
                "board_id": 0xAABBCCDD,
                "caps": 0x0007,
                "max_sample_hz": 100,
                "git_hash": "deadbeef",
                "build_date": 20261221,
            },
            "note": "all three caps bits set (§4)",
        }
    ],
    "PING": [
        {"seq": 3, "fields": {"t_ms": 123456789}},
        {"seq": 4, "fields": {"t_ms": 0}, "note": "t_ms boundary 0"},
    ],
    "PONG": [
        {
            "seq": 0,
            "fields": {"t_ms": 123456789},
            "note": "echo of PING t_ms (§4)",
        }
    ],
    "ACK": [
        {"seq": 0, "fields": {"ref_id": 0x10, "ref_seq": 42}},
    ],
    "NACK": [
        {
            "seq": 0,
            "fields": {"ref_id": 0x11, "ref_seq": 200, "err_code": 3},
            "note": "err_code 3 = WRONG_MODE (§5.3)",
        }
    ],
    "RESET": [{"seq": 5, "fields": {}}],
    "NVM_ERASE": [{"seq": 6, "fields": {}}],
    "CMD_VEL": [
        {"seq": 7, "fields": {"v_m_s": 0.5, "w_rad_s": -0.25}},
        {
            "seq": 8,
            "fields": {"v_m_s": 2.0, "w_rad_s": 6.0},
            "note": "safety-v0 §7 ROM caps: lim.v_max 2.0, lim.w_max 6.0",
        },
    ],
    "SET_MODE": [
        {"seq": 9, "fields": {"mode": 1}, "note": "PID (§5.2)"},
        {"seq": 10, "fields": {"mode": 2}, "note": "RAW (§5.2)"},
    ],
    "ESTOP": [{"seq": 11, "fields": {}}],
    "ESTOP_CLEAR": [{"seq": 12, "fields": {}}],
    "ODOM_CLEAR": [{"seq": 13, "fields": {}}],
    "ENC_CLEAR": [{"seq": 14, "fields": {}}],
    "STATUS": [
        {
            "seq": 0,
            "fields": {
                "mode": 1,
                "flags": 0x0024,
                "cmd_age_ms": 1000,
                "v_cmd": 0.5,
                "w_cmd": -0.25,
                "v_meas": 0.4375,
                "w_meas": -0.125,
                "uptime_ms": 3600000,
                "packet_number": 65535,
                "resync_count": 3,
            },
            "note": "flags cal_valid|pid_enabled; packet_number u16 max (§5.1)",
        },
        {
            "seq": 0,
            "fields": {
                "mode": 2,
                "flags": 0x0000,
                "cmd_age_ms": 0,
                "v_cmd": 0.0,
                "w_cmd": 0.0,
                "v_meas": 0.0,
                "w_meas": 0.0,
                "uptime_ms": 0xFFFFFFFF,
                "packet_number": 0,
                "resync_count": 0,
            },
            "note": "RAW mode, zeroed fields, uptime_ms u32 wrap boundary",
        },
    ],
    "ODOM": [
        {
            "seq": 0,
            "fields": {
                "x": 1.25,
                "y": -2.5,
                "theta": 0.75,
                "v": 0.5,
                "w": -0.25,
                "enc_l": -123456,
                "enc_r": 654321,
                "t_ms": 987654321,
            },
        },
        {
            "seq": 0,
            "fields": {
                "x": 0.0,
                "y": 0.0,
                "theta": 3.140625,
                "v": 0.0,
                "w": 0.0,
                "enc_l": -2147483648,
                "enc_r": 2147483647,
                "t_ms": 0,
            },
            "note": "i32 extremes (encoder counts)",
        },
    ],
    "ENCODERS": [
        {
            "seq": 0,
            "fields": {
                "enc_l": -1000,
                "enc_r": 1000,
                "cps_l": -5000,
                "cps_r": 5000,
                "t_ms": 55555555,
            },
        }
    ],
    "SAMPLE": [
        {
            "seq": 0,
            "fields": {
                "t_ms": 1000,
                "pwm_l_us": 1650,
                "pwm_r_us": 1350,
                "cps_l": 1024,
                "cps_r": -1024,
                "tgt_cps_l": 2000,
                "tgt_cps_r": -2000,
            },
        },
        {
            "seq": 0,
            "fields": {
                "t_ms": 0xFFFFFFFF,
                "pwm_l_us": 1000,
                "pwm_r_us": 2000,
                "cps_l": -32768,
                "cps_r": 32767,
                "tgt_cps_l": 32767,
                "tgt_cps_r": -32768,
            },
            "note": "i16 extremes; PWM at §6 layout bounds [1000, 2000]",
        },
    ],
    "CAL_GET_TABLE": [{"seq": 20, "fields": {}}],
    "CAL_TABLE": [
        {
            "seq": 0,
            "fields": {
                "n_left": 16,
                "n_right": 16,
                "reserved": [0, 0],
                "pwm_l_us": CAL_PWM_L,
                "cps_l": CAL_CPS_L,
                "pwm_r_us": CAL_PWM_R,
                "cps_r": CAL_CPS_R,
            },
            "note": "full 16-point tables (§6); table_crc computed over the arrays",
        },
        {
            "seq": 0,
            "fields": {
                "n_left": 0,
                "n_right": 0,
                "reserved": [0, 0],
                "pwm_l_us": CAL_ZERO,
                "cps_l": CAL_ZERO,
                "pwm_r_us": CAL_ZERO,
                "cps_r": CAL_ZERO,
            },
            "note": "identity fallback (n_left = n_right = 0, §6)",
        },
    ],
    "CAL_WRITE_TABLE": [
        {
            "seq": 21,
            "fields": {
                "n_left": 16,
                "n_right": 16,
                "reserved": [0, 0],
                "pwm_l_us": CAL_PWM_L,
                "cps_l": CAL_CPS_L,
                "pwm_r_us": CAL_PWM_R,
                "cps_r": CAL_CPS_R,
            },
            "note": "same §6 layout as CAL_TABLE, embedded table_crc",
        }
    ],
    "CAL_CLEAR": [{"seq": 22, "fields": {}}],
    "RAW_MOTOR": [
        {"seq": 23, "fields": {"pwm_l_us": 1600, "pwm_r_us": 1400}},
        {
            "seq": 24,
            "fields": {"pwm_l_us": 1000, "pwm_r_us": 2000},
            "note": "PWM layout bounds [1000, 2000] (§6)",
        },
    ],
    "CFG_GET": [
        {"seq": 30, "fields": {"key": 0x0100}},
        {
            "seq": 31,
            "fields": {"key": 0xFFFF},
            "note": "0xFFFF = full snapshot request (§4)",
        },
    ],
    "CFG_SNAPSHOT": [
        {"seq": 0, "fields": {"key": 0x0100, "value": 2.95}},
        {
            "seq": 0,
            "fields": {"key": 0xFFFF, "value": 0.0},
            "note": "snapshot terminator frame (key 0xFFFF, §4)",
        },
    ],
    "CFG_SET": [{"seq": 32, "fields": {"key": 0x0300, "value": 1.0}}],
    "CFG_SAVE": [{"seq": 33, "fields": {}}],
    "CFG_LOAD": [{"seq": 34, "fields": {}}],
    "CFG_CLEAR": [{"seq": 35, "fields": {}}],
    "FAULT": [
        {
            "seq": 0,
            "fields": {
                "active_mask": 0x0003,
                "latched_mask": 0x0003,
                "event_count": 7,
                "near_miss_count": 2,
                "enc_spike_count": 1,
                "cmd_reject_count": 0,
                "t_ms": 42424242,
            },
        },
        {
            "seq": 0,
            "fields": {
                "active_mask": 0xFFFF,
                "latched_mask": 0xFFFF,
                "event_count": 0xFFFF,
                "near_miss_count": 0xFFFF,
                "enc_spike_count": 0xFFFF,
                "cmd_reject_count": 0xFFFF,
                "t_ms": 0,
            },
            "note": "u16 all-ones boundary on masks and counters",
        },
    ],
    "FAULT_GET": [{"seq": 36, "fields": {}}],
}

# Envelope edge groups (clearly named file envelope_edge.json):
# - seq_wrap: seq 0xFF followed by 0x00 (§1.2 free-running counter wraps).
# - crc_body_byte_pair: identical frames except ONE body byte -> crc differs.
# - crc_seq_pair: identical body, only seq differs -> crc differs (crc covers
#   msg_id|seq|body, §1.2 crc_scope).
EDGE_GROUPS: list[dict[str, Any]] = [
    {
        "group": "seq_wrap",
        "description": (
            "seq is a free-running u8 counter for host commands (§1.2): "
            "0xFF is followed by 0x00. Same message and fields throughout."
        ),
        "cases": [
            {
                "message": "CMD_VEL",
                "seq": 0xFF,
                "fields": {"v_m_s": 0.5, "w_rad_s": -0.25},
                "note": "last seq before the wrap",
            },
            {
                "message": "CMD_VEL",
                "seq": 0x00,
                "fields": {"v_m_s": 0.5, "w_rad_s": -0.25},
                "note": "first seq after the wrap",
            },
        ],
    },
    {
        "group": "crc_body_byte_pair",
        "description": (
            "Two frames identical except one body byte (STATUS.cmd_age_ms "
            "1000 vs 1001): the crc16 in the last two pre-COBS bytes changes."
        ),
        "cases": [
            {
                "message": "STATUS",
                "seq": 0,
                "fields": {
                    "mode": 1,
                    "flags": 0x0024,
                    "cmd_age_ms": 1000,
                    "v_cmd": 0.5,
                    "w_cmd": -0.25,
                    "v_meas": 0.4375,
                    "w_meas": -0.125,
                    "uptime_ms": 3600000,
                    "packet_number": 1,
                    "resync_count": 0,
                },
                "note": "pair member A (cmd_age_ms = 1000)",
            },
            {
                "message": "STATUS",
                "seq": 0,
                "fields": {
                    "mode": 1,
                    "flags": 0x0024,
                    "cmd_age_ms": 1001,
                    "v_cmd": 0.5,
                    "w_cmd": -0.25,
                    "v_meas": 0.4375,
                    "w_meas": -0.125,
                    "uptime_ms": 3600000,
                    "packet_number": 1,
                    "resync_count": 0,
                },
                "note": "pair member B (cmd_age_ms = 1001): crc differs",
            },
        ],
    },
    {
        "group": "crc_seq_pair",
        "description": (
            "Same message and fields, only seq differs (100 vs 101): the body "
            "bytes are identical but crc16 covers msg_id|seq|body (§1.2)."
        ),
        "cases": [
            {
                "message": "PING",
                "seq": 100,
                "fields": {"t_ms": 4242},
                "note": "pair member A (seq = 100)",
            },
            {
                "message": "PING",
                "seq": 101,
                "fields": {"t_ms": 4242},
                "note": "pair member B (seq = 101): crc differs",
            },
        ],
    },
]


# ---------------------------------------------------------------------------
# Negative vectors (P3b, repo-plan-v0 §2): malformed frames the codec must
# reject. Four classes: bad CRC, truncated frame, unknown message id,
# oversized payload. Each case carries the expected codec rejection
# (CODEC_ERRORS below, mirroring the CodecStatus enum emitted by
# render_codec_py.py / render_codec_c.py) and the protocol-level NACK code
# sourced from spec.yaml's enums.nack_error_code.
# ---------------------------------------------------------------------------

CODEC_ERRORS = {
    "ERR_TOO_LONG": -2,
    "ERR_NO_SPACE": -3,
    "ERR_TRUNCATED": -5,
    "ERR_BAD_CRC": -7,
    "ERR_UNKNOWN_MSG": -8,
}

# §4 reserved id space ("0x52–0x5F and classes 0x6x–0xFx are unassigned"):
# probes for the unknown-message-id class. Render-time asserted unassigned.
UNKNOWN_ID_PROBES: tuple[tuple[int, int, str], ...] = (
    (0x52, 1, "", "first reserved id (§4: 0x52–0x5F unassigned)"),
    (
        0x99,
        200,
        "deadbeef",
        (
            "reserved class 0x6x–0xFx; valid crc16 over a body, so the id "
            "alone is rejected (§3.3: NACK(UNKNOWN_MSG))"
        ),
    ),
)


def _nack(spec: Spec, name: str) -> dict[str, Any]:
    """{name, code} for a spec.yaml enums.nack_error_code member."""
    codes = {e.name: e.value for e in spec.error_codes}
    if name not in codes:
        raise ValueError(f"spec.yaml nack_error_code enum has no {name!r}")
    return {"name": name, "code": codes[name]}


def _codec_error(name: str) -> dict[str, Any]:
    """{name, value} for a codec rejection status (CODEC_ERRORS)."""
    return {"name": name, "value": CODEC_ERRORS[name]}


def _frame_pair(spec: Spec, msg_id: int, seq: int, body: bytes) -> tuple[bytes, bytes]:
    """(payload, wire) for msg_id|seq|body|crc16 COBS-framed (§1.1/§1.2)."""
    poly, init, xorout = _crc_params(spec)
    raw = bytes([msg_id, seq]) + body
    payload = raw + struct.pack("<H", crc16_ccitt_false(raw, poly, init, xorout))
    return payload, cobs_encode(payload, int(spec.frame["delimiter"]))


def _negative_groups(spec: Spec) -> list[dict[str, Any]]:
    """Build the four negative classes (repo-plan-v0 §2) from the spec."""
    by_name = {m.name: m for m in spec.messages}
    delimiter = int(spec.frame["delimiter"])
    max_body = int(spec.frame["max_payload_bytes"]) - ENVELOPE_OVERHEAD
    assigned = {m.id for m in spec.messages}

    def golden_body(msg_name: str) -> tuple[Message, int, bytes]:
        """(msg, seq, body) of the message's first golden case."""
        msg = by_name[msg_name]
        case = CASES[msg_name][0]
        fields = _resolve_fields(msg, case)
        poly, init, xorout = _crc_params(spec)
        _apply_table_crc(msg, fields, poly, init, xorout)
        return msg, case["seq"], encode_body(msg, fields)

    groups: list[dict[str, Any]] = []

    # -- bad CRC (§1.2/§1.3: crc16 covers msg_id|seq|body) ------------------
    bad_crc: list[dict[str, Any]] = []
    for case_id, msg_name, flip_index, flip_bit, note in (
        ("bad_crc_ping_crc_low_bit", "PING", -2, 0x01, "crc16 low byte: bit 0 flipped"),
        (
            "bad_crc_status_crc_high_bit",
            "STATUS",
            -1,
            0x80,
            "crc16 high byte: bit 7 flipped",
        ),
    ):
        msg, seq, body = golden_body(msg_name)
        payload, _wire = _frame_pair(spec, msg.id, seq, body)
        corrupted = bytearray(payload)
        corrupted[flip_index] ^= flip_bit
        bad_crc.append(
            {
                "case": case_id,
                "message": msg.name,
                "msg_id": f"0x{msg.id:02X}",
                "seq": seq,
                "note": note,
                "hex_wire": cobs_encode(bytes(corrupted), delimiter).hex(),
                "expected_codec_error": _codec_error("ERR_BAD_CRC"),
                "expected_nack_code": _nack(spec, "BAD_PAYLOAD"),
            }
        )
    groups.append(
        {
            "class": "bad_crc",
            "description": (
                "Well-formed frames with one bit of the trailing crc16 (LE, "
                "§1.2) flipped: the codec must reject with ERR_BAD_CRC "
                "(§1.3 desync recovery discards and resyncs)."
            ),
            "cases": bad_crc,
        }
    )

    # -- truncated frame (§1.2 envelope cut short) ---------------------------
    msg, seq, _body = golden_body("ESTOP")
    truncated: list[dict[str, Any]] = [
        {
            "case": "truncated_missing_crc",
            "message": "ESTOP",
            "msg_id": f"0x{msg.id:02X}",
            "seq": seq,
            "note": (
                "envelope cut short: msg_id|seq only, the two crc16 bytes "
                "are missing (raw frame < 4 B, §1.2)"
            ),
            "hex_wire": cobs_encode(bytes([msg.id, seq]), delimiter).hex(),
            "expected_codec_error": _codec_error("ERR_TRUNCATED"),
            "expected_nack_code": _nack(spec, "BAD_PAYLOAD"),
        },
        {
            "case": "truncated_cobs_group_overrun",
            "message": None,
            "note": (
                "COBS group code 0x05 promises 4 data bytes but only 2 "
                "follow before the delimiter: the block is truncated"
            ),
            "hex_wire": bytes([0x05, 0x11, 0x22, delimiter]).hex(),
            "expected_codec_error": _codec_error("ERR_TRUNCATED"),
            "expected_nack_code": _nack(spec, "BAD_PAYLOAD"),
        },
    ]
    groups.append(
        {
            "class": "truncated_frame",
            "description": (
                "Frames cut short: an envelope missing its crc16 bytes and "
                "a COBS block whose group code runs past the delimiter. The "
                "codec must reject with ERR_TRUNCATED."
            ),
            "cases": truncated,
        }
    )

    # -- unknown message id (§3.3: NACK(UNKNOWN_MSG)) ------------------------
    unknown: list[dict[str, Any]] = []
    for mid, probe_seq, body_hex, note in UNKNOWN_ID_PROBES:
        if mid in assigned:
            raise ValueError(
                f"render_vectors: unknown-id probe 0x{mid:02X} is assigned "
                "in the spec — pick a reserved id"
            )
        payload, wire = _frame_pair(spec, mid, probe_seq, bytes.fromhex(body_hex))
        unknown.append(
            {
                "case": f"unknown_msg_id_0x{mid:02X}",
                "message": None,
                "msg_id": f"0x{mid:02X}",
                "seq": probe_seq,
                "note": note,
                "hex_wire": wire.hex(),
                "expected_codec_error": _codec_error("ERR_UNKNOWN_MSG"),
                "expected_nack_code": _nack(spec, "UNKNOWN_MSG"),
            }
        )
    groups.append(
        {
            "class": "unknown_msg_id",
            "description": (
                "Well-formed frames (valid crc16) using reserved §4 ids: "
                "the codec must reject with ERR_UNKNOWN_MSG (§3.3)."
            ),
            "cases": unknown,
        }
    )

    # -- oversized payload (§1: max_payload_bytes is post-CRC, pre-COBS) -----
    oversized: list[dict[str, Any]] = []
    cmd_vel = by_name["CMD_VEL"]
    max_payload = int(spec.frame["max_payload_bytes"])
    for extra, note in (
        (1, f"body is max+1 ({max_body + 1} B)"),
        (44, f"body is max+44 ({max_body + 44} B)"),
    ):
        n = max_body + extra
        body = bytes(i & 0xFF for i in range(n))
        oversized.append(
            {
                "case": f"oversized_payload_{n}_bytes",
                "message": "CMD_VEL",
                "msg_id": f"0x{cmd_vel.id:02X}",
                "seq": 7,
                "note": (
                    f"encode-side: {note}; exceeds the §1 "
                    f"{max_payload} B payload limit"
                ),
                "hex_body": body.hex(),
                "expected_codec_error": _codec_error("ERR_TOO_LONG"),
                "expected_nack_code": _nack(spec, "BAD_PAYLOAD"),
            }
        )
        # Decode-side twin: a CRC-valid wire frame whose payload exceeds the
        # §1 cap. The C codec rejects it with NO_SPACE from the 160 B decode
        # buffer cap inside cobs_decode (before the CRC check); the Python
        # codec must match.
        _payload, wire = _frame_pair(spec, cmd_vel.id, 7, body)
        oversized.append(
            {
                "case": f"oversized_decode_payload_{max_payload + extra}",
                "message": "CMD_VEL",
                "msg_id": f"0x{cmd_vel.id:02X}",
                "seq": 7,
                "note": (
                    f"decode-side: CRC-valid frame, payload is max+{extra} "
                    f"({max_payload + extra} B post-CRC, pre-COBS); "
                    "frame_decode must reject with ERR_NO_SPACE like the "
                    "C decode-buffer cap"
                ),
                "hex_wire": wire.hex(),
                "expected_codec_error": _codec_error("ERR_NO_SPACE"),
                "expected_nack_code": _nack(spec, "BAD_PAYLOAD"),
            }
        )
    groups.append(
        {
            "class": "oversized_payload",
            "description": (
                "Payloads whose msg_id|seq|body|crc16 exceeds §1 "
                "max_payload_bytes (post-CRC, pre-COBS). Encode-side cases "
                "(hex_body): frame_encode must refuse with ERR_TOO_LONG "
                "before any bytes hit the wire. Decode-side cases "
                "(hex_wire, CRC-valid): frame_decode must reject with "
                "ERR_NO_SPACE, mirroring the C codec's 160 B decode-buffer "
                "cap that fires before the CRC check."
            ),
            "cases": oversized,
        }
    )
    return groups


def _resolve_fields(msg: Message, case: dict[str, Any]) -> dict[str, Any]:
    """Case fields + spec-pinned values, in spec field order.

    f32 values are normalised to their exact float32 image so the JSON
    number re-packs to the same four body bytes.
    """
    provided = case["fields"]
    unknown = set(provided) - {f.name for f in msg.fields}
    if unknown:
        raise ValueError(f"{msg.name}: case names unknown fields {sorted(unknown)}")
    fields: dict[str, Any] = {}
    for f in msg.fields:
        if f.name in provided:
            value = provided[f.name]
        elif f.value is not None:
            value = f.value
        elif msg.name in CAL_TABLE_NAMES and f.name == "table_crc":
            # Placeholder: _apply_table_crc recomputes it from the arrays.
            value = 0
        else:
            raise ValueError(f"{msg.name}: case omits field {f.name!r}")
        if f.type == "f32":
            value = _f32_exact(value)
        fields[f.name] = value
    return fields


def _apply_table_crc(
    msg: Message, fields: dict[str, Any], poly: int, init: int, xorout: int
) -> None:
    """§6: table_crc = CRC-16/CCITT-FALSE over the four point arrays."""
    if msg.name not in CAL_TABLE_NAMES:
        return
    data = b"".join(
        struct.pack("<h", v) for name in TABLE_CRC_ARRAYS for v in fields[name]
    )
    fields["table_crc"] = crc16_ccitt_false(data, poly, init, xorout)


def _build_case(
    spec: Spec,
    msg: Message,
    seq: int,
    case_fields: dict[str, Any],
    note: str | None,
) -> dict[str, Any]:
    """One golden vector: fields plus computed hex_payload / hex_wire."""
    poly, init, xorout = _crc_params(spec)
    fields = _resolve_fields(msg, {"fields": case_fields, "seq": seq})
    _apply_table_crc(msg, fields, poly, init, xorout)
    payload, wire = _frame_pair(spec, msg.id, seq, encode_body(msg, fields))
    max_payload = int(spec.frame["max_payload_bytes"])
    if len(payload) > max_payload:
        raise ValueError(
            f"{msg.name}: payload {len(payload)} B exceeds §1 max {max_payload} B"
        )
    case: dict[str, Any] = {"message": msg.name}
    if note:
        case["note"] = note
    case["seq"] = seq
    case["fields"] = fields
    case["hex_payload"] = payload.hex()
    case["hex_wire"] = wire.hex()
    return case


def _json(text: dict[str, Any]) -> str:
    """Deterministic JSON text (2-space indent, insertion order preserved)."""
    return json.dumps(text, indent=2, ensure_ascii=True)


def render_vectors(spec: Spec) -> dict[str, str]:
    """Render every protocol/vectors/*.json file: path -> JSON text.

    One file per message (spec order), envelope_edge.json (seq wrap and CRC
    placement pairs), negatives.json (P3b negative classes), and index.json
    (manifest). The CLI feeds each entry to the deterministic writer, so a
    double run is byte-identical.
    """
    missing = [m.name for m in spec.messages if m.name not in CASES]
    if missing:
        raise ValueError(f"render_vectors: no golden cases for {missing}")
    unknown = sorted(set(CASES) - {m.name for m in spec.messages})
    if unknown:
        raise ValueError(f"render_vectors: CASES names unknown messages {unknown}")

    files: dict[str, str] = {}
    manifest: list[dict[str, Any]] = []
    total = 0
    for msg in spec.messages:
        vectors = [
            _build_case(spec, msg, case["seq"], case["fields"], case.get("note"))
            for case in CASES[msg.name]
        ]
        name = f"{msg.name.lower()}.json"
        files[f"protocol/vectors/{name}"] = _json(
            {
                "message": msg.name,
                "msg_id": f"0x{msg.id:02X}",
                "vectors": vectors,
            }
        )
        manifest.append(
            {
                "file": name,
                "message": msg.name,
                "msg_id": f"0x{msg.id:02X}",
                "vectors": len(vectors),
            }
        )
        total += len(vectors)

    groups: list[dict[str, Any]] = []
    by_name = {m.name: m for m in spec.messages}
    for group in EDGE_GROUPS:
        cases = [
            _build_case(
                spec,
                by_name[case["message"]],
                case["seq"],
                case["fields"],
                case.get("note"),
            )
            for case in group["cases"]
        ]
        groups.append(
            {
                "group": group["group"],
                "description": group["description"],
                "cases": cases,
            }
        )
        total += len(cases)
    files["protocol/vectors/envelope_edge.json"] = _json(
        {
            "file": "envelope_edge",
            "description": (
                "Envelope edge vectors: seq wrap (0xFF -> 0x00) and CRC "
                "placement pairs (body-byte pair, seq-only pair)."
            ),
            "groups": groups,
        }
    )

    neg_groups = _negative_groups(spec)
    neg_classes = {g["class"]: len(g["cases"]) for g in neg_groups}
    neg_total = sum(neg_classes.values())
    files["protocol/vectors/negatives.json"] = _json(
        {
            "file": "negatives",
            "description": (
                "Negative conformance vectors (P3b, repo-plan-v0 §2): "
                "malformed frames the codec must reject. Decode-side cases "
                "carry hex_wire; encode-side cases carry hex_body for "
                "frame_encode (the oversized_payload class carries both "
                "sides). Every case names the expected "
                "codec rejection (expected_codec_error) and the protocol "
                "NACK code from spec.yaml enums.nack_error_code "
                "(expected_nack_code)."
            ),
            "classes": neg_groups,
        }
    )

    files["protocol/vectors/index.json"] = _json(
        {
            "description": (
                "Golden conformance vectors generated from protocol/spec.yaml "
                "by arlobot_codegen (repo-plan-v0 §2). Case format: "
                "{message, seq, fields, hex_payload (pre-COBS, incl. crc16), "
                "hex_wire (COBS+delimiter)}. Negative cases (bad CRC, "
                "truncated frame, unknown message id, oversized payload) "
                "live in negatives.json."
            ),
            "files": manifest
            + [
                {
                    "file": "envelope_edge.json",
                    "message": None,
                    "msg_id": None,
                    "vectors": sum(len(g["cases"]) for g in groups),
                }
            ],
            "message_count": len(manifest),
            "total_vectors": total,
            "negatives": {
                "file": "negatives.json",
                "total_cases": neg_total,
                "classes": neg_classes,
            },
        }
    )
    return files
