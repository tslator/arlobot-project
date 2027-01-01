"""spec.py — load and validate protocol/spec.yaml into an in-memory model.

The model is the single input for every renderer/emitter in this package
(repo-plan-v0 §4). Validation enforces the structural contract of the spec
plus the completeness expectations protocol/codegen/audit_spec.py checks
against the frozen docs: all sections present, every config key carries a
default + ROM min/max, the safety-v0 §5 anchors (error code 11 FW_FAULT,
STATUS bit 9 fw_fault), the §9 timing keys, and the §1.4 CRC-16 conformance
gate (the spec's own crc16 parameters must reproduce its known-answer test).
The doc-vs-spec audit itself stays in audit_spec.py; this module never reads
the frozen docs.

Dependencies: stdlib + PyYAML only (repo-plan-v0 D3).
"""

from __future__ import annotations

import re
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import yaml

# Field element types used by message payloads (§1 byte order, §5.1, §6).
KNOWN_FIELD_TYPES = frozenset({"u8", "u16", "u32", "i16", "i32", "f32", "char"})

# §9 timing keys audit_spec.TIMING_MAP grounds against the frozen doc.
REQUIRED_TIMING_KEYS = (
    "ack_expected_ms",
    "ack_expected_slow_ms",
    "ack_slow_messages",
    "command_retries",
    "raw_watchdog_ms",
    "pid_cmd_timeout_s",
    "decoder_byte_gap_flush_ms",
    "host_link_loss_ms",
    "reconnect_backoff_s",
    "reconnect_backoff_cap_s",
    "telemetry_t_ms",
)

MSG_NAME_RE = re.compile(r"^[A-Z][A-Z0-9_]*$")
CFG_NAME_RE = re.compile(r"^[a-z][a-z0-9_.]*$")


class SpecError(Exception):
    """spec.yaml is missing, malformed, or incomplete."""


@dataclass(frozen=True)
class Field:
    """One payload field of a message (§5.1/§6 field row)."""

    name: str
    type: str
    array: int | None = None
    value: int | None = None
    note: str | None = None


@dataclass(frozen=True)
class Message:
    """One §4 message-map entry with its payload field list."""

    id: int
    name: str
    dir: str
    acked: bool
    note: str | None
    fields: tuple[Field, ...]


@dataclass(frozen=True)
class EnumEntry:
    """One enum member: NACK code, caps bit, STATUS flag, or mode value."""

    value: int
    name: str
    note: str | None = None


@dataclass(frozen=True)
class ConfigKey:
    """One §7 config key with default and safety-v0 §7 ROM bounds."""

    key: int
    name: str
    default: int | float
    min: int | float
    max: int | float
    on_violation: str | None
    meaning: str | None


@dataclass(frozen=True)
class Config:
    """The §7 config-key table."""

    value_type: str
    key_width_bits: int
    snapshot_key: int
    default_on_violation: str
    keys: tuple[ConfigKey, ...]


@dataclass(frozen=True)
class Spec:
    """Validated in-memory model of protocol/spec.yaml."""

    source: Path
    frame: dict[str, Any]
    envelope: dict[str, Any]
    crc16: dict[str, Any]
    messages: tuple[Message, ...]
    error_codes: tuple[EnumEntry, ...]
    caps: tuple[EnumEntry, ...]
    status_flags: tuple[EnumEntry, ...]
    modes: tuple[EnumEntry, ...]
    config: Config
    timings: dict[str, Any]


def _require(cond: bool, msg: str) -> None:
    if not cond:
        raise SpecError(msg)


def _mapping(value: Any, what: str) -> dict[str, Any]:
    _require(
        isinstance(value, dict),
        f"{what}: expected a mapping, got {type(value).__name__}",
    )
    return value


def _sequence(value: Any, what: str) -> list[Any]:
    _require(
        isinstance(value, list), f"{what}: expected a list, got {type(value).__name__}"
    )
    return value


def _has(entry: dict[str, Any], key: str, what: str) -> Any:
    _require(key in entry, f"{what}: missing required key {key!r}")
    return entry[key]


def _int_in(value: Any, lo: int, hi: int, what: str) -> int:
    _require(
        isinstance(value, int) and not isinstance(value, bool),
        f"{what}: expected an integer, got {value!r}",
    )
    _require(lo <= value <= hi, f"{what}: {value} outside [{lo}, {hi}]")
    return value


def _num(value: Any, what: str) -> Any:
    """Validate a YAML number, preserving int-vs-float for rendering."""
    _require(
        isinstance(value, (int, float)) and not isinstance(value, bool),
        f"{what}: expected a number, got {value!r}",
    )
    return value


def _flat(text: str) -> str:
    """Collapse folded YAML note text onto one line for table cells."""
    return " ".join(text.split())


def _crc_int(value: Any, what: str) -> int:
    """Parse a CRC parameter as int; YAML hex scalars arrive as int already."""
    if isinstance(value, bool):
        raise SpecError(f"{what}: expected an integer, got {value!r}")
    if isinstance(value, int):
        return value
    if isinstance(value, str):
        try:
            return int(value, 0)
        except ValueError as exc:
            raise SpecError(f"{what}: not an integer: {value!r}") from exc
    raise SpecError(f"{what}: expected an integer, got {value!r}")


def _reflect_bits(value: int, width: int) -> int:
    """Reverse the low `width` bits of `value` (CRC reflect input/output)."""
    out = 0
    for i in range(width):
        if value & (1 << i):
            out |= 1 << (width - 1 - i)
    return out


def crc16_reference(
    width: int,
    poly: int,
    init: int,
    refin: bool,
    refout: bool,
    xorout: int,
    data: bytes,
) -> int:
    """Independent bitwise CRC reference for the §1.4 KAT conformance gate.

    Deliberately NOT the table-driven form the codec renderers emit: the
    point of the KAT check is to validate the spec parameters themselves,
    so the verifier shares no code path with the generated codecs.
    """
    mask = (1 << width) - 1
    crc = init & mask
    for byte in data:
        if refin:
            byte = _reflect_bits(byte, 8)
        crc ^= byte << (width - 8)
        for _ in range(8):
            if crc & (1 << (width - 1)):
                crc = (crc << 1) ^ poly
            else:
                crc <<= 1
            crc &= mask
    if refout:
        crc = _reflect_bits(crc, width)
    return (crc ^ xorout) & mask


def _check_crc_kat(crc16: dict[str, Any]) -> None:
    """§1.4 conformance gate: the spec's own parameters must satisfy its KAT.

    Without this, a typo such as init: 0x0000 propagates self-consistently
    into every renderer and golden vector, and the regen-diff and codec
    self-check gates stay green (bead arlobot-24h1).
    """
    kat = _mapping(crc16["known_answer_test"], "crc16.known_answer_test")
    _require(
        "input" in kat and "expected" in kat,
        "crc16.known_answer_test: need input+expected",
    )
    raw_input = kat["input"]
    data = (
        raw_input.encode("ascii")
        if isinstance(raw_input, str)
        else bytes(bytearray(raw_input))
    )
    params = {
        "width": _crc_int(crc16["width"], "crc16.width"),
        "poly": _crc_int(crc16["poly"], "crc16.poly"),
        "init": _crc_int(crc16["init"], "crc16.init"),
        "refin": bool(crc16["refin"]),
        "refout": bool(crc16["refout"]),
        "xorout": _crc_int(crc16["xorout"], "crc16.xorout"),
    }
    computed = crc16_reference(data=data, **params)
    expected = _crc_int(kat["expected"], "crc16.known_answer_test.expected")
    _require(
        computed == expected,
        "crc16.known_answer_test: spec parameters (poly "
        f"0x{params['poly']:04X}, init 0x{params['init']:04X}, refin "
        f"{str(params['refin']).lower()}, refout {str(params['refout']).lower()}, "
        f"xorout 0x{params['xorout']:04X}) compute 0x{computed:04X} over "
        f"{raw_input!r}, but the spec expects 0x{expected:04X} "
        "(protocol §1.4 conformance gate)",
    )


def _load_fields(raw: Any, what: str) -> tuple[Field, ...]:
    out: list[Field] = []
    seen: set[str] = set()
    for i, item in enumerate(_sequence(raw, f"{what}.fields")):
        entry = _mapping(item, f"{what}.fields[{i}]")
        name = str(_has(entry, "name", f"{what}.fields[{i}]"))
        ftype = str(_has(entry, "type", f"{what}.fields[{i}]"))
        _require(name not in seen, f"{what}.fields[{i}]: duplicate field {name!r}")
        seen.add(name)
        _require(ftype in KNOWN_FIELD_TYPES, f"{what}.{name}: unknown type {ftype!r}")
        array = entry.get("array")
        if array is not None:
            array = _int_in(array, 1, 65535, f"{what}.{name}.array")
        value = entry.get("value")
        if value is not None and isinstance(value, int):
            value = int(value)
        out.append(
            Field(
                name=name,
                type=ftype,
                array=array,
                value=value,
                note=entry.get("note"),
            )
        )
    return tuple(out)


def _load_messages(raw: Any) -> tuple[Message, ...]:
    out: list[Message] = []
    ids: dict[int, str] = {}
    names: dict[str, int] = {}
    entries = _sequence(raw, "messages")
    _require(entries, "messages: empty message list")
    for i, item in enumerate(entries):
        what = f"messages[{i}]"
        entry = _mapping(item, what)
        mid = _int_in(_has(entry, "id", what), 0, 0xFF, f"{what}.id")
        name = str(_has(entry, "name", what))
        _require(MSG_NAME_RE.match(name), f"{what}.name: {name!r} is not UPPER_SNAKE")
        if mid in ids:
            raise SpecError(
                f"{what}: message id 0x{mid:02X} already used by {ids[mid]}"
            )
        _require(name not in names, f"{what}: duplicate message name {name!r}")
        ids[mid] = name
        names[name] = mid
        direction = str(_has(entry, "dir", what))
        _require(
            direction in ("H", "M", "both"),
            f"{what}.dir: {direction!r} not in H/M/both",
        )
        acked = _has(entry, "acked", what)
        _require(isinstance(acked, bool), f"{what}.acked: expected true/false")
        out.append(
            Message(
                id=mid,
                name=name,
                dir=direction,
                acked=acked,
                note=entry.get("note"),
                fields=_load_fields(entry.get("fields", []), what),
            )
        )
    return tuple(out)


def _load_enum(raw: Any, section: str, value_key: str) -> tuple[EnumEntry, ...]:
    out: list[EnumEntry] = []
    seen: set[int] = set()
    entries = _sequence(raw, f"enums.{section}")
    _require(entries, f"enums.{section}: empty enum")
    for i, item in enumerate(entries):
        what = f"enums.{section}[{i}]"
        entry = _mapping(item, what)
        value = _int_in(_has(entry, value_key, what), 0, 0xFFFF, what)
        _require(value not in seen, f"{what}: duplicate {value_key} {value}")
        seen.add(value)
        out.append(
            EnumEntry(
                value=value, name=str(_has(entry, "name", what)), note=entry.get("note")
            )
        )
    return tuple(out)


def _load_config(raw: Any) -> Config:
    cfg = _mapping(raw, "config")
    keys_raw = _sequence(_has(cfg, "keys", "config"), "config.keys")
    _require(keys_raw, "config.keys: empty key list")
    keys: list[ConfigKey] = []
    seen_keys: set[int] = set()
    seen_names: set[str] = set()
    for i, item in enumerate(keys_raw):
        what = f"config.keys[{i}]"
        entry = _mapping(item, what)
        key = _int_in(_has(entry, "key", what), 0, 0xFFFF, f"{what}.key")
        name = str(_has(entry, "name", what))
        _require(CFG_NAME_RE.match(name), f"{what}.name: {name!r} is not lower.dotted")
        _require(key not in seen_keys, f"{what}: duplicate config key 0x{key:04X}")
        _require(name not in seen_names, f"{what}: duplicate config key name {name!r}")
        seen_keys.add(key)
        seen_names.add(name)
        # safety-v0 §7: every key carries default + inclusive ROM bounds.
        default = _num(_has(entry, "default", what), f"{what}.default")
        lo = _num(_has(entry, "min", what), f"{what}.min")
        hi = _num(_has(entry, "max", what), f"{what}.max")
        _require(
            float(lo) <= float(default) <= float(hi),
            f"{what} {name}: default {default} outside [{lo}, {hi}]",
        )
        keys.append(
            ConfigKey(
                key=key,
                name=name,
                default=default,
                min=lo,
                max=hi,
                on_violation=entry.get("on_violation"),
                meaning=entry.get("meaning"),
            )
        )
    return Config(
        value_type=str(_has(cfg, "value_type", "config")),
        key_width_bits=_int_in(_has(cfg, "key_width_bits", "config"), 1, 64, "config"),
        snapshot_key=_int_in(_has(cfg, "snapshot_key", "config"), 0, 0xFFFF, "config"),
        default_on_violation=str(_has(cfg, "default_on_violation", "config")),
        keys=tuple(keys),
    )


def _check_completeness(
    spec_dict: dict[str, Any],
    messages: tuple[Message, ...],
    error_codes: tuple[EnumEntry, ...],
    status_flags: tuple[EnumEntry, ...],
    timings: dict[str, Any],
) -> None:
    """Completeness anchors audit_spec.py grounds in the frozen docs."""
    errs = {e.value: e.name for e in error_codes}
    _require(
        errs.get(11) == "FW_FAULT",
        "enums.nack_error_code: safety-v0 §5 anchor missing — code 11 must be FW_FAULT",
    )
    flags = {f.value: f.name for f in status_flags}
    _require(
        flags.get(9) == "fw_fault",
        "enums.status_flags: safety-v0 §5 anchor missing — bit 9 must be fw_fault",
    )
    for key in REQUIRED_TIMING_KEYS:
        _require(key in timings, f"timings.{key}: missing (protocol §9 timing summary)")
    # §1/§1.2/§1.4 constants the codec emitters (P2b) will consume.
    for key in (
        "delimiter",
        "encoding",
        "max_payload_bytes",
        "byte_order",
        "float_format",
    ):
        _require(key in spec_dict["frame"], f"frame.{key}: missing (protocol §1)")
    _require(
        _sequence(spec_dict["envelope"].get("layout"), "envelope.layout"),
        "envelope.layout: empty (protocol §1.2)",
    )
    for key in (
        "name",
        "width",
        "poly",
        "init",
        "refin",
        "refout",
        "xorout",
        "known_answer_test",
    ):
        _require(key in spec_dict["crc16"], f"crc16.{key}: missing (protocol §1.4)")
    _check_crc_kat(spec_dict["crc16"])
    # Every message must declare its payload (possibly empty, §4 "—").
    for msg in messages:
        _require(
            isinstance(msg.fields, tuple), f"message 0x{msg.id:02X}: fields missing"
        )


def load_spec(path: Path) -> Spec:
    """Parse and validate spec.yaml; raises SpecError with a named diff."""
    try:
        text = path.read_text(encoding="utf-8")
    except FileNotFoundError as exc:
        raise SpecError(f"spec file not found: {path}") from exc
    try:
        raw = yaml.safe_load(text)
    except yaml.YAMLError as exc:
        raise SpecError(f"{path}: YAML parse error: {exc}") from exc
    doc = _mapping(raw, "spec.yaml")
    for section in (
        "frame",
        "envelope",
        "crc16",
        "messages",
        "enums",
        "config",
        "timings",
    ):
        _require(section in doc, f"spec.yaml: missing required section {section!r}")
    frame = _mapping(doc["frame"], "frame")
    envelope = _mapping(doc["envelope"], "envelope")
    crc16 = _mapping(doc["crc16"], "crc16")
    enums = _mapping(doc["enums"], "enums")
    timings = _mapping(doc["timings"], "timings")
    for section in ("nack_error_code", "caps", "status_flags", "mode"):
        _require(section in enums, f"enums: missing required enum {section!r}")
    messages = _load_messages(doc["messages"])
    error_codes = _load_enum(enums["nack_error_code"], "nack_error_code", "code")
    caps = _load_enum(enums["caps"], "caps", "bit")
    status_flags = _load_enum(enums["status_flags"], "status_flags", "bit")
    modes = _load_enum(enums["mode"], "mode", "value")
    config = _load_config(doc["config"])
    _check_completeness(doc, messages, error_codes, status_flags, timings)
    return Spec(
        source=path,
        frame=frame,
        envelope=envelope,
        crc16=crc16,
        messages=messages,
        error_codes=error_codes,
        caps=caps,
        status_flags=status_flags,
        modes=modes,
        config=config,
        timings=timings,
    )
