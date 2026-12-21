"""render_codec_py.py — emit host/src/arlobot/gen/codec.py from the spec.

The Python codec is the host-side mirror of the C codec (render_codec_c.py):
same message ids, enums, config-key bounds, timing constants, CRC-16 (§1.4),
COBS framing (§1.1), and envelope encode/decode semantics (§1.2) — one
source of truth (spec.yaml), two targets.

Constraints: pure stdlib Python 3.11+, IntEnum/dataclass based, full type
hints (mypy --strict conventions), black- and ruff-clean output.

Determinism: emission follows spec-file order, no timestamps; the CRC table
is computed from the spec's pinned §1.4 parameters.
Dependencies: stdlib only.
"""

from __future__ import annotations

from .spec import Spec

# Envelope fixed overhead: msg_id u8 + seq u8 + crc16 u16 (§1.2 layout).
ENVELOPE_OVERHEAD = 4

BANNER = '''"""codec.py — GENERATED FILE — DO NOT EDIT.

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
'''


def _py_id(name: str) -> str:
    """Dotted lower config name -> upper snake Python identifier fragment."""
    return name.replace(".", "_").upper()


def _py_float(value: float) -> str:
    """Deterministic Python float literal: ints keep a .0, floats use repr."""
    if isinstance(value, int):
        return f"{float(value)!r}"
    return repr(value)


def _flat(text: str) -> str:
    return " ".join(text.split())


def _crc_params(spec: Spec) -> tuple[int, int, int]:
    """(poly, init, xorout) from the pinned §1.4 crc16 section."""
    crc = spec.crc16
    if bool(crc["refin"]) or bool(crc["refout"]):
        raise ValueError("render_codec_py: reflected CRC-16 is not supported")
    if int(crc["width"]) != 16:
        raise ValueError("render_codec_py: only width-16 CRC-16 is supported")
    return int(crc["poly"]), int(crc["init"]), int(crc["xorout"])


def _crc_table(poly: int) -> list[int]:
    """MSB-first 256-entry byte table for the pinned CRC-16 polynomial."""
    table: list[int] = []
    for i in range(256):
        crc = i << 8
        for _ in range(8):
            crc = ((crc << 1) ^ poly) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
        table.append(crc)
    return table


def _enum_class(
    cls: str, base: str, doc: str, rows: list[tuple[str, str, str]]
) -> list[str]:
    """One IntEnum/IntFlag class: rows are (member, value, trailing comment).

    Comments that would push a member line past black's 88-column limit move
    to their own line above the member (black never rewraps comments).
    """
    lines = [f"class {cls}({base}):", f'    """{doc}"""', ""]
    for member, value, comment in rows:
        line = f"    {member} = {value}"
        if comment and len(f"{line}  # {comment}") <= 88:
            line = f"{line}  # {comment}"
        elif comment:
            lines.append(f"    # {comment}")
        lines.append(line)
    lines.append("")
    return lines


def _frame_constants(spec: Spec) -> list[str]:
    frame = spec.frame
    max_payload = int(frame["max_payload_bytes"])
    poly, init, xorout = _crc_params(spec)
    kat = spec.crc16["known_answer_test"]
    return [
        "# Frame & envelope constants (protocol §1.1/§1.2).",
        f"FRAME_DELIMITER = 0x{int(frame['delimiter']):02X}",
        f"FRAME_MAX_PAYLOAD_BYTES = {max_payload}",
        "# Pre-COBS payload = msg_id u8 | seq u8 | body | crc16 u16 (§1.2).",
        f"FRAME_MAX_BODY_BYTES = FRAME_MAX_PAYLOAD_BYTES - {ENVELOPE_OVERHEAD}",
        f"FRAME_SEQ_WIDTH_BITS = {int(spec.envelope['seq_width_bits'])}",
        "",
        f"# CRC-16 ({spec.crc16['name']}, protocol §1.4, pinned by amendment v0.3):",
        f"# poly 0x{poly:04X} MSB-first, init 0x{init:04X}, xorout 0x{xorout:04X}.",
        f'# Known answer: "{_flat(str(kat["input"]))}" -> 0x{int(kat["expected"]):04X}',
        f"CRC16_INIT = 0x{init:04X}",
        f"CRC16_XOROUT = 0x{xorout:04X}",
        "",
    ]


def _messages(spec: Spec) -> list[str]:
    rows = []
    for msg in spec.messages:
        note = f"{msg.dir}{' acked' if msg.acked else ' not acked'}"
        if msg.note:
            note = f"{note} — {_flat(msg.note)}"
        rows.append((msg.name, f"0x{msg.id:02X}", note))
    return _enum_class(
        "MsgId", "IntEnum", "Message ids — protocol §4 message map.", rows
    )


def _enums(spec: Spec) -> list[str]:
    lines: list[str] = []
    lines += _enum_class(
        "NackCode",
        "IntEnum",
        "NACK error codes — protocol §5.3.",
        [
            (e.name.upper(), str(e.value), _flat(e.note) if e.note else "")
            for e in spec.error_codes
        ],
    )
    lines += _enum_class(
        "CapBit",
        "IntFlag",
        "HELLO_ACK caps bit masks — protocol §4.",
        [
            (e.name.upper(), f"0x{1 << e.value:04X}", _flat(e.note) if e.note else "")
            for e in spec.caps
        ],
    )
    lines += _enum_class(
        "StatusFlag",
        "IntFlag",
        "STATUS.flags bit masks — protocol §5.1 (u16).",
        [
            (e.name.upper(), f"0x{1 << e.value:04X}", _flat(e.note) if e.note else "")
            for e in spec.status_flags
        ],
    )
    lines += _enum_class(
        "Mode",
        "IntEnum",
        "Mode values — protocol §5.2 (SET_MODE arg, STATUS.mode).",
        [
            (e.name.upper(), str(e.value), _flat(e.note) if e.note else "")
            for e in spec.modes
        ],
    )
    return lines


def _config(spec: Spec) -> list[str]:
    cfg = spec.config
    lines = [
        f"# Config keys — protocol §7 ({len(cfg.keys)} x {cfg.value_type}), ROM bounds",
        "# from safety-v0.md §7 (inclusive). Violation action per key below.",
        f"CFG_SNAPSHOT_KEY = 0x{cfg.snapshot_key:04X}",
        f"CFG_KEY_COUNT = {len(cfg.keys)}",
        "",
    ]
    lines += _enum_class(
        "ConfigKeyId",
        "IntEnum",
        "§7 config key ids.",
        [
            (
                _py_id(k.name),
                f"0x{k.key:04X}",
                f"{k.on_violation or cfg.default_on_violation} on violation",
            )
            for k in cfg.keys
        ],
    )
    lines += [
        "@dataclass(frozen=True)",
        "class ConfigKeySpec:",
        '    """One §7 config key with its frozen default and safety-v0 §7 bounds."""',
        "",
        "    key: int",
        "    name: str",
        "    default: float",
        "    min_value: float",
        "    max_value: float",
        "    on_violation: str",
        "    meaning: str",
        "",
        "# §7 config keys with safety-v0 §7 ROM bounds (inclusive), spec order.",
        "CONFIG_KEYS: tuple[ConfigKeySpec, ...] = (",
    ]
    for entry in cfg.keys:
        action = entry.on_violation or cfg.default_on_violation
        meaning = _flat(entry.meaning) if entry.meaning else entry.name
        lines += [
            "    ConfigKeySpec(",
            f"        key=0x{entry.key:04X},",
            f'        name="{entry.name}",',
            f"        default={_py_float(entry.default)},",
            f"        min_value={_py_float(entry.min)},",
            f"        max_value={_py_float(entry.max)},",
            f'        on_violation="{action}",',
            f'        meaning="{meaning}",',
            "    ),",
        ]
    lines += [
        ")",
        "",
        "CONFIG_BY_KEY: dict[int, ConfigKeySpec] = {c.key: c for c in CONFIG_KEYS}",
        "",
    ]
    return lines


def _timings(spec: Spec) -> list[str]:
    lines = ["# Timing constants — protocol §9 timing summary."]
    for key, value in spec.timings.items():
        ident = f"TIMING_{key.upper()}"
        if isinstance(value, bool):
            lines.append(f"# {key}: {value}")
        elif isinstance(value, int):
            lines.append(f"{ident} = {value}")
        elif isinstance(value, float):
            lines.append(f"{ident} = {value!r}")
        elif isinstance(value, list):
            if all(isinstance(v, (int, float)) for v in value):
                items = ", ".join(
                    repr(float(v)) if isinstance(v, float) else str(int(v))
                    for v in value
                )
                lines.append(f"{ident}: tuple[float, ...] = ({items})")
            else:
                items = ", ".join(f'"{v}"' for v in value)
                lines.append(f"{ident}: tuple[str, ...] = ({items})")
        else:
            lines.append(f"# {key}: {_flat(str(value))}")
    lines.append("")
    return lines


def _status_and_error() -> list[str]:
    return [
        "class CodecStatus(IntEnum):",
        '    """Codec status codes: 0 = ok, negative = error (mirrors arlo_status)."""',
        "",
        "    OK = 0",
        "    ERR_NULL = -1",
        "    ERR_TOO_LONG = -2",
        "    ERR_NO_SPACE = -3",
        "    ERR_NO_DELIMITER = -4",
        "    ERR_TRUNCATED = -5",
        "    ERR_BAD_COBS = -6",
        "    ERR_BAD_CRC = -7",
        "    ERR_UNKNOWN_MSG = -8",
        "",
        "",
        "class CodecError(Exception):",
        '    """Frame codec failure carrying a CodecStatus."""',
        "",
        "    def __init__(self, status: CodecStatus) -> None:",
        "        super().__init__(status.name)",
        "        self.status = status",
        "",
    ]


def _crc_function(spec: Spec) -> list[str]:
    poly, _, xorout = _crc_params(spec)
    table = _crc_table(poly)
    lines = [
        "",
        f"# CRC-16/{spec.crc16['name']} byte table (poly 0x{poly:04X}, MSB-first).",
        "_CRC16_TABLE: tuple[int, ...] = (",
    ]
    for value in table:
        lines.append(f"    0x{value:04X},")
    lines += [
        ")",
        "",
        "",
        "def crc16_ccitt_false(data: bytes, crc: int = CRC16_INIT) -> int:",
        '    """CRC-16 over data, table-driven, byte-at-a-time (§1.4)."""',
        "    for byte in data:",
        "        idx = ((crc >> 8) ^ byte) & 0xFF",
        "        crc = ((crc << 8) ^ _CRC16_TABLE[idx]) & 0xFFFF",
        f"    return crc ^ 0x{xorout:04X}",
        "",
    ]
    return lines


def _frame_dataclass() -> list[str]:
    return [
        "",
        "@dataclass(frozen=True)",
        "class Frame:",
        '    """Decoded envelope: msg_id, seq, and body bytes (§1.2)."""',
        "",
        "    msg_id: int",
        "    seq: int",
        "    body: bytes",
        "",
        "",
        "_KNOWN_MSG_IDS: frozenset[int] = frozenset(int(m) for m in MsgId)",
        "",
    ]


def _codec_functions() -> list[str]:
    return [
        "",
        "def cobs_encode(data: bytes) -> bytes:",
        '    """COBS-encode data (§1.1); returns the encoded block (no delimiter)."""',
        "    out = bytearray([0x00])",
        "    code_idx = 0",
        "    code = 1",
        "    for byte in data:",
        "        if byte == 0x00:",
        "            out[code_idx] = code",
        "            code = 1",
        "            code_idx = len(out)",
        "            out.append(0x00)",
        "        else:",
        "            out.append(byte)",
        "            code += 1",
        "            if code == 0xFF:",
        "                out[code_idx] = code",
        "                code = 1",
        "                code_idx = len(out)",
        "                out.append(0x00)",
        "    out[code_idx] = code",
        "    return bytes(out)",
        "",
        "",
        "def cobs_decode(block: bytes) -> bytes:",
        '    """COBS-decode a block (no delimiter); raises CodecError."""',
        "    if not block:",
        "        raise CodecError(CodecStatus.ERR_TRUNCATED)",
        "    out = bytearray()",
        "    i = 0",
        "    n = len(block)",
        "    while i < n:",
        "        code = block[i]",
        "        i += 1",
        "        if code == 0x00:",
        "            raise CodecError(CodecStatus.ERR_BAD_COBS)",
        "        for _ in range(1, code):",
        "            if i >= n:",
        "                raise CodecError(CodecStatus.ERR_TRUNCATED)",
        "            out.append(block[i])",
        "            i += 1",
        "        if code != 0xFF and i < n:",
        "            # implicit zero between groups (never after the last)",
        "            out.append(0x00)",
        "    return bytes(out)",
        "",
        "",
        'def frame_encode(msg_id: int, seq: int, body: bytes = b"") -> bytes:',
        '    """Encode one frame: COBS(msg_id | seq | body | crc16 LE) + 0x00',
        "",
        "    delimiter (§1.1/§1.2). Raises CodecError on an over-long body.",
        '    """',
        "    if not 0 <= msg_id <= 0xFF or not 0 <= seq <= 0xFF:",
        '        raise ValueError("msg_id and seq must fit in one byte")',
        "    if len(body) > FRAME_MAX_BODY_BYTES:",
        "        raise CodecError(CodecStatus.ERR_TOO_LONG)",
        "    raw = bytearray([msg_id, seq])",
        "    raw.extend(body)",
        '    raw.extend(struct.pack("<H", crc16_ccitt_false(bytes(raw))))',
        "    return cobs_encode(bytes(raw)) + bytes((FRAME_DELIMITER,))",
        "",
        "",
        "def frame_decode(data: bytes) -> Frame:",
        '    """Decode one delimited frame (data must end with the 0x00 delimiter).',
        "",
        "    Checks CRC, rejects unknown msg ids and truncated frames; raises",
        "    CodecError with the same status codes as the C codec.",
        '    """',
        "    if not data or data[-1] != FRAME_DELIMITER:",
        "        raise CodecError(CodecStatus.ERR_NO_DELIMITER)",
        "    raw = cobs_decode(data[:-1])",
        "    if len(raw) < 4:",
        "        raise CodecError(CodecStatus.ERR_TRUNCATED)",
        "    crc = crc16_ccitt_false(raw[:-2])",
        '    wire = struct.unpack_from("<H", raw, len(raw) - 2)[0]',
        "    if crc != wire:",
        "        raise CodecError(CodecStatus.ERR_BAD_CRC)",
        "    if raw[0] not in _KNOWN_MSG_IDS:",
        "        raise CodecError(CodecStatus.ERR_UNKNOWN_MSG)",
        "    return Frame(msg_id=raw[0], seq=raw[1], body=bytes(raw[2:-2]))",
    ]


def _blank_lines(lines: list[str]) -> list[str]:
    """Pin black's blank-line rules so the emitted source is black-stable.

    Two blank lines before a top-level class/def (one before a nested one)
    and after an indented block ends; none directly after a class header or
    decorator line or before a closing bracket; at most one blank line
    anywhere else (black never re-adds what it removed).
    """
    out: list[str] = []
    for line in lines:
        if line == "":
            out.append(line)
            continue
        blanks = 0
        while out and out[-1] == "":
            out.pop()
            blanks += 1
        if out:
            prev = out[-1]
            prev_indented = prev.startswith((" ", "\t"))
            cur_indented = line.startswith((" ", "\t"))
            starts_block = line.lstrip().startswith(("class ", "def ", "@"))
            prev_is_header = prev.lstrip().startswith(("class ", "@"))
            if line[:1] in (")", "]", "}") or prev_is_header:
                blanks = 0
            elif starts_block:
                blanks = 1 if cur_indented else 2
            elif prev_indented and not cur_indented:
                blanks = max(blanks, 2)
            else:
                blanks = min(blanks, 1)
        out.extend([""] * blanks)
        out.append(line)
    return out


def render_codec_py(spec: Spec) -> str:
    """Render host/src/arlobot/gen/codec.py (deterministic)."""
    lines: list[str] = [BANNER]
    lines += _frame_constants(spec)
    lines += _messages(spec)
    lines += _enums(spec)
    lines += _config(spec)
    lines += _timings(spec)
    lines += _status_and_error()
    lines += _crc_function(spec)
    lines += _frame_dataclass()
    lines += _codec_functions()
    return "\n".join(_blank_lines(lines))
