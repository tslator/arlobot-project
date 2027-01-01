"""Regression guard: angular velocity is written rad/s, never bare "r/s".

The protocol defines angular velocity in rad/s, counter-clockwise positive
(protocol §4.1). A bare "r/s" is ambiguous between rev/s and rad/s, so it
invites a silent 2*pi error at any host/library boundary. The baseline audit
(bead arlobot-tfc4.7) found zero occurrences; this test keeps it that way by
failing on any word-bounded "r/s" token in docs/ or host/src/.
"""

from __future__ import annotations

import re
from pathlib import Path

# Path(__file__) is host/tests/test_unit_naming.py, so parents[2] is the repo
# root; the scan-root existence assertions below catch a wrong assumption.
REPO_ROOT = Path(__file__).resolve().parents[2]
SCAN_ROOTS = (REPO_ROOT / "docs", REPO_ROOT / "host" / "src")

BARE_RPS = re.compile(r"\br/s\b")

RATIONALE = (
    "bare 'r/s' is ambiguous between rev/s and rad/s — a silent 2*pi error "
    "waiting to happen at any host/library boundary. Angular velocity is "
    "written rad/s (protocol §4.1)."
)


def _iter_text_files(root: Path) -> list[tuple[Path, str]]:
    """Return (path, text) for every UTF-8-decodable file under *root*, in
    sorted path order, skipping __pycache__ and hidden directories."""
    found: list[tuple[Path, str]] = []
    for path in sorted(root.rglob("*")):
        if not path.is_file():
            continue
        parts = path.relative_to(root).parts
        if any(part == "__pycache__" or part.startswith(".") for part in parts):
            continue
        try:
            text = path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError):
            continue  # binary or unreadable: nothing to guard here
        found.append((path, text))
    return found


def test_no_bare_rps_token_in_docs_and_host_sources() -> None:
    """No text file under docs/ or host/src/ may contain a word-bounded
    bare "r/s" token (see module docstring for the rationale)."""
    offenders: list[str] = []
    for root in SCAN_ROOTS:
        assert root.is_dir(), f"scan root is missing: {root}"
        for path, text in _iter_text_files(root):
            for lineno, line in enumerate(text.splitlines(), start=1):
                if BARE_RPS.search(line):
                    rel = path.relative_to(REPO_ROOT)
                    offenders.append(f"{rel}:{lineno}: {line.strip()}")
    assert not offenders, (
        "Found bare 'r/s' tokens. "
        + RATIONALE
        + " Offending file:line:content:\n"
        + "\n".join(offenders)
    )
