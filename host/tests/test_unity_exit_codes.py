"""test_unity_exit_codes.py — Unity suites must propagate failure exit codes.

A Unity suite whose main() ends with a bare `UNITY_END();` always exits 0,
so ctest reports PASS even when tests fail (discovered when a suite printed
"23 Tests 7 Failures" yet exited 0). Every suite under firmware/test/ that
calls UNITY_BEGIN() must return the UNITY_END() result from main() — either
`return UNITY_END();` or the repo-convention `return (int)UNITY_END();`.

This is a source-root grep gate: it checks the pattern textually, so it
catches the regression without building anything. Negative fixtures pin
that the checker rejects a bare `UNITY_END();`, so the gate cannot be
silently weakened.
"""

from __future__ import annotations

import re
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
FIRMWARE_TEST_DIR = REPO_ROOT / "firmware" / "test"

# Any call of UNITY_END(), e.g. "UNITY_END();" or "exit = UNITY_END();".
UNITY_END_CALL = re.compile(r"\bUNITY_END\s*\(\s*\)")
# A call preceded by `return`, with the optional `(int)` cast the repo
# convention uses. Whitespace/newlines between tokens are allowed.
UNITY_END_RETURNED = re.compile(r"\breturn\s*(?:\(int\)\s*)?UNITY_END\s*\(\s*\)")


def find_unreturned_unity_end(text: str) -> list[int]:
    """1-based line numbers of UNITY_END() calls not preceded by `return`."""
    offenders: list[int] = []
    returned_spans = [m.span() for m in UNITY_END_RETURNED.finditer(text)]
    for m in UNITY_END_CALL.finditer(text):
        if any(start <= m.start() and m.end() <= end for start, end in returned_spans):
            continue
        offenders.append(text.count("\n", 0, m.start()) + 1)
    return offenders


def _unity_suite_files() -> list[Path]:
    return sorted(
        p
        for p in FIRMWARE_TEST_DIR.rglob("*.c")
        if re.search(r"\bUNITY_BEGIN\s*\(\s*\)", p.read_text(encoding="utf-8"))
    )


def test_all_unity_suites_return_unity_end():
    """Every firmware/test/ suite returning main()'s exit code."""
    suites = _unity_suite_files()
    assert suites, f"no Unity suites found under {FIRMWARE_TEST_DIR}"
    violations: list[str] = []
    for path in suites:
        lines = find_unreturned_unity_end(path.read_text(encoding="utf-8"))
        if lines:
            where = ", ".join(f"line {n}" for n in lines)
            violations.append(f"{path.relative_to(REPO_ROOT)} ({where})")
    assert not violations, (
        "Unity suites must return the UNITY_END() failure count from "
        "main() (`return (int)UNITY_END();`), otherwise the process "
        "always exits 0 and ctest reports PASS on failures. Offenders: "
        + "; ".join(violations)
    )


def test_checker_accepts_both_return_forms():
    good_plain = "int main(void) {\n    UNITY_BEGIN();\n    return UNITY_END();\n}\n"
    good_cast = (
        "int main(void) {\n    UNITY_BEGIN();\n    return (int)UNITY_END();\n}\n"
    )
    assert find_unreturned_unity_end(good_plain) == []
    assert find_unreturned_unity_end(good_cast) == []


def test_checker_rejects_bare_unity_end():
    bad = "int main(void) {\n    UNITY_BEGIN();\n    UNITY_END();\n}\n"
    assert find_unreturned_unity_end(bad) == [3]
    # A captured-but-unreturned result is still a silent-exit-0 bug.
    captured = "int main(void) {\n    UNITY_BEGIN();\n    int rc = UNITY_END();\n}\n"
    assert find_unreturned_unity_end(captured) == [3]
