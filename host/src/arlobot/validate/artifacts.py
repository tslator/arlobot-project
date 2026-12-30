"""artifacts.py — validate run-dir artifact family (X2 design §(d)).

One directory per validation run, ``validate-<board_id>-<UTC>/`` (same
family as tune/cal run dirs):

* ``NN-<profile>.jsonl`` — one file per profile, numbered in run order
  (``01-straight-fwd.jsonl`` …). First line is a header record (schema
  ``arlo-validate-run-v0``: plan, board id, config used); then one
  record per received ODOM/STATUS/SAMPLE frame;
* ``summary.json`` — per-profile metrics, thresholds, and verdicts. The
  stdout table is a rendering of this file, so ``arlo validate report``
  reproduces it exactly, offline.
"""

from __future__ import annotations

import json
import time
from pathlib import Path
from typing import Any

from arlobot.cal.artifacts import ArtifactWriter

RUN_SCHEMA = "arlo-validate-run-v0"
SUMMARY_SCHEMA = "arlo-validate-summary-v0"
SUMMARY_NAME = "summary.json"


def default_dir(board_id: int, *, now_s: float | None = None) -> Path:
    """Run-dir name: validate-<board_id>-<UTC-timestamp>/."""
    ts = time.strftime(
        "%Y%m%dT%H%M%SZ", time.gmtime(now_s if now_s is not None else time.time())
    )
    return Path(f"validate-{board_id:08x}-{ts}")


def utc_stamp(now_s: float | None = None) -> str:
    return time.strftime(
        "%Y-%m-%dT%H:%M:%SZ", time.gmtime(now_s if now_s is not None else time.time())
    )


def profile_filename(index: int, name: str) -> str:
    """NN-<profile>.jsonl, NN = 1-based run order."""
    return f"{index:02d}-{name}.jsonl"


def write_json(path: Path, payload: dict[str, Any]) -> None:
    path.write_text(
        json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )


def read_json(path: Path) -> dict[str, Any]:
    return json.loads(path.read_text(encoding="utf-8"))


def load_summary(run_dir: Path) -> dict[str, Any]:
    """Read summary.json from a run dir; raises on a missing/broken dir."""
    return read_json(run_dir / SUMMARY_NAME)


def summarize_verdict(summary: dict[str, Any]) -> str:
    """Overall verdict string from a summary document.

    Precedence FAIL > INCOMPLETE > MEASURED > PASS: any failed profile
    fails the run; otherwise an incomplete profile (a metric without a
    baseline threshold) keeps the run from claiming PASS.
    """
    verdicts = {p.get("verdict") for p in summary.get("profiles", [])}
    if "FAIL" in verdicts:
        return "FAIL"
    if "INCOMPLETE" in verdicts:
        return "INCOMPLETE"
    if "MEASURED" in verdicts:
        return "MEASURED"
    return "PASS"


def render_summary(summary: dict[str, Any]) -> list[str]:
    """The stdout report table for a summary document (one line per row).

    ``arlo validate run`` prints this at the end of a run and
    ``arlo validate report`` re-renders it from summary.json offline.
    """
    lines: list[str] = []
    board = summary.get("board_id", 0)
    lines.append(
        f"validate: board 0x{board:08x}  {summary.get('generated_utc')}  "
        f"scale {summary.get('speed_scale')}"
    )
    for prof in summary.get("profiles", []):
        lines.append(f"  {prof['name']}: {prof['verdict']}")
        for key, m in prof.get("metrics", {}).items():
            meas = m.get("measured")
            thr = m.get("threshold")
            meas_s = "n/a" if meas is None else f"{meas:.6g}"
            thr_s = "—" if thr is None else f"{thr:.6g}"
            lines.append(
                f"    {key:<24} measured={meas_s:<12} threshold={thr_s:<12} {m.get('verdict')}"
            )
        for note in prof.get("notes", []):
            lines.append(f"    note: {note}")
    lines.append(f"overall: {summarize_verdict(summary)}")
    return lines


__all__ = [
    "RUN_SCHEMA",
    "SUMMARY_NAME",
    "SUMMARY_SCHEMA",
    "ArtifactWriter",
    "default_dir",
    "load_summary",
    "profile_filename",
    "read_json",
    "render_summary",
    "summarize_verdict",
    "utc_stamp",
    "write_json",
]
