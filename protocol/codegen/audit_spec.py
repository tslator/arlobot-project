#!/usr/bin/env python3
"""audit_spec.py — spec.yaml completeness audit (bead workspace-vbx.2.3).

Parses the frozen design docs as the authority and exits nonzero with a
named diff if protocol/spec.yaml is missing (or contradicts) any of:

  * arlobot-protocol-v0.md §1.4 CRC-16 parameters and known-answer test,
  * arlobot-protocol-v0.md §4 message IDs (names checked too),
  * arlobot-protocol-v0.md §5.3 NACK error codes,
  * arlobot-protocol-v0.md §7 config keys (key ids + defaults checked),
  * arlobot-protocol-v0.md §9 timing-summary entries (values grounded
    against the doc text),
  * safety-v0.md §7 ROM bounds: every spec config key carries min/max,
    every numeric bounds-table row matches a spec key with equal values,
  * safety-v0.md §5 FW_FAULT surface: error code 11, STATUS bit9
    `fw_fault`, and the §5.1 0x5x-class messages present in spec.

Dependencies: stdlib + PyYAML only (repo-plan-v0 D3). The full codegen
regen-diff checker lands in a later bead (vbx.3); this script is the
spec-vs-docs audit wired into tools/ci.sh step 1.

Usage (from anywhere):
    .venv/bin/python protocol/codegen/audit_spec.py [--spec PATH]
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

import yaml

REPO_ROOT = Path(__file__).resolve().parents[2]
PROTOCOL_DOC = REPO_ROOT / "docs/specs/arlobot-protocol-v0.md"
SAFETY_DOC = REPO_ROOT / "docs/specs/safety-v0.md"
DEFAULT_SPEC = REPO_ROOT / "protocol/spec.yaml"

# Table-row patterns from the frozen markdown docs (MULTILINE: `^` per line).
MSG_ROW = re.compile(
    r"^\|\s*(0x[0-9A-Fa-f]{2})\s*\|\s*`([A-Z0-9_]+)`\s*\|", re.MULTILINE
)
ERR_ROW = re.compile(r"^\|\s*(\d+)\s*\|\s*`([A-Z_]+)`", re.MULTILINE)
CFG_ROW = re.compile(
    r"^\|\s*(0x[0-9A-Fa-f]{4})\s*\|\s*`([a-z_.]+)`\s*\|\s*([0-9.]+)\s*\|", re.MULTILINE
)
BOUND_ROW = re.compile(r"`([a-z_*]+(?:\.[a-z_*]+)*)\s*\[([0-9.]+),\s*([0-9.]+)\]`")
NUM = re.compile(r"\d+(?:\.\d+)?")
FW_FAULT_CODE_RE = re.compile(r"error code \*\*(\d+)\*\*")
FW_FAULT_BIT_RE = re.compile(r"STATUS\.flags bit(\d+)")

# §1.4 CRC parameter table rows and the KAT value ("must equal **0x29B1**").
CRC_PARAM_ROW = re.compile(
    r"^\|\s*(width|poly|init|refin|refout|xorout)\s*\|\s*([^|]+?)\s*\|", re.MULTILINE
)
CRC_KAT_VALUE_RE = re.compile(r"\*\*must equal\s*(0x[0-9A-Fa-f]{4})\*\*")
CRC_KAT_INPUT = "123456789"
CRC_PARAMS = ("width", "poly", "init", "refin", "refout", "xorout")

# §9 timing-summary row label prefix -> required spec.yaml `timings` keys.
# An unmapped §9 row fails the audit: the docs gained a timing this script
# has not been taught about, and spec.yaml coverage must be extended.
TIMING_MAP = [
    ("ack expected", ("ack_expected_ms", "ack_expected_slow_ms", "ack_slow_messages")),
    ("command retries", ("command_retries",)),
    ("raw watchdog", ("raw_watchdog_ms",)),
    ("pid cmd timeout", ("pid_cmd_timeout_s",)),
    ("decoder byte-gap flush", ("decoder_byte_gap_flush_ms",)),
    ("host link-loss", ("host_link_loss_ms",)),
    ("transport reconnect backoff", ("reconnect_backoff_s", "reconnect_backoff_cap_s")),
    ("telemetry t_ms", ("telemetry_t_ms",)),
]


def section(text: str, start: str, stops: tuple[str, ...]) -> str:
    """Slice a markdown section: `start` heading line up to the next stop."""
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.startswith(start):
            body = []
            for nxt in lines[i + 1 :]:
                if any(nxt.startswith(p) for p in stops):
                    break
                body.append(nxt)
            return "\n".join(body)
    sys.exit(f"AUDIT FAIL: heading {start!r} not found in frozen doc")


def msg_rows(text: str) -> list[tuple[int, str]]:
    """(id, name) pairs from §4-style message tables."""
    return [(int(m.group(1), 16), m.group(2)) for m in MSG_ROW.finditer(text)]


def timing_rows(text: str) -> list[tuple[str, str]]:
    """(label, value-cell) pairs from the §9 timing-summary table."""
    rows = []
    for line in text.splitlines():
        line = line.strip()
        if not (line.startswith("|") and line.endswith("|")):
            continue
        cells = [c.strip() for c in line.strip("|").split("|")]
        if len(cells) < 2 or cells[0] in ("Event",) or set(cells[0]) == {"-"}:
            continue
        rows.append((cells[0].replace("`", "").lower(), cells[1]))
    return rows


def match_bound_pattern(name: str, patterns: dict[str, tuple[float, float]]):
    """Match a config key against a safety §7 bound pattern (glob on '*')."""
    if name in patterns:
        return name
    for pat in patterns:
        if pat.endswith("*") and name.startswith(pat[:-1]):
            return pat
    return None


def check_messages(doc_msgs, spec, diffs):
    spec_msgs = {m["id"]: m["name"] for m in spec.get("messages", [])}
    doc_map = dict(doc_msgs)
    for mid, name in doc_msgs:
        if mid not in spec_msgs:
            diffs.append(f"§4 message 0x{mid:02X} {name}: missing from spec")
        elif spec_msgs[mid] != name:
            diffs.append(
                f"§4 message 0x{mid:02X}: spec name {spec_msgs[mid]!r} "
                f"!= doc name {name!r}"
            )
    for mid, name in spec_msgs.items():
        if mid not in doc_map:
            diffs.append(
                f"spec message 0x{mid:02X} {name}: not in protocol §4 "
                "(spec invented an ID or doc drifted)"
            )


def check_error_codes(doc_errs, spec, diffs):
    spec_errs = {
        e["code"]: e["name"] for e in spec.get("enums", {}).get("nack_error_code", [])
    }
    for code, name in doc_errs:
        if code not in spec_errs:
            diffs.append(f"§5.3 error code {code} {name}: missing from spec")
        elif spec_errs[code] != name:
            diffs.append(
                f"§5.3 error code {code}: spec name {spec_errs[code]!r} "
                f"!= doc name {name!r}"
            )
    doc_codes = dict(doc_errs)
    for code, name in spec_errs.items():
        if code not in doc_codes:
            diffs.append(f"spec error code {code} {name}: not in protocol §5.3")


def check_config_keys(doc_cfg, spec, diffs):
    spec_cfg = {c["name"]: c for c in spec.get("config", {}).get("keys", [])}
    doc_names = {name for _, name, _ in doc_cfg}
    for key_hex, name, default in doc_cfg:
        entry = spec_cfg.get(name)
        if entry is None:
            diffs.append(f"§7 config key {name} ({key_hex}): missing from spec")
            continue
        raw_key = entry.get("key", -1)
        spec_key = int(raw_key, 0) if isinstance(raw_key, str) else raw_key
        if spec_key != int(key_hex, 16):
            diffs.append(
                f"§7 config key {name}: spec key {entry.get('key')!r} "
                f"!= doc key {key_hex}"
            )
        if float(entry.get("default", float("nan"))) != float(default):
            diffs.append(
                f"§7 config key {name}: spec default "
                f"{entry.get('default')!r} != doc default {default}"
            )
    for name in spec_cfg:
        if name not in doc_names:
            diffs.append(f"spec config key {name}: not in protocol §7")


def check_rom_bounds(safety7_text, spec, diffs):
    bounds = {
        m.group(1): (float(m.group(2)), float(m.group(3)))
        for m in BOUND_ROW.finditer(safety7_text)
    }
    if not bounds:
        diffs.append("safety §7: ROM bounds table rows not found in the doc")
        return
    spec_cfg = {c["name"]: c for c in spec.get("config", {}).get("keys", [])}
    matched = set()
    for name, entry in sorted(spec_cfg.items()):
        pat = match_bound_pattern(name, bounds)
        if pat is None:
            # telem.* bounds are the frozen §4/§7 rate caps, not numeric
            # rows in safety §7 — presence of min/max is the requirement.
            if "min" not in entry or "max" not in entry:
                diffs.append(
                    f"config key {name}: no ROM bounds (min/max) in spec "
                    "(safety §7 requires bounds on every key)"
                )
            continue
        matched.add(pat)
        lo, hi = bounds[pat]
        if "min" not in entry or "max" not in entry:
            diffs.append(
                f"config key {name}: safety §7 bound [{lo}, {hi}] missing "
                "from spec (no min/max)"
            )
        elif float(entry["min"]) != lo or float(entry["max"]) != hi:
            diffs.append(
                f"config key {name}: spec bounds "
                f"[{entry['min']}, {entry['max']}] != safety §7 [{lo}, {hi}]"
            )
    for pat in sorted(bounds):
        if pat not in matched:
            diffs.append(f"safety §7 bound {pat}: matches no spec config key")


def check_timings(doc_rows, spec, diffs):
    timings = spec.get("timings", {})
    grounded_nums_cache: dict[str, set[float]] = {}
    for label, cell in doc_rows:
        mapping = next((m for m in TIMING_MAP if label.startswith(m[0])), None)
        if mapping is None:
            diffs.append(
                f"§9 timing {label!r}: no audit mapping — extend TIMING_MAP "
                "and spec.yaml"
            )
            continue
        if cell not in grounded_nums_cache:
            grounded_nums_cache[cell] = {float(n) for n in NUM.findall(cell)}
        nums = grounded_nums_cache[cell]
        for key in mapping[1]:
            if key not in timings:
                diffs.append(f"§9 timing {label!r}: spec timings.{key} missing")
                continue
            value = timings[key]
            if isinstance(value, (int, float)) and not isinstance(value, bool):
                if float(value) not in nums:
                    diffs.append(
                        f"§9 timing {label!r}: spec timings.{key}={value} "
                        f"not grounded in doc cell {cell!r}"
                    )
            elif isinstance(value, list):
                for item in value:
                    if isinstance(item, str):
                        if item not in cell:
                            diffs.append(
                                f"§9 timing {label!r}: spec value {item!r} "
                                f"not in doc cell {cell!r}"
                            )
                    elif float(item) not in nums:
                        diffs.append(
                            f"§9 timing {label!r}: spec value {item} not "
                            f"grounded in doc cell {cell!r}"
                        )
            else:
                token = str(value).split()[0] if str(value).split() else ""
                if token and token not in cell:
                    diffs.append(
                        f"§9 timing {label!r}: spec timings.{key}={value!r} "
                        f"not grounded in doc cell {cell!r}"
                    )


def check_crc16(protocol14_text: str, spec, diffs):
    """Ground spec crc16 parameters + KAT against protocol §1.4.

    spec.py recomputes the KAT from the spec parameters (self-consistency);
    this closes the double-tamper hole where parameters and expected value
    are edited together: every §1.4 pinned value must match the doc.
    """
    doc = {m.group(1): m.group(2) for m in CRC_PARAM_ROW.finditer(protocol14_text)}
    missing = [p for p in CRC_PARAMS if p not in doc]
    if missing:
        diffs.append(f"protocol §1.4: parameter rows not found in doc: {missing}")
    kat_match = CRC_KAT_VALUE_RE.search(protocol14_text)
    if kat_match is None:
        diffs.append("protocol §1.4: known-answer-test value not found in the doc")
    if f"`{CRC_KAT_INPUT}`" not in protocol14_text:
        diffs.append(f"protocol §1.4: KAT input {CRC_KAT_INPUT!r} not found in the doc")

    spec_crc = spec.get("crc16", {})
    for param in CRC_PARAMS:
        if param not in doc:
            continue
        doc_val = _crc_doc_value(doc[param])
        if param not in spec_crc:
            diffs.append(f"§1.4 crc16.{param}: missing from spec")
            continue
        spec_val = _crc_spec_value(spec_crc[param])
        if spec_val != doc_val:
            diffs.append(
                f"§1.4 crc16.{param}: spec {spec_crc[param]!r} != doc {doc[param]!r}"
            )
    kat = spec_crc.get("known_answer_test", {})
    if kat.get("input") != CRC_KAT_INPUT:
        diffs.append(
            f"§1.4 crc16 KAT input: spec {kat.get('input')!r} != doc "
            f"{CRC_KAT_INPUT!r}"
        )
    if kat_match is not None:
        doc_expected = int(kat_match.group(1), 16)
        if "expected" not in kat:
            diffs.append("§1.4 crc16 KAT expected: missing from spec")
        elif _crc_spec_value(kat["expected"]) != doc_expected:
            diffs.append(
                f"§1.4 crc16 KAT expected: spec {kat['expected']!r} != doc "
                f"0x{doc_expected:04X}"
            )


def _crc_doc_value(cell: str):
    """Parse a §1.4 table value cell: hex, decimal, or boolean."""
    cell = cell.strip().strip("`*")
    m = re.match(r"0x[0-9A-Fa-f]+", cell)
    if m:
        return int(m.group(0), 16)
    if re.fullmatch(r"\d+", cell):
        return int(cell)
    if cell.lower() in ("true", "false"):
        return cell.lower() == "true"
    return cell


def _crc_spec_value(value):
    """Normalize a spec crc16 value for comparison (hex strings, bools)."""
    if isinstance(value, bool):
        return value
    if isinstance(value, int):
        return value
    if isinstance(value, str):
        if value.lower() in ("true", "false"):
            return value.lower() == "true"
        try:
            return int(value, 0)
        except ValueError:
            return value
    return value


def check_fw_fault_surface(safety5_text, safety51_msgs, spec, diffs):
    spec_errs = {
        e["code"]: e["name"] for e in spec.get("enums", {}).get("nack_error_code", [])
    }
    spec_flags = {
        f["bit"]: f["name"] for f in spec.get("enums", {}).get("status_flags", [])
    }
    spec_msgs = {m["id"]: m["name"] for m in spec.get("messages", [])}
    m = FW_FAULT_CODE_RE.search(safety5_text)
    if m is None:
        diffs.append("safety §5: FW_FAULT error code not found in the doc")
    else:
        code = int(m.group(1))
        if code not in spec_errs:
            diffs.append(f"safety §5: FW_FAULT error code {code} missing from spec")
        elif spec_errs[code] != "FW_FAULT":
            diffs.append(
                f"safety §5: spec error code {code} is "
                f"{spec_errs[code]!r}, expected 'FW_FAULT'"
            )
    m = FW_FAULT_BIT_RE.search(safety5_text)
    if m is None:
        diffs.append("safety §5: fw_fault STATUS bit not found in the doc")
    elif spec_flags.get(int(m.group(1))) != "fw_fault":
        diffs.append(
            f"safety §5: spec STATUS.flags bit {m.group(1)} is "
            f"{spec_flags.get(int(m.group(1)))!r}, expected 'fw_fault'"
        )
    for mid, name in safety51_msgs:
        if mid not in spec_msgs:
            diffs.append(f"safety §5.1 message 0x{mid:02X} {name}: missing from spec")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument(
        "--spec",
        type=Path,
        default=DEFAULT_SPEC,
        help="spec.yaml to audit (default: protocol/spec.yaml)",
    )
    args = ap.parse_args(argv)

    protocol_text = PROTOCOL_DOC.read_text()
    safety_text = SAFETY_DOC.read_text()
    spec = yaml.safe_load(args.spec.read_text())

    doc_msgs = msg_rows(section(protocol_text, "## 4.", ("## ",)))
    protocol14 = section(protocol_text, "### 1.4", ("## ", "### "))
    doc_errs = [
        (int(m.group(1)), m.group(2))
        for m in ERR_ROW.finditer(section(protocol_text, "### 5.3", ("## ", "### ")))
    ]
    doc_cfg = [
        (m.group(1), m.group(2), m.group(3))
        for m in CFG_ROW.finditer(section(protocol_text, "## 7.", ("## ",)))
    ]
    doc_timings = timing_rows(section(protocol_text, "## 9.", ("## ",)))
    safety5 = section(safety_text, "## 5.", ("## ",))
    safety51_msgs = msg_rows(section(safety_text, "### 5.1", ("## ", "### ")))
    safety7 = section(safety_text, "## 7.", ("## ",))

    diffs: list[str] = []
    check_messages(doc_msgs, spec, diffs)
    check_crc16(protocol14, spec, diffs)
    check_error_codes(doc_errs, spec, diffs)
    check_config_keys(doc_cfg, spec, diffs)
    check_rom_bounds(safety7, spec, diffs)
    check_timings(doc_timings, spec, diffs)
    check_fw_fault_surface(safety5, safety51_msgs, spec, diffs)

    if diffs:
        print(
            f"AUDIT FAIL: {len(diffs)} diff(s) — spec.yaml vs frozen docs:",
            file=sys.stderr,
        )
        for d in diffs:
            print(f"  - {d}", file=sys.stderr)
        return 1
    print(
        f"AUDIT PASS: protocol §1.4 CRC parameters+KAT, {len(doc_msgs)} §4 "
        f"messages, {len(doc_errs)} §5.3 "
        f"error codes, {len(doc_cfg)} §7 config keys, {len(doc_timings)} "
        "§9 timings, safety §5/§7 surface — all present in "
        f"{args.spec}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
