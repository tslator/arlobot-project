"""writer.py — deterministic generated-file writer (repo-plan-v0 §4, D10).

Every codegen output goes through write_deterministic(): text is normalised
to LF newlines with exactly one trailing newline, encoded as UTF-8, and
written only when the bytes differ from what is on disk. The generator
emits no timestamps and iterates in pinned (spec-file) order, so a double
run is byte-identical (P2 acceptance) and reruns never touch mtimes.

Dependencies: stdlib only.
"""

from __future__ import annotations

from pathlib import Path


def normalize_text(text: str) -> str:
    """Pin the byte form of a rendered document: LF newlines, one final NL."""
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    return text.rstrip("\n") + "\n"


def render_bytes(text: str) -> bytes:
    """Exact bytes write_deterministic() would emit for this text."""
    return normalize_text(text).encode("utf-8")


def write_deterministic(path: Path, text: str) -> bool:
    """Write text to path iff the content changes; True if a write happened."""
    data = render_bytes(text)
    if path.is_file() and path.read_bytes() == data:
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return True
