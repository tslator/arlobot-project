"""render_codec_c.py — emit firmware/gen/arlobot_codec.{h,c} from the spec.

The C codec is the firmware-side protocol implementation source of record:
message-id constants, NACK/caps/STATUS/mode enums, the §7 config-key table
with safety-v0 §7 ROM bounds, §9 timing constants, the §1.4 CRC-16 (table-
driven, byte-at-a-time), COBS framing (§1.1), and envelope encode/decode
(§1.2). Every constant is transcribed from spec.yaml — nothing is invented.

Constraints (frozen protocol §1, repo-plan-v0 §2/§3.1): C99, includes only
stdint.h/stddef.h, no malloc, no VLAs, caller-provided buffers with explicit
lengths, every length checked. Output is clang-format clean (LLVM style,
IndentWidth 4, ColumnLimit 100) and compiles -std=c99 -Wall -Wextra -Werror.

Determinism: emission follows spec-file order, no timestamps; the CRC table
is computed from the spec's pinned poly/init/refin parameters.
Dependencies: stdlib only.
"""

from __future__ import annotations

from .spec import EnumEntry, Spec

# Envelope fixed overhead: msg_id u8 + seq u8 + crc16 u16 (§1.2 layout).
ENVELOPE_OVERHEAD = 4

# Matches .clang-format ColumnLimit; emitted lines must already satisfy it.
COLUMN_LIMIT = 100

BANNER_H = """\
/* arlobot_codec.h — GENERATED FILE — DO NOT EDIT.
 *
 * Generated from protocol/spec.yaml by arlobot_codegen (repo-plan-v0 §4).
 * Frozen authority: docs/specs/arlobot-protocol-v0.md and
 * docs/specs/safety-v0.md; spec.yaml is their re-expression.
 *
 * C99 only: stdint.h/stddef.h, no malloc, no VLAs, caller-provided buffers.
 */
#ifndef ARLOBOT_CODEC_H
#define ARLOBOT_CODEC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
"""

BANNER_C = """\
/* arlobot_codec.c — GENERATED FILE — DO NOT EDIT.
 *
 * Generated from protocol/spec.yaml by arlobot_codegen (repo-plan-v0 §4).
 * Frozen authority: docs/specs/arlobot-protocol-v0.md and
 * docs/specs/safety-v0.md; spec.yaml is their re-expression.
 */
#include "arlobot_codec.h"
"""


def _c_id(name: str) -> str:
    """Dotted lower config name -> upper snake C identifier fragment."""
    return name.replace(".", "_").upper()


def _c_float(value: float) -> str:
    """Deterministic C float literal: ints keep a .0, floats use repr."""
    if isinstance(value, int):
        return f"{value}.0f"
    return f"{value!r}f"


def _c_uint(value: int) -> str:
    return f"{value}U"


def _flat(text: str) -> str:
    return " ".join(text.split())


def _crc_params(spec: Spec) -> tuple[int, int, int, bool]:
    """(poly, init, xorout, refin) from the pinned §1.4 crc16 section."""
    crc = spec.crc16
    refin = bool(crc["refin"])
    if refin or bool(crc["refout"]):
        raise ValueError("render_codec_c: reflected CRC-16 is not supported")
    if int(crc["width"]) != 16:
        raise ValueError("render_codec_c: only width-16 CRC-16 is supported")
    return int(crc["poly"]), int(crc["init"]), int(crc["xorout"]), refin


def _crc_table(poly: int) -> list[int]:
    """MSB-first 256-entry byte table for the pinned CRC-16 polynomial."""
    table: list[int] = []
    for i in range(256):
        crc = i << 8
        for _ in range(8):
            crc = ((crc << 1) ^ poly) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
        table.append(crc)
    return table


def _wrap_comment(text: str, indent: int, limit: int = COLUMN_LIMIT) -> list[str]:
    """Wrap flat text into a /* ... */ block within the column limit."""
    heads = (" " * indent + "/* ", " " * indent + " * ")
    rows: list[list[str]] = []
    cur: list[str] = []
    for word in text.split():
        head = heads[0] if not rows else heads[1]
        if cur and len(head + " ".join(cur + [word])) > limit - 3:
            rows.append(cur)
            cur = [word]
        else:
            cur.append(word)
    if cur:
        rows.append(cur)
    out: list[str] = []
    for i, row in enumerate(rows):
        line = heads[0 if i == 0 else 1] + " ".join(row)
        if i == len(rows) - 1:
            line += " */"
        out.append(line)
    return out


def _comment_runs(entries: list[tuple[str, str]], moved: list[bool]) -> list[list[int]]:
    """Indices of maximal runs of consecutive entries keeping a trailing comment."""
    runs: list[list[int]] = []
    i = 0
    while i < len(entries):
        if entries[i][1] and not moved[i]:
            j = i
            while j < len(entries) and entries[j][1] and not moved[j]:
                j += 1
            runs.append(list(range(i, j)))
            i = j
        else:
            i += 1
    return runs


def _align_members(
    entries: list[tuple[str, str]], indent: int = 4, limit: int = COLUMN_LIMIT
) -> list[str]:
    """Emit (code, trailing-comment) rows clang-format will not rewrite.

    Comments align one space past the widest code in each consecutive run
    (AlignTrailingComments); a comment that cannot fit the column limit that
    way moves to a wrapped block above its row, which splits the run.
    """
    moved = [False] * len(entries)
    while True:
        violators = [
            k
            for run in _comment_runs(entries, moved)
            for k in run
            if indent
            + max(len(entries[x][0]) for x in run)
            + 1
            + len(entries[k][1])
            + 6
            > limit
        ]
        if not violators:
            break
        for k in violators:
            moved[k] = True
    widths: dict[int, int] = {}
    for run in _comment_runs(entries, moved):
        width = max(len(entries[x][0]) for x in run)
        for k in run:
            widths[k] = width
    out: list[str] = []
    for k, (code, comment) in enumerate(entries):
        if comment and k in widths:
            pad = widths[k] - len(code) + 1
            out.append(" " * indent + code + " " * pad + f"/* {comment} */")
        elif comment:
            out += _wrap_comment(comment, indent, limit)
            out.append(" " * indent + code)
        else:
            out.append(" " * indent + code)
    return out


def _signature(
    head: str,
    params: list[str],
    suffix: str,
    indent: int = 0,
    limit: int = COLUMN_LIMIT,
) -> list[str]:
    """One declaration/definition header, greedy-filled like clang-format Align."""
    first = " " * indent + head + "("
    if len(first) + len(", ".join(params)) + len(suffix) <= limit:
        return [first + ", ".join(params) + suffix]
    align = " " * len(first)
    lines: list[str] = []
    cur = first
    for idx, param in enumerate(params):
        piece = param + (suffix if idx == len(params) - 1 else ",")
        candidate = cur + ("" if cur.endswith("(") else " ") + piece
        if not cur.endswith("(") and len(candidate) > limit:
            lines.append(cur)
            cur = align + piece
        else:
            cur = candidate
    lines.append(cur)
    return lines


def _enum_block(name: str, entries: list[tuple[str, str, str]]) -> list[str]:
    """One C enum: entries are (identifier, value, trailing comment or '')."""
    lines = [f"enum {name} {{"]
    lines += _align_members(
        [(f"{ident} = {value},", comment) for ident, value, comment in entries]
    )
    lines.append("};")
    return lines


def _msg_ident(name: str) -> str:
    return f"ARLO_MSG_{name}"


def _frame_constants(spec: Spec) -> list[str]:
    frame = spec.frame
    max_payload = int(frame["max_payload_bytes"])
    lines = [
        "/* Frame & envelope constants (protocol §1.1/§1.2). */",
        f"#define ARLO_FRAME_DELIMITER 0x{int(frame['delimiter']):02X}U",
        f"#define ARLO_FRAME_MAX_PAYLOAD_BYTES {_c_uint(max_payload)}",
        "/* Pre-COBS payload = msg_id u8 | seq u8 | body | crc16 u16 (§1.2). */",
        (
            f"#define ARLO_FRAME_MAX_BODY_BYTES ({_c_uint(max_payload)} - "
            f"{_c_uint(ENVELOPE_OVERHEAD)})"
        ),
        f"#define ARLO_FRAME_SEQ_WIDTH_BITS {_c_uint(int(spec.envelope['seq_width_bits']))}",
        "",
    ]
    return lines


def _crc_constants(spec: Spec) -> list[str]:
    poly, init, xorout, _ = _crc_params(spec)
    kat = spec.crc16["known_answer_test"]
    return [
        f"/* CRC-16 ({spec.crc16['name']}, protocol §1.4, pinned by amendment v0.3):",
        f" * poly 0x{poly:04X} MSB-first, init 0x{init:04X}, xorout 0x{xorout:04X}.",
        (
            f" * Known answer: \"{_flat(str(kat['input']))}\" -> "
            f"0x{int(kat['expected']):04X}. */"
        ),
        f"#define ARLO_CRC16_INIT 0x{init:04X}U",
        f"#define ARLO_CRC16_XOROUT 0x{xorout:04X}U",
        "",
        "/* CRC-16 over data[0..len), table-driven, byte-at-a-time. */",
        "uint16_t arlo_crc16_ccitt_false(const uint8_t *data, size_t len);",
        "",
    ]


def _status_enum() -> list[str]:
    lines = ["/* Codec status codes: 0 = ok, negative = error. */", "typedef enum {"]
    codes = [
        ("ARLO_OK", "0", "success"),
        ("ARLO_ERR_NULL", "-1", "null pointer argument"),
        ("ARLO_ERR_TOO_LONG", "-2", "body exceeds ARLO_FRAME_MAX_BODY_BYTES"),
        ("ARLO_ERR_NO_SPACE", "-3", "caller buffer too small"),
        ("ARLO_ERR_NO_DELIMITER", "-4", "frame does not end with 0x00 (§1.1)"),
        ("ARLO_ERR_TRUNCATED", "-5", "frame shorter than the minimum envelope"),
        ("ARLO_ERR_BAD_COBS", "-6", "COBS block contains a 0x00 byte"),
        ("ARLO_ERR_BAD_CRC", "-7", "crc16 mismatch (§1.2)"),
        ("ARLO_ERR_UNKNOWN_MSG", "-8", "msg_id not in the §4 message map"),
    ]
    lines += _align_members([(f"{i} = {v},", c) for i, v, c in codes])
    lines += ["} arlo_status;", ""]
    return lines


def _messages_section(spec: Spec) -> list[str]:
    lines = [
        "/* Message ids — protocol §4 message map (dir H host->MCU, M MCU->host). */"
    ]
    rows: list[tuple[str, str, str]] = []
    for msg in spec.messages:
        note = f"{msg.dir}{' acked' if msg.acked else ' not acked'}"
        if msg.note:
            note = f"{note} — {_flat(msg.note)}"
        rows.append((_msg_ident(msg.name), f"0x{msg.id:02X}", note))
    lines += _enum_block("arlo_msg_id", rows)
    lines += [
        "",
        "/* Nonzero iff msg_id is assigned in the §4 message map. */",
        "int arlo_msg_id_is_known(uint8_t msg_id);",
        "",
    ]
    return lines


def _enum_section(
    title: str,
    name: str,
    prefix: str,
    entries: list[EnumEntry],
    value_fmt: object,
) -> list[str]:
    lines = [f"/* {title} */"]
    rows = []
    for entry in entries:
        comment = _flat(entry.note) if entry.note else entry.name
        rows.append((f"{prefix}{entry.name.upper()}", value_fmt(entry.value), comment))
    lines += _enum_block(name, rows)
    lines.append("")
    return lines


def _config_section(spec: Spec) -> list[str]:
    cfg = spec.config
    lines = [
        f"/* Config keys — protocol §7 ({len(cfg.keys)} x {cfg.value_type}), ROM bounds",
        " * from safety-v0.md §7 (inclusive). Violation action per key below. */",
    ]
    rows = []
    for key in cfg.keys:
        action = key.on_violation or cfg.default_on_violation
        rows.append(
            (
                f"ARLO_CFG_{_c_id(key.name)}",
                f"0x{key.key:04X}",
                f"{action} on violation",
            )
        )
    lines += _enum_block("arlo_cfg_key", rows)
    lines += [
        "",
        f"#define ARLO_CFG_SNAPSHOT_KEY 0x{cfg.snapshot_key:04X}U",
        f"#define ARLO_CFG_KEY_COUNT {_c_uint(len(cfg.keys))}",
        "",
        "/* One §7 config key with its frozen default and safety-v0 §7 ROM bounds. */",
        "typedef struct arlo_config_key {",
        "    uint16_t key;",
        "    float default_value;",
        "    float min_value;",
        "    float max_value;",
        "} arlo_config_key_t;",
        "",
        f"extern const arlo_config_key_t arlo_config_keys[{_c_uint(len(cfg.keys))}];",
        "",
    ]
    return lines


def _timings_section(spec: Spec) -> list[str]:
    lines = ["/* Timing constants — protocol §9 timing summary. */"]
    for key, value in spec.timings.items():
        ident = f"ARLO_TIMING_{key.upper()}"
        if isinstance(value, bool):
            lines.append(f"/* {key}: {value} */")
        elif isinstance(value, int):
            lines.append(f"#define {ident} {_c_uint(value)}")
        elif isinstance(value, float):
            lines.append(f"#define {ident} {_c_float(value)}")
        elif isinstance(value, list):
            if all(isinstance(v, (int, float)) for v in value):
                items = ", ".join(
                    _c_float(v) if isinstance(v, float) else _c_uint(int(v))
                    for v in value
                )
                lines.append(
                    f"extern const float arlo_timing_{key}[{len(value)}];"
                    f" /* {items} */"
                )
            else:
                lines.append(f"/* {key}: {', '.join(str(v) for v in value)} */")
        else:
            lines.append(f"/* {key}: {_flat(str(value))} */")
    lines.append("")
    return lines


def _frame_api() -> list[str]:
    return [
        "/* COBS encode src[0..src_len) into dst (§1.1). Returns the encoded",
        " * length, or 0 if dst_cap is too small. */",
        *_signature(
            "size_t arlo_cobs_encode",
            ["const uint8_t *src", "size_t src_len", "uint8_t *dst", "size_t dst_cap"],
            ");",
        ),
        "",
        "/* COBS decode src[0..src_len) into dst. Returns arlo_status. */",
        *_signature(
            "int arlo_cobs_decode",
            [
                "const uint8_t *src",
                "size_t src_len",
                "uint8_t *dst",
                "size_t dst_cap",
                "size_t *out_len",
            ],
            ");",
        ),
        "",
        "/* Encode one frame: COBS(msg_id | seq | body | crc16 LE) + 0x00",
        " * delimiter (§1.1/§1.2). Writes dst[0..*out_len); returns arlo_status. */",
        *_signature(
            "int arlo_frame_encode",
            [
                "uint8_t *dst",
                "size_t dst_cap",
                "size_t *out_len",
                "uint8_t msg_id",
                "uint8_t seq",
                "const uint8_t *body",
                "size_t body_len",
            ],
            ");",
        ),
        "",
        "/* Decode one delimited frame (src must end with the 0x00 delimiter).",
        " * Checks CRC, rejects unknown msg ids and truncated frames; copies",
        " * the body into body_out[0..body_cap). Returns arlo_status. */",
        *_signature(
            "int arlo_frame_decode",
            [
                "const uint8_t *src",
                "size_t src_len",
                "uint8_t *msg_id_out",
                "uint8_t *seq_out",
                "uint8_t *body_out",
                "size_t body_cap",
                "size_t *body_len_out",
            ],
            ");",
        ),
    ]


def render_codec_h(spec: Spec) -> str:
    """Render firmware/gen/arlobot_codec.h (deterministic)."""
    lines: list[str] = [BANNER_H]
    lines += _frame_constants(spec)
    lines += _crc_constants(spec)
    lines += _status_enum()
    lines += _messages_section(spec)
    lines += _enum_section(
        "NACK error codes — protocol §5.3.",
        "arlo_nack_code",
        "ARLO_NACK_",
        list(spec.error_codes),
        str,
    )
    lines += _enum_section(
        "HELLO_ACK caps bit masks — protocol §4.",
        "arlo_cap_bit",
        "ARLO_CAP_",
        list(spec.caps),
        lambda bit: f"0x{1 << bit:04X}",
    )
    lines += _enum_section(
        "STATUS.flags bit masks — protocol §5.1 (u16).",
        "arlo_status_flag",
        "ARLO_STATUS_",
        list(spec.status_flags),
        lambda bit: f"0x{1 << bit:04X}",
    )
    lines += _enum_section(
        "Mode values — protocol §5.2 (SET_MODE arg, STATUS.mode).",
        "arlo_mode",
        "ARLO_MODE_",
        list(spec.modes),
        str,
    )
    lines += _config_section(spec)
    lines += _timings_section(spec)
    lines += _frame_api()
    lines += [
        "",
        "#ifdef __cplusplus",
        "}",
        "#endif",
        "",
        "#endif /* ARLOBOT_CODEC_H */",
    ]
    return "\n".join(lines)


def _crc_definition(spec: Spec) -> list[str]:
    poly, init, xorout, _ = _crc_params(spec)
    table = _crc_table(poly)
    lines = [
        f"/* CRC-16/{spec.crc16['name']} byte table (poly 0x{poly:04X}, MSB-first). */",
        "static const uint16_t arlo_crc16_table[256] = {",
    ]
    for row in range(0, 256, 12):
        cells = ", ".join(f"0x{v:04X}" for v in table[row : row + 12])
        lines.append(f"    {cells},")
    lines += [
        "};",
        "",
        "uint16_t arlo_crc16_ccitt_false(const uint8_t *data, size_t len) {",
        f"    uint16_t crc = 0x{init:04X}U;",
        "    size_t i;",
        "    if (data == NULL) {",
        "        return 0;",
        "    }",
        "    for (i = 0; i < len; i++) {",
        "        uint8_t idx = (uint8_t)((crc >> 8) ^ data[i]);",
        "        crc = (uint16_t)((crc << 8) ^ arlo_crc16_table[idx]);",
        "    }",
        f"    return (uint16_t)(crc ^ 0x{xorout:04X}U);",
        "}",
        "",
    ]
    return lines


def _msg_known(spec: Spec) -> list[str]:
    lines = ["int arlo_msg_id_is_known(uint8_t msg_id) {", "    switch (msg_id) {"]
    for msg in spec.messages:
        lines.append(f"    case {_msg_ident(msg.name)}:")
    lines += [
        "        return 1;",
        "    default:",
        "        return 0;",
        "    }",
        "}",
        "",
    ]
    return lines


def _config_table(spec: Spec) -> list[str]:
    cfg = spec.config
    lines = [
        "/* §7 config keys with safety-v0 §7 ROM bounds (inclusive), spec order. */",
        f"const arlo_config_key_t arlo_config_keys[{_c_uint(len(cfg.keys))}] = {{",
    ]
    rows = []
    for entry in cfg.keys:
        meaning = _flat(entry.meaning) if entry.meaning else entry.name
        rows.append(
            (
                (
                    f"{{0x{entry.key:04X}, {_c_float(entry.default)}, "
                    f"{_c_float(entry.min)}, {_c_float(entry.max)}}},"
                ),
                f"{entry.name} — {meaning}",
            )
        )
    lines += _align_members(rows)
    lines += ["};", ""]
    return lines


def _timings_values(spec: Spec) -> list[str]:
    lines: list[str] = []
    for key, value in spec.timings.items():
        if isinstance(value, list) and all(isinstance(v, (int, float)) for v in value):
            items = ", ".join(
                _c_float(v) if isinstance(v, float) else _c_uint(int(v)) for v in value
            )
            lines += [
                f"const float arlo_timing_{key}[{len(value)}] = {{{items}}};",
                "",
            ]
    return lines


def _cobs_functions() -> list[str]:
    return [
        *_signature(
            "size_t arlo_cobs_encode",
            ["const uint8_t *src", "size_t src_len", "uint8_t *dst", "size_t dst_cap"],
            ") {",
        ),
        "    size_t read = 0;",
        "    size_t write = 1;",
        "    size_t code_idx = 0;",
        "    uint8_t code = 1;",
        "    if (src == NULL || dst == NULL) {",
        "        return 0;",
        "    }",
        "    while (read < src_len) {",
        "        if (src[read] == 0x00) {",
        "            dst[code_idx] = code;",
        "            code = 1;",
        "            if (write >= dst_cap) {",
        "                return 0;",
        "            }",
        "            code_idx = write++;",
        "        } else {",
        "            if (write >= dst_cap) {",
        "                return 0;",
        "            }",
        "            dst[write++] = src[read];",
        "            code++;",
        "            if (code == 0xFF) {",
        "                dst[code_idx] = code;",
        "                code = 1;",
        "                if (write >= dst_cap) {",
        "                    return 0;",
        "                }",
        "                code_idx = write++;",
        "            }",
        "        }",
        "        read++;",
        "    }",
        "    dst[code_idx] = code;",
        "    return write;",
        "}",
        "",
        *_signature(
            "int arlo_cobs_decode",
            [
                "const uint8_t *src",
                "size_t src_len",
                "uint8_t *dst",
                "size_t dst_cap",
                "size_t *out_len",
            ],
            ") {",
        ),
        "    size_t read = 0;",
        "    size_t write = 0;",
        "    if (src == NULL || dst == NULL || out_len == NULL) {",
        "        return ARLO_ERR_NULL;",
        "    }",
        "    if (src_len == 0) {",
        "        return ARLO_ERR_TRUNCATED;",
        "    }",
        "    while (read < src_len) {",
        "        uint8_t code = src[read++];",
        "        uint8_t i;",
        "        if (code == 0x00) {",
        "            return ARLO_ERR_BAD_COBS;",
        "        }",
        "        for (i = 1; i < code; i++) {",
        "            if (read >= src_len) {",
        "                return ARLO_ERR_TRUNCATED;",
        "            }",
        "            if (write >= dst_cap) {",
        "                return ARLO_ERR_NO_SPACE;",
        "            }",
        "            dst[write++] = src[read++];",
        "        }",
        "        if (code != 0xFF && read < src_len) {",
        "            /* implicit zero between groups (never after the last) */",
        "            if (write >= dst_cap) {",
        "                return ARLO_ERR_NO_SPACE;",
        "            }",
        "            dst[write++] = 0x00;",
        "        }",
        "    }",
        "    *out_len = write;",
        "    return ARLO_OK;",
        "}",
        "",
    ]


def _frame_functions(spec: Spec) -> list[str]:
    max_payload = int(spec.frame["max_payload_bytes"])
    return [
        *_signature(
            "int arlo_frame_encode",
            [
                "uint8_t *dst",
                "size_t dst_cap",
                "size_t *out_len",
                "uint8_t msg_id",
                "uint8_t seq",
                "const uint8_t *body",
                "size_t body_len",
            ],
            ") {",
        ),
        f"    uint8_t raw[{_c_uint(max_payload)}];",
        "    size_t i;",
        "    size_t n;",
        "    size_t enc_len;",
        "    uint16_t crc;",
        "    if (dst == NULL || out_len == NULL || (body == NULL && body_len != 0)) {",
        "        return ARLO_ERR_NULL;",
        "    }",
        "    if (body_len > ARLO_FRAME_MAX_BODY_BYTES) {",
        "        return ARLO_ERR_TOO_LONG;",
        "    }",
        "    if (dst_cap < 2) {",
        "        return ARLO_ERR_NO_SPACE;",
        "    }",
        "    n = 2 + body_len + 2; /* msg_id | seq | body | crc16 (§1.2) */",
        "    raw[0] = msg_id;",
        "    raw[1] = seq;",
        "    for (i = 0; i < body_len; i++) {",
        "        raw[2 + i] = body[i];",
        "    }",
        "    crc = arlo_crc16_ccitt_false(raw, 2 + body_len);",
        "    raw[n - 2] = (uint8_t)(crc & 0xFF);",
        "    raw[n - 1] = (uint8_t)(crc >> 8);",
        "    enc_len = arlo_cobs_encode(raw, n, dst, dst_cap - 1);",
        "    if (enc_len == 0) {",
        "        return ARLO_ERR_NO_SPACE;",
        "    }",
        "    dst[enc_len] = ARLO_FRAME_DELIMITER;",
        "    *out_len = enc_len + 1;",
        "    return ARLO_OK;",
        "}",
        "",
        *_signature(
            "int arlo_frame_decode",
            [
                "const uint8_t *src",
                "size_t src_len",
                "uint8_t *msg_id_out",
                "uint8_t *seq_out",
                "uint8_t *body_out",
                "size_t body_cap",
                "size_t *body_len_out",
            ],
            ") {",
        ),
        f"    uint8_t raw[{_c_uint(max_payload)}];",
        "    size_t raw_len = 0;",
        "    size_t body_len;",
        "    size_t i;",
        "    uint16_t crc;",
        "    uint16_t wire;",
        "    int rc;",
        "    if (src == NULL || msg_id_out == NULL || seq_out == NULL || body_out == NULL ||",
        "        body_len_out == NULL) {",
        "        return ARLO_ERR_NULL;",
        "    }",
        "    if (src_len == 0 || src[src_len - 1] != ARLO_FRAME_DELIMITER) {",
        "        return ARLO_ERR_NO_DELIMITER;",
        "    }",
        "    rc = arlo_cobs_decode(src, src_len - 1, raw, sizeof raw, &raw_len);",
        "    if (rc != ARLO_OK) {",
        "        return rc;",
        "    }",
        "    if (raw_len < 4) {",
        "        return ARLO_ERR_TRUNCATED;",
        "    }",
        "    crc = arlo_crc16_ccitt_false(raw, raw_len - 2);",
        "    wire = (uint16_t)(raw[raw_len - 2] | ((uint16_t)raw[raw_len - 1] << 8));",
        "    if (crc != wire) {",
        "        return ARLO_ERR_BAD_CRC;",
        "    }",
        "    if (!arlo_msg_id_is_known(raw[0])) {",
        "        return ARLO_ERR_UNKNOWN_MSG;",
        "    }",
        "    body_len = raw_len - 4;",
        "    if (body_len > body_cap) {",
        "        return ARLO_ERR_NO_SPACE;",
        "    }",
        "    for (i = 0; i < body_len; i++) {",
        "        body_out[i] = raw[2 + i];",
        "    }",
        "    *msg_id_out = raw[0];",
        "    *seq_out = raw[1];",
        "    *body_len_out = body_len;",
        "    return ARLO_OK;",
        "}",
    ]


def render_codec_c(spec: Spec) -> str:
    """Render firmware/gen/arlobot_codec.c (deterministic)."""
    lines: list[str] = [BANNER_C]
    lines += _crc_definition(spec)
    lines += _msg_known(spec)
    lines += _config_table(spec)
    lines += _timings_values(spec)
    lines += _cobs_functions()
    lines += _frame_functions(spec)
    return "\n".join(lines)
