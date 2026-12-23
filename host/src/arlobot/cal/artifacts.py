"""artifacts.py — JSONL run artifact writer (cal-capture-v0 §9).

One file per run: every received telemetry sample, per-point records,
gate verdicts, the final merged table, readback and spin results. Each
record is one JSON line flushed immediately, so an aborted run still has
a complete partial artifact on disk.
"""

from __future__ import annotations

import json
import time
from pathlib import Path
from typing import Any, TextIO


def default_path(board_id: int, *, now_s: float | None = None) -> Path:
    """§9 default name: cal-capture-<board_id>-<UTC-timestamp>.jsonl."""
    ts = time.strftime(
        "%Y%m%dT%H%M%SZ", time.gmtime(now_s if now_s is not None else time.time())
    )
    return Path(f"cal-capture-{board_id:08x}-{ts}.jsonl")


class ArtifactWriter:
    """Append-only JSONL recorder; every record is flushed at once."""

    def __init__(self, path: Path) -> None:
        self.path = path
        self._fh: TextIO | None = None

    def open(self) -> None:
        self._fh = self.path.open("a", encoding="utf-8")

    def close(self) -> None:
        if self._fh is not None:
            self._fh.close()
            self._fh = None

    def record(self, kind: str, **fields: Any) -> None:
        """Write one record: ``{"kind": ..., ...}`` as a single line."""
        if self._fh is None:
            return
        self._fh.write(
            json.dumps({"kind": kind, **fields}, separators=(",", ":")) + "\n"
        )
        self._fh.flush()

    def sample(self, msg_id: int, fields: dict[str, Any]) -> None:
        """Audit trail of one received SAMPLE/ENCODERS frame (§9)."""
        self.record("sample", msg=hex(msg_id), **fields)

    def __enter__(  # noqa: PYI034 — Self needs py3.11 (ADR-0014 floor)
        self,
    ) -> ArtifactWriter:
        self.open()
        return self

    def __exit__(self, *exc: object) -> None:
        self.close()
