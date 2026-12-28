"""test_run_sh_tty.py — tools/run.sh must attach stdin to interactive shells.

`docker run -t` allocates a pty in the container but does NOT attach the
client's stdin, so `make shell` / `tools/run.sh` with no args printed the
prompt but typed commands never executed (keystrokes echoed, shell blocked
— bead arlobot-9cj). The TTY branch must pass BOTH -i and -t to the
container CLI. The non-TTY path (empty ttyopt) must stay unchanged so CI
(tools/ci.sh) and piped invocations behave exactly as before.

This is a source grep gate: it parses tools/run.sh textually, so it runs
everywhere (the sandbox never has a TTY stdout, so the branch itself is
unreachable here). Negative fixtures pin that the checker rejects a bare
"-t", so the gate cannot be silently weakened.
"""

from __future__ import annotations

import re
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
RUN_SH = REPO_ROOT / "tools" / "run.sh"

# The branch condition, e.g. `if [ -t 1 ]; then ttyopt="-it"; fi`.
TTY_CONDITION = re.compile(r"\[\s*-t\s+1\s*\]")
# The ttyopt assignment that follows the condition (same line or later,
# before the branch closes with `fi`).
TTYOPT_ASSIGN = re.compile(r'\bttyopt="([^"]*)"')


def ttyopt_for_tty(text: str) -> str:
    """Value assigned to ttyopt on the `[ -t 1 ]` (stdout is a TTY) branch.

    Returns "" if no ttyopt assignment follows the condition before the
    branch closes, which the caller treats as a violation.
    """
    cond = TTY_CONDITION.search(text)
    if cond is None:
        return ""
    tail = text[cond.end() :]
    end = tail.find("fi")
    if end != -1:
        tail = tail[:end]
    assign = TTYOPT_ASSIGN.search(tail)
    if assign is None:
        return ""
    return assign.group(1)


def ttyopt_flags(value: str) -> set[str]:
    """Set of single-letter docker flags in a ttyopt value ("-it" -> {i,t})."""
    flags: set[str] = set()
    for token in value.split():
        if not token.startswith("-"):
            continue
        flags.update(token.lstrip("-"))
    return flags


def tty_branch_violations(text: str) -> list[str]:
    """Reasons the TTY branch fails the -it requirement (empty = compliant)."""
    value = ttyopt_for_tty(text)
    flags = ttyopt_flags(value)
    violations: list[str] = []
    if "t" not in flags:
        violations.append(f"TTY branch does not pass -t (ttyopt={value!r})")
    if "i" not in flags:
        violations.append(
            f"TTY branch does not pass -i (ttyopt={value!r}): docker run -t "
            "allocates a pty but never attaches client stdin, so the "
            "interactive shell hangs"
        )
    return violations


def test_run_sh_tty_branch_passes_it_flags():
    """The `[ -t 1 ]` branch passes both -i and -t to the container CLI."""
    assert RUN_SH.exists(), f"missing launcher: {RUN_SH}"
    text = RUN_SH.read_text(encoding="utf-8")
    assert TTY_CONDITION.search(text), "no `[ -t 1 ]` TTY branch found in run.sh"
    assert not tty_branch_violations(text), (
        "tools/run.sh must pass -it (not bare -t) when stdout is a TTY: "
        "-t alone allocates a pty without attaching stdin, so `make shell` "
        "echoes keystrokes but never runs them."
    )


def test_run_sh_non_tty_path_stays_unflagged():
    """ttyopt defaults to empty, so non-TTY stdout (CI, pipes) gets no
    tty flags at all — that path must remain byte-identical."""
    text = RUN_SH.read_text(encoding="utf-8")
    assert re.search(r'^ttyopt=""$', text, re.MULTILINE), (
        "tools/run.sh must initialize ttyopt to the empty string so the "
        "non-TTY path passes no -i/-t flags (CI and piped invocations)"
    )


# --- negative fixtures ---------------------------------------------------------

GOOD_BRANCHES = [
    ('if [ -t 1 ]; then ttyopt="-it"; fi', "combined -it"),
    ('if [ -t 1 ]; then ttyopt="-ti"; fi', "reversed -ti"),
    ('if [ -t 1 ]; then ttyopt="-i -t"; fi', "separate -i -t"),
    ('if [ -t 1 ]; then\n  ttyopt="-it"\nfi', "multi-line branch"),
]

BAD_BRANCHES = [
    ('ttyopt="-t"', "bare -t (the arlobot-9cj regression)"),
    ('ttyopt="-i"', "-i without -t"),
    ('ttyopt=""', "empty ttyopt on the TTY branch"),
    ("ttyopt=it", "unquoted flags (no leading dash)"),
]


def test_checker_accepts_compliant_branches():
    for text, label in GOOD_BRANCHES:
        assert not tty_branch_violations(text), f"checker must accept {label}"


def test_checker_rejects_non_compliant_branches():
    for text, label in BAD_BRANCHES:
        branch = f"if [ -t 1 ]; then {text}; fi"
        violations = tty_branch_violations(branch)
        assert violations, f"checker must reject {label}: {text}"


def test_checker_flags_missing_tty_branch():
    """A script with no TTY branch at all is also a violation (the checker
    cannot silently pass a deleted branch)."""
    assert tty_branch_violations('ttyopt=""\nexec docker run "$@"\n')
