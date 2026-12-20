"""render_design.py — render protocol/DESIGN.md from the spec model.

The rendered reference covers the message map, config keys, NACK error
codes, HELLO_ACK caps bits, STATUS flags, mode values, frame/envelope/CRC
constants, and timing constants — everything a human needs from the frozen
protocol, generated from spec.yaml so it cannot drift (ADR-0010 R7).

Determinism: sections and rows follow spec-file order (YAML preserves it),
no timestamps or host-dependent values appear, and number formatting is
pinned here. Dependencies: stdlib only.
"""

from __future__ import annotations

from .spec import EnumEntry, Field, Message, Spec

# §4 message-class names, keyed by the high nibble of the message id.
CLASS_NAMES = {
    0x0: "System",
    0x1: "Control",
    0x2: "Telemetry",
    0x3: "Calibration",
    0x4: "Config",
    0x5: "Fault",
}

# frame: spec key -> table label (protocol §1). Unlisted keys append after.
FRAME_LABELS = [
    ("delimiter", "Framing delimiter"),
    ("encoding", "Encoding"),
    ("max_payload_bytes", "Max payload (post-CRC, pre-COBS)"),
    ("byte_order", "Byte order"),
    ("float_format", "Float format"),
    ("transports", "Transports"),
    ("nominal_baud", "Nominal baud"),
    ("flow_control", "Flow control"),
    ("mcu_tx_policy", "MCU TX policy"),
]
FRAME_HEX_KEYS = {"delimiter"}

CRC_LABELS = [
    ("name", "Name"),
    ("width", "Width"),
    ("poly", "Poly"),
    ("poly_description", "Poly description"),
    ("init", "Init"),
    ("refin", "RefIn"),
    ("refout", "RefOut"),
    ("xorout", "XorOut"),
    ("wire_storage", "Wire storage"),
]
CRC_HEX_KEYS = {"poly", "init", "xorout"}

INT_WIDTH = {"u8": 2, "u16": 4, "u32": 8}


def _fmt(value: object) -> str:
    """Pin scalar formatting: YAML bools lowercase, floats via repr."""
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, float):
        return repr(value)
    if isinstance(value, list):
        return ", ".join(_fmt(item) for item in value)
    return str(value)


def _hex(value: int, width: int) -> str:
    return f"0x{value:0{width}X}"


def _cell(text: object) -> str:
    """One markdown table cell: flat, pipe-escaped."""
    flat = " ".join(str(text).split())
    return flat.replace("|", "\\|") or "—"


def _field_str(field: Field) -> str:
    text = f"{field.name}:{field.type}"
    if field.array:
        text += f"[{field.array}]"
    if field.value is not None:
        text += f"={_hex(int(field.value), INT_WIDTH.get(field.type, 8))}"
    return f"`{text}`"


def _fields_cell(msg: Message) -> str:
    if not msg.fields:
        return "—"
    return ", ".join(_field_str(f) for f in msg.fields)


def _table(header: list[str], rows: list[list[str]]) -> list[str]:
    lines = [
        "| " + " | ".join(header) + " |",
        "|" + "|".join(["---"] * len(header)) + "|",
    ]
    lines += ["| " + " | ".join(row) + " |" for row in rows]
    return lines


def _header(spec: Spec) -> list[str]:
    counts = (
        f"Source: `{spec.source.name}` · {len(spec.messages)} messages · "
        f"{len(spec.config.keys)} config keys · {len(spec.error_codes)} error "
        f"codes · {len(spec.status_flags)} STATUS flags"
    )
    return [
        "# ArloBot Core Protocol — Generated Reference",
        "",
        "<!-- GENERATED FILE — DO NOT EDIT. -->",
        "",
        "> Generated from [`protocol/spec.yaml`](spec.yaml) via",
        "> `python -m arlobot_codegen` (repo-plan-v0 §4). Regenerated in full",
        "> after every spec edit; hand edits are overwritten and fail the",
        "> regen-diff gate (ADR-0010). The frozen authority for every value is",
        "> [`docs/specs/arlobot-protocol-v0.md`](../docs/specs/arlobot-protocol-v0.md)",
        "> and [`docs/specs/safety-v0.md`](../docs/specs/safety-v0.md);",
        "> spec.yaml is their re-expression.",
        "",
        counts,
        "",
    ]


def _frame_section(spec: Spec) -> list[str]:
    lines = ["## 1. Frame & envelope (protocol §1)", ""]
    rows = []
    for key, label in FRAME_LABELS:
        if key not in spec.frame:
            continue
        value = spec.frame[key]
        if key in FRAME_HEX_KEYS:
            value = _hex(int(value), 2)
        rows.append([label, _cell(_fmt(value))])
    listed = {key for key, _ in FRAME_LABELS}
    for key, value in spec.frame.items():
        if key not in listed:
            rows.append([key, _cell(_fmt(value))])
    lines += _table(["Property", "Value"], rows)
    lines += ["", "Envelope layout (pre-COBS payload, wire order, §1.2):", ""]
    rows = [
        [
            str(i),
            _cell(entry.get("name")),
            _cell(entry.get("type")),
            _cell(entry.get("note", "")),
        ]
        for i, entry in enumerate(spec.envelope["layout"])
    ]
    lines += _table(["#", "Field", "Type", "Note"], rows)
    extra = [(k, v) for k, v in spec.envelope.items() if k != "layout"]
    lines += [""] + _table(
        ["Envelope property", "Value"], [[_cell(k), _cell(_fmt(v))] for k, v in extra]
    )
    lines += ["", "CRC-16 (§1.4, pinned by amendment v0.3):", ""]
    rows = []
    for key, label in CRC_LABELS:
        if key not in spec.crc16:
            continue
        value = spec.crc16[key]
        if key in CRC_HEX_KEYS:
            value = _hex(int(value), 4)
        rows.append([label, _cell(_fmt(value))])
    kat = spec.crc16["known_answer_test"]
    rows.append(
        [
            "Known-answer test",
            _cell(f'input "{_fmt(kat["input"])}" → {_hex(int(kat["expected"]), 4)}'),
        ]
    )
    nots = spec.crc16.get("explicitly_not")
    if nots:
        rows.append(["Explicitly not", _cell("; ".join(str(n) for n in nots))])
    lines += _table(["Parameter", "Value"], rows)
    lines.append("")
    return lines


def _messages_section(spec: Spec) -> list[str]:
    lines = [
        "## 2. Message map (protocol §4)",
        "",
        "Legend — dir: `H` host→MCU, `M` MCU→host, `both` bidirectional.",
        "`Acked` = requires ACK/NACK (§3.4). Payload cells are `name:type`",
        "(`[n]` = array length, `=0x…` = fixed magic value).",
        "",
    ]
    classes: dict[int, list[Message]] = {}
    for msg in spec.messages:
        classes.setdefault(msg.id >> 4, []).append(msg)
    for nibble in sorted(classes):
        title = CLASS_NAMES.get(nibble, "unclassified")
        lines += [f"### Class 0x{nibble:X} — {title}", ""]
        rows = [
            [
                _hex(msg.id, 2),
                msg.name,
                msg.dir,
                "yes" if msg.acked else "no",
                _fields_cell(msg),
            ]
            for msg in classes[nibble]
        ]
        lines += _table(["ID", "Name", "Dir", "Acked", "Payload fields"], rows)
        notes = [m for m in classes[nibble] if m.note]
        if notes:
            lines.append("")
            for msg in notes:
                lines.append(f"- `0x{msg.id:02X} {msg.name}` — {_cell(msg.note)}")
        lines.append("")
    return lines


def _enum_section(
    title: str,
    value_head: str,
    entries: list[EnumEntry],
    hex_value: bool,
    width: int,
    with_note: bool,
) -> list[str]:
    header = [value_head, "Name"] + (["Note"] if with_note else [])
    rows = []
    for entry in entries:
        value = _hex(entry.value, width) if hex_value else str(entry.value)
        row = [value, entry.name]
        if with_note:
            row.append(_cell(entry.note or ""))
        rows.append(row)
    return [title, ""] + _table(header, rows) + [""]


def _config_section(spec: Spec, number: int) -> list[str]:
    cfg = spec.config
    intro = (
        f"All values are `{cfg.value_type}` over a {cfg.key_width_bits}-bit "
        f"key space; snapshot sentinel `0x{cfg.snapshot_key:04X}`. Out-of-range "
        f"or unknown keys → NACK({cfg.default_on_violation}) unless noted."
    )
    lines = [
        f"## {number}. Config keys (protocol §7, safety-v0 §7 bounds)",
        "",
        intro,
        "",
    ]
    rows = []
    for entry in cfg.keys:
        action = entry.on_violation or cfg.default_on_violation
        rows.append(
            [
                _hex(entry.key, 4),
                entry.name,
                _fmt(entry.default),
                _fmt(entry.min),
                _fmt(entry.max),
                action,
                _cell(entry.meaning or ""),
            ]
        )
    lines += _table(
        ["Key", "Name", "Default", "Min", "Max", "On violation", "Meaning"], rows
    )
    lines.append("")
    return lines


def _timings_section(spec: Spec, number: int) -> list[str]:
    lines = [f"## {number}. Timing constants (protocol §9)", ""]
    rows = [[f"`{key}`", _cell(_fmt(value))] for key, value in spec.timings.items()]
    lines += _table(["Constant", "Value"], rows)
    lines.append("")
    return lines


def render_design_md(spec: Spec) -> str:
    """Render the full protocol/DESIGN.md document (deterministic)."""
    lines: list[str] = []
    lines += _header(spec)
    lines += _frame_section(spec)
    lines += _messages_section(spec)
    lines += _enum_section(
        "## 3. NACK error codes (protocol §5.3)",
        "Code",
        list(spec.error_codes),
        False,
        0,
        True,
    )
    lines += _enum_section(
        "## 4. HELLO_ACK caps bits (protocol §4)",
        "Bit",
        list(spec.caps),
        False,
        0,
        True,
    )
    lines += _enum_section(
        "## 5. STATUS flags (protocol §5.1, u16)",
        "Bit",
        list(spec.status_flags),
        False,
        0,
        True,
    )
    lines += _enum_section(
        "## 6. Mode values (protocol §5.2)", "Value", list(spec.modes), False, 0, True
    )
    lines += _config_section(spec, number=7)
    lines += _timings_section(spec, number=8)
    return "\n".join(lines)
