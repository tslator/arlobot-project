"""test_vectors_selfcheck.py — P3b corpus self-check (bead workspace-vbx.4.2).

Replays every golden vector in protocol/vectors/ through the generated
Python codec (host/src/arlobot/gen/codec.py):

* encode golden fields -> hex_payload and hex_wire must match;
* decode hex_wire -> msg_id, seq and fields must match the golden case.

Every negative case in negatives.json must be rejected by the codec with
its expected error code, and its expected NACK code must exist in
spec.yaml's enums.nack_error_code. C replay lands in x85.1, not here.

Run from the repo root: pytest protocol/codegen/tests/
(wired into tools/ci.sh step 4). Deps: stdlib + PyYAML (via
arlobot_codegen) + the generated arlobot.gen.codec (repo-plan-v0 D3).
"""

from __future__ import annotations

import json
import struct
from pathlib import Path
from typing import Any

import pytest
from arlobot.gen import codec
from arlobot_codegen.render_vectors import decode_body, encode_body
from arlobot_codegen.spec import Message, Spec, load_spec

REPO_ROOT = Path(__file__).resolve().parents[3]
VECTORS = REPO_ROOT / "protocol" / "vectors"

NEGATIVE_CLASSES = {
    "bad_crc",
    "truncated_frame",
    "unknown_msg_id",
    "oversized_payload",
}


@pytest.fixture(scope="module")
def spec() -> Spec:
    return load_spec(REPO_ROOT / "protocol" / "spec.yaml")


def _load(name: str) -> dict[str, Any]:
    return json.loads((VECTORS / name).read_text(encoding="utf-8"))


def _golden_cases() -> list[tuple[str, dict[str, Any]]]:
    """Every golden case (per-message files + envelope_edge groups)."""
    index = _load("index.json")
    cases: list[tuple[str, dict[str, Any]]] = []
    for entry in index["files"]:
        doc = _load(entry["file"])
        if entry["file"] == "envelope_edge.json":
            for group in doc["groups"]:
                for i, case in enumerate(group["cases"]):
                    label = f'{group["group"]}[{i}]:{case["message"]}'
                    cases.append((label, case))
        else:
            for i, case in enumerate(doc["vectors"]):
                cases.append((f'{entry["file"][:-5]}[{i}]:{case["message"]}', case))
    return cases


def _negative_cases() -> list[tuple[str, dict[str, Any]]]:
    doc = _load("negatives.json")
    return [
        (f'{group["class"]}:{case["case"]}', case)
        for group in doc["classes"]
        for case in group["cases"]
    ]


def _msg(spec: Spec, name: str) -> Message:
    for m in spec.messages:
        if m.name == name:
            return m
    raise AssertionError(f"spec.yaml has no message {name!r}")


def _ids(cases: list[tuple[str, Any]]) -> list[str]:
    return [label for label, _ in cases]


GOLDENS = _golden_cases()
NEGATIVES = _negative_cases()


def test_index_counts_match_files() -> None:
    """index.json agrees with the corpus on disk (and negatives exist)."""
    index = _load("index.json")
    assert index["total_vectors"] == len(GOLDENS)
    assert index["negatives"]["total_cases"] == len(NEGATIVES)
    assert set(index["negatives"]["classes"]) == NEGATIVE_CLASSES


def test_all_negative_classes_present() -> None:
    doc = _load("negatives.json")
    assert {g["class"] for g in doc["classes"]} == NEGATIVE_CLASSES
    for group in doc["classes"]:
        assert group["cases"], f'class {group["class"]!r} is empty'


@pytest.mark.parametrize("case", [c for _, c in GOLDENS], ids=_ids(GOLDENS))
def test_golden_encode(case: dict[str, Any], spec: Spec) -> None:
    """Encode the golden fields: hex_payload and hex_wire must match."""
    msg = _msg(spec, case["message"])
    body = encode_body(msg, case["fields"])
    raw = bytes([msg.id, case["seq"]]) + body
    payload = raw + struct.pack("<H", codec.crc16_ccitt_false(raw))
    assert payload.hex() == case["hex_payload"]
    wire = codec.frame_encode(msg.id, case["seq"], body)
    assert wire.hex() == case["hex_wire"]


@pytest.mark.parametrize("case", [c for _, c in GOLDENS], ids=_ids(GOLDENS))
def test_golden_decode(case: dict[str, Any], spec: Spec) -> None:
    """Decode hex_wire: envelope and fields must match the golden case."""
    msg = _msg(spec, case["message"])
    frame = codec.frame_decode(bytes.fromhex(case["hex_wire"]))
    assert frame.msg_id == msg.id
    assert frame.seq == case["seq"]
    assert decode_body(msg, frame.body) == case["fields"]


@pytest.mark.parametrize("case", [c for _, c in NEGATIVES], ids=_ids(NEGATIVES))
def test_negative_rejected(case: dict[str, Any], spec: Spec) -> None:
    """Every negative is rejected with its expected codec error code."""
    expected = getattr(codec.CodecStatus, case["expected_codec_error"]["name"])
    assert expected.value == case["expected_codec_error"]["value"]

    # The expected NACK code must be sourced from spec.yaml's enum.
    nack_codes = {e.name: e.value for e in spec.error_codes}
    nack = case["expected_nack_code"]
    assert nack_codes.get(nack["name"]) == nack["code"]

    data = case.get("hex_wire")
    with pytest.raises(codec.CodecError) as exc:
        if data is not None:
            codec.frame_decode(bytes.fromhex(data))
        else:
            codec.frame_encode(
                int(case["msg_id"], 16),
                case["seq"],
                bytes.fromhex(case["hex_body"]),
            )
    assert exc.value.status is expected
