"""test_vectors.py — host-codec replay of the protocol/vectors corpus.

Second half of plan §7 D1: the host-codec-facing twin of the C replay in
firmware/test/test_vectors.c (same corpus, same expectations, 57 cases on
each side: 43 per-message + 6 envelope_edge golden vectors, 8 negatives).

For every golden vector:
  - build the <CamelCase>Fields dataclass from the vector's "fields" object,
    call codec.<msg>_encode, and require the body to match the bytes between
    msg_id|seq and crc16 in hex_payload;
  - codec.frame_encode(msg_id, seq, body) must reproduce hex_wire exactly;
  - codec.frame_decode(hex_wire) must recover msg_id/seq/body, and
    codec.<msg>_decode must recover the vector's field values (arrays
    compared as tuples, floats bit-exact via struct.pack);
For every negatives.json case: decode-side cases feed hex_wire to
codec.frame_decode, encode-side oversized_payload cases feed hex_body to
codec.frame_encode; both must raise CodecError with the expected status.

Unlike protocol/codegen/tests/test_vectors_selfcheck.py (the codegen-internal
self-check over render_vectors' encode_body/decode_body), this file exercises
only the generated host codec API. Deps: pytest + stdlib json/pathlib.

Run from the repo root: pytest host/ (wired into tools/ci.sh step 4).
"""

from __future__ import annotations

import json
import struct
from dataclasses import fields as dataclass_fields
from pathlib import Path
from typing import Any

import pytest
from arlobot.gen import codec

REPO_ROOT = Path(__file__).resolve().parents[2]
VECTORS = REPO_ROOT / "protocol" / "vectors"


def _load(name: str) -> dict[str, Any]:
    return json.loads((VECTORS / name).read_text(encoding="utf-8"))


def _codec_pair(message: str) -> tuple[Any, Any]:
    """(Fields dataclass, encode/decode functions) for a message name."""
    snake = message.lower()
    camel = "".join(part.capitalize() for part in snake.split("_"))
    return (
        getattr(codec, f"{camel}Fields"),
        getattr(codec, f"{snake}_encode"),
        getattr(codec, f"{snake}_decode"),
    )


def _fields_from_json(fields_cls: Any, json_fields: dict[str, Any]) -> Any:
    """Build the frozen dataclass from the vector's JSON fields object."""
    kwargs = {
        name: tuple(value) if isinstance(value, list) else value
        for name, value in json_fields.items()
    }
    return fields_cls(**kwargs)


def _assert_fields_equal(expected: Any, actual: Any) -> None:
    """Field-by-field dataclass equality; floats compared bit-exact."""
    assert type(actual) is type(expected)
    for field in dataclass_fields(actual):
        exp = getattr(expected, field.name)
        act = getattr(actual, field.name)
        if isinstance(act, float):
            assert struct.pack("<f", exp) == struct.pack("<f", act), field.name
        else:
            assert exp == act, field.name


def _golden_cases() -> list[tuple[str, dict[str, Any]]]:
    """Every golden case: index.json's per-message files, then envelope_edge."""
    index = _load("index.json")
    cases: list[tuple[str, dict[str, Any]]] = []
    for entry in index["files"]:
        name = entry["file"]
        doc = _load(name)
        if name == "envelope_edge.json":
            for group in doc["groups"]:
                for i, case in enumerate(group["cases"]):
                    label = f"envelope_edge:{group['group']}[{i}]:{case['message']}"
                    cases.append((label, case))
        else:
            for i, case in enumerate(doc["vectors"]):
                cases.append((f"{name[:-5]}[{i}]:{case['message']}", case))
    return cases


def _negative_cases() -> list[tuple[str, dict[str, Any]]]:
    doc = _load("negatives.json")
    return [
        (f'{group["class"]}:{case["case"]}', case)
        for group in doc["classes"]
        for case in group["cases"]
    ]


GOLDENS = _golden_cases()
NEGATIVES = _negative_cases()


def test_corpus_matches_index_manifest() -> None:
    """Replay scope parity guard: index.json counts equal what we replay.

    The C replay (firmware/test/test_vectors.c) runs 57 Unity cases over the
    same corpus (49 golden + 8 negative); this file parametrizes the same
    49 + 8 cases, one per vector.
    """
    index = _load("index.json")
    assert index["total_vectors"] == len(GOLDENS)
    assert index["negatives"]["total_cases"] == len(NEGATIVES)


@pytest.mark.parametrize(
    "case", [case for _, case in GOLDENS], ids=[label for label, _ in GOLDENS]
)
def test_golden_vector_round_trip(case: dict[str, Any]) -> None:
    """Encode, frame, decode one golden vector through the generated codec."""
    msg_id = int(codec.MsgId[case["message"]])
    seq = case["seq"]
    payload = bytes.fromhex(case["hex_payload"])
    wire = bytes.fromhex(case["hex_wire"])
    body = payload[2:-2]  # strip the msg_id|seq prefix and crc16 suffix (§1.2)
    assert payload[0] == msg_id
    assert payload[1] == seq

    fields_cls, encode, decode = _codec_pair(case["message"])
    fields = _fields_from_json(fields_cls, case["fields"])

    assert encode(fields) == body
    assert codec.frame_encode(msg_id, seq, body) == wire

    frame = codec.frame_decode(wire)
    assert frame.msg_id == msg_id
    assert frame.seq == seq
    assert frame.body == body

    _assert_fields_equal(fields, decode(body))


@pytest.mark.parametrize(
    "case", [case for _, case in NEGATIVES], ids=[label for label, _ in NEGATIVES]
)
def test_negative_rejected(case: dict[str, Any]) -> None:
    """Every negative raises CodecError with its expected status code."""
    expected = codec.CodecStatus(case["expected_codec_error"]["value"])
    assert codec.CodecStatus[case["expected_codec_error"]["name"]] is expected

    with pytest.raises(codec.CodecError) as exc:
        if "hex_body" in case:  # encode-side (oversized_payload) case
            codec.frame_encode(
                int(case["msg_id"], 16),
                case["seq"],
                bytes.fromhex(case["hex_body"]),
            )
        else:  # decode-side case: feed the malformed wire bytes
            codec.frame_decode(bytes.fromhex(case["hex_wire"]))
    assert exc.value.status is expected
