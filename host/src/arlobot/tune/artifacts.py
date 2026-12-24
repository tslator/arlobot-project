"""artifacts.py — tune run-dir artifact family (X1 design (d)).

One directory per capture run, named ``tune-<board_id>-<UTC-timestamp>/``
(same family as ``cal/artifacts.py``; the JSONL writer is reused):

* ``capture.jsonl``  — header record (full config snapshot = rollback
  source) then one record per SAMPLE frame;
* ``proposal.json``  — written by the fit at the end of capture; the only
  thing ``arlo tune apply`` consumes, so what was reviewed is what is
  applied (design (d));
* ``apply.json``     — audit record written on apply/rollback.
"""

from __future__ import annotations

import hashlib
import json
import time
from pathlib import Path
from typing import Any

from arlobot.cal.artifacts import ArtifactWriter

CAPTURE_SCHEMA = "arlo-tune-capture-v0"
PROPOSAL_SCHEMA = "arlo-tune-proposal-v0"
APPLY_SCHEMA = "arlo-tune-apply-v0"

CAPTURE_NAME = "capture.jsonl"
PROPOSAL_NAME = "proposal.json"
APPLY_NAME = "apply.json"


def default_dir(board_id: int, *, now_s: float | None = None) -> Path:
    """Run-dir name: tune-<board_id>-<UTC-timestamp>/ (design (d))."""
    ts = time.strftime(
        "%Y%m%dT%H%M%SZ", time.gmtime(now_s if now_s is not None else time.time())
    )
    return Path(f"tune-{board_id:08x}-{ts}")


def utc_stamp(now_s: float | None = None) -> str:
    return time.strftime(
        "%Y-%m-%dT%H:%M:%SZ", time.gmtime(now_s if now_s is not None else time.time())
    )


def write_json(path: Path, payload: dict[str, Any]) -> None:
    """Write one pretty-printed JSON document (proposal/apply are small
    and meant to be read and diffed)."""
    path.write_text(
        json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )


def read_json(path: Path) -> dict[str, Any]:
    return json.loads(path.read_text(encoding="utf-8"))


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_capture_header(run_dir: Path) -> dict[str, Any]:
    """First (header) record of capture.jsonl; raises on a missing/broken
    run dir so callers map it to a precondition failure."""
    path = run_dir / CAPTURE_NAME
    with path.open(encoding="utf-8") as fh:
        for line in fh:
            line = line.strip()
            if line:
                rec = json.loads(line)
                if rec.get("kind") != "sample":
                    return rec
    raise ValueError(f"{path}: no header record")


def load_capture_samples(run_dir: Path) -> list[dict[str, Any]]:
    path = run_dir / CAPTURE_NAME
    samples: list[dict[str, Any]] = []
    with path.open(encoding="utf-8") as fh:
        for line in fh:
            line = line.strip()
            if line:
                rec = json.loads(line)
                if rec.get("kind") == "sample":
                    samples.append(rec)
    return samples


__all__ = [
    "APPLY_NAME",
    "APPLY_SCHEMA",
    "CAPTURE_NAME",
    "CAPTURE_SCHEMA",
    "PROPOSAL_NAME",
    "PROPOSAL_SCHEMA",
    "ArtifactWriter",
    "default_dir",
    "load_capture_header",
    "load_capture_samples",
    "read_json",
    "sha256_file",
    "utc_stamp",
    "write_json",
]
