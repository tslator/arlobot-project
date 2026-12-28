"""test_make_sh_operator_targets.py — the operator flow targets must exist
and the smoke leg must be renamed (bead arlobot-igu).

Historically ``make sim`` ran the CI smoke-gate leg (``sim) gate sim`` in
tools/make.sh) — a naming trap: no simple human path existed to start the
simulator. The operator flow is now ``make sim`` (foreground simulator on
127.0.0.1:5760) plus ``make tui`` (arlo-tui against it, separate terminal),
and the smoke leg moved to ``make sim-smoke``. The two-terminal flow needs
host networking because each tools/run.sh call is its own ``docker run --rm``
container with its own loopback, so tools/run.sh gained ``ARLBOT_NETWORK``
(unset default → no ``--network`` flag → CI behavior unchanged). The gate
itself is untouched: ``sim-smoke`` still routes to the ci.sh step named
``sim``.

This is a source grep gate (same pattern as test_run_sh_tty.py): it parses
tools/make.sh, tools/run.sh, and the root Makefile textually, so it runs
everywhere — the sandbox has neither a daemon-backed interactive TTY nor a
real docker daemon, so the live flow is checked by the real-daemon checklist
in docs/design/tools-container.md §6.3. Synthetic fixtures pin the checkers
so the gate cannot be silently weakened.

The root Makefile check (bead arlobot-7zol): the root Makefile is a thin
forwarding wrapper, and it initially missed the new operator targets, so
``make tui`` failed with "No rule to make target 'tui'" even though
``./tools/make.sh tui`` worked.
"""

from __future__ import annotations

import re
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
MAKE_SH = REPO_ROOT / "tools" / "make.sh"
RUN_SH = REPO_ROOT / "tools" / "run.sh"
ROOT_MAKEFILE = REPO_ROOT / "Makefile"


def case_arm(text: str, label: str) -> str | None:
    """Body of the ``label)`` arm of a POSIX ``case`` statement, or None if
    no arm with that exact pattern exists. ``sim`` never matches ``sim-smoke``
    because the pattern must be followed immediately by ``)``."""
    m = re.search(rf"^[ \t]*{re.escape(label)}\)[ \t]*", text, re.MULTILINE)
    if m is None:
        return None
    rest = text[m.end() :]
    end = rest.find(";;")
    return rest[:end] if end != -1 else rest


def usage_tokens(text: str) -> set[str]:
    """Command words listed in the usage printf, e.g. the ``[ci|build|...]``
    bracket in tools/make.sh. Empty set if no usage line exists."""
    m = re.search(r"usage: tools/make\.sh \[([^\]]*)\]", text)
    if m is None:
        return set()
    return {tok.strip() for tok in m.group(1).split("|")}


def make_sh_violations(text: str) -> list[str]:
    """Reasons tools/make.sh fails the operator-flow contract (empty = ok)."""
    violations: list[str] = []

    # (a) the smoke leg is routed through `sim-smoke`, and no bare `sim)`
    # smoke alias remains.
    smoke = case_arm(text, "sim-smoke")
    if smoke is None:
        violations.append("no `sim-smoke)` arm: the smoke leg must be `sim-smoke`")
    elif not re.search(r"\bgate\s+sim\b", smoke):
        violations.append("`sim-smoke)` must route to the gate's sim step (`gate sim`)")
    sim_arm = case_arm(text, "sim")
    if sim_arm is not None and re.search(r"\bgate\s+sim\b", sim_arm):
        violations.append(
            "`sim)` still routes to `gate sim`: the smoke alias must be renamed "
            "to `sim-smoke` (bare `sim` is the operator foreground simulator)"
        )

    # (b) operator targets: direct run.sh invocations on the host network.
    if sim_arm is None:
        violations.append("no `sim)` operator target (foreground simulator)")
    else:
        if "ARLBOT_NETWORK=host" not in sim_arm:
            violations.append(
                "`sim)` must set ARLBOT_NETWORK=host (shared host loopback)"
            )
        if not re.search(r"build-tools/arlobot_sim(?![\w-])", sim_arm):
            violations.append("`sim)` must run build-tools/arlobot_sim")

    tui_arm = case_arm(text, "tui")
    if tui_arm is None:
        violations.append("no `tui)` operator target (arlo-tui console)")
    else:
        if "ARLBOT_NETWORK=host" not in tui_arm:
            violations.append(
                "`tui)` must set ARLBOT_NETWORK=host (shared host loopback)"
            )
        if not re.search(r"\.venv/bin/arlo-tui(?![\w-])", tui_arm):
            violations.append("`tui)` must run .venv/bin/arlo-tui")

    # (d) the usage list stays in sync with the dispatch.
    tokens = usage_tokens(text)
    if not tokens:
        violations.append("no usage printf listing the commands found")
    else:
        for word in ("sim", "sim-smoke", "tui"):
            if word not in tokens:
                violations.append(f"usage printf does not list `{word}`")

    return violations


def run_sh_violations(text: str) -> list[str]:
    """Reasons tools/run.sh fails the ARLBOT_NETWORK contract (empty = ok)."""
    violations: list[str] = []
    if not re.search(r'^netopt=""$', text, re.MULTILINE):
        violations.append(
            'tools/run.sh must default `netopt=""` so the default path passes '
            "no --network flag (CI behavior byte-identical)"
        )
    if not re.search(r'netopt="--network\s+\$\{?ARLBOT_NETWORK\}?"', text):
        violations.append(
            'tools/run.sh must set `netopt="--network $ARLBOT_NETWORK"` '
            "when ARLBOT_NETWORK is set"
        )
    if not re.search(r'\[ -n "\$\{ARLBOT_NETWORK:-\}" \]', text):
        violations.append(
            "tools/run.sh must guard the netopt assignment on ARLBOT_NETWORK being set"
        )
    # The flag must actually reach the container CLI invocation: the line
    # expanding $netopt must also expand $ttyopt (the `docker run` exec line).
    if not re.search(r"^\s*\$ttyopt\s+\$ptraceopt\s+\$netopt\b", text, re.MULTILINE):
        violations.append(
            "tools/run.sh must pass $netopt on the exec line next to "
            "$ttyopt $ptraceopt"
        )
    return violations


def root_makefile_violations(text: str) -> list[str]:
    """Reasons the root Makefile fails the operator-target forwarding contract
    (empty = ok). The wrapper must forward the operator targets to
    tools/make.sh with TAB-indented recipes and list them in .PHONY."""
    violations: list[str] = []
    for target in ("sim-smoke", "tui"):
        if not re.search(rf"^{re.escape(target)}:[ \t]*$", text, re.MULTILINE):
            violations.append(f"root Makefile has no `{target}:` target")
        elif not re.search(
            rf"^{re.escape(target)}:[ \t]*$\n\t\./tools/make\.sh {re.escape(target)}[ \t]*$",
            text,
            re.MULTILINE,
        ):
            violations.append(
                f"`{target}:` must forward to `./tools/make.sh {target}` "
                "on a TAB-indented recipe line"
            )
    m = re.search(r"^\.PHONY:[ \t]*(.*)$", text, re.MULTILINE)
    if m is None:
        violations.append("root Makefile has no .PHONY line")
    else:
        words = set(m.group(1).split())
        for target in ("sim-smoke", "tui"):
            if target not in words:
                violations.append(f"`.PHONY` does not list `{target}`")
    return violations


def test_make_sh_operator_flow():
    """tools/make.sh: sim-smoke routes the smoke leg to the gate; sim and
    tui operator targets exist with host networking; usage lists them."""
    assert MAKE_SH.exists(), f"missing command definition: {MAKE_SH}"
    text = MAKE_SH.read_text(encoding="utf-8")
    assert not make_sh_violations(text), "\n".join(make_sh_violations(text))


def test_run_sh_honors_arlbot_network():
    """tools/run.sh: ARLBOT_NETWORK passes --network <value>; the default
    (unset) passes no flag at all."""
    assert RUN_SH.exists(), f"missing launcher: {RUN_SH}"
    text = RUN_SH.read_text(encoding="utf-8")
    assert not run_sh_violations(text), "\n".join(run_sh_violations(text))


def test_root_makefile_forwards_operator_targets():
    """Root Makefile: sim-smoke and tui forward to tools/make.sh and are
    listed in .PHONY (without them `make tui` / `make sim-smoke` fail with
    "No rule to make target" even though tools/make.sh handles them)."""
    assert ROOT_MAKEFILE.exists(), f"missing root Makefile: {ROOT_MAKEFILE}"
    text = ROOT_MAKEFILE.read_text(encoding="utf-8")
    assert not root_makefile_violations(text), "\n".join(
        root_makefile_violations(text)
    )


# --- synthetic fixtures -------------------------------------------------------

GOOD_MAKE_SH = """
case "$cmd" in
  codegen)             gate codegen ;;
  sim-smoke)           gate sim ;;
  cal)                 gate cal ;;
  shell)               exec ./tools/run.sh ;;
  sim)
    exec env ARLBOT_NETWORK=host ./tools/run.sh \\
      build-tools/arlobot_sim --tcp 127.0.0.1:5760 --nvm-file /tmp/arlo-nvm.bin ;;
  tui)
    exec env ARLBOT_NETWORK=host ./tools/run.sh .venv/bin/arlo-tui --port 5760 ;;
esac
usage() {
  printf 'usage: tools/make.sh [ci|codegen|sim|sim-smoke|cal|shell|tui]\\n'
}
"""

BAD_MAKE_SH = [
    (
        GOOD_MAKE_SH.replace("sim-smoke)           gate sim", "sim)  gate sim").replace(
            "|sim|sim-smoke|", "|sim|"
        ),
        "the pre-bead state: bare `sim)` is the smoke alias",
    ),
    (
        GOOD_MAKE_SH.replace("sim-smoke)           gate sim", "sim-smoke)   gate cal"),
        "sim-smoke routed to the wrong gate step",
    ),
    (
        GOOD_MAKE_SH.replace(
            "ARLBOT_NETWORK=host ./tools/run.sh \\\n      build",
            "./tools/run.sh \\\n      build",
        ),
        "sim target without host networking (containers could not see each other)",
    ),
    (
        GOOD_MAKE_SH.replace("build-tools/arlobot_sim", "build-tools/arlobot_sim_fi"),
        "sim target running the wrong binary",
    ),
    (
        GOOD_MAKE_SH.replace(".venv/bin/arlo-tui", ".venv/bin/arlo"),
        "tui target running the plain CLI instead of arlo-tui",
    ),
    (
        GOOD_MAKE_SH.replace("|sim|sim-smoke|", "|sim-smoke|"),
        "usage printf missing the sim operator target",
    ),
    (
        GOOD_MAKE_SH.replace("|sim-smoke|", "|sim|"),
        "usage printf missing sim-smoke",
    ),
    (
        GOOD_MAKE_SH.replace("|shell|tui]", "|shell]"),
        "usage printf missing tui",
    ),
]

GOOD_RUN_SH = """
ttyopt=""
if [ -t 1 ]; then ttyopt="-it"; fi
ptraceopt=""
netopt=""
if [ -n "${ARLBOT_NETWORK:-}" ]; then netopt="--network $ARLBOT_NETWORK"; fi
exec "$cli" run --rm \\
  -w /work \\
  $ttyopt $ptraceopt $netopt \\
  "$image" "$@"
"""

BAD_RUN_SH = [
    (
        GOOD_RUN_SH.replace('netopt="--network $ARLBOT_NETWORK"', 'netopt="-t"'),
        "netopt not passing --network",
    ),
    (
        GOOD_RUN_SH.replace('netopt=""', 'netopt="--network host"'),
        "netopt defaults to host (CI behavior would change)",
    ),
    (
        GOOD_RUN_SH.replace("$ttyopt $ptraceopt $netopt", "$ttyopt $ptraceopt"),
        "$netopt never reaches the docker run line",
    ),
    (
        GOOD_RUN_SH.replace('[ -n "${ARLBOT_NETWORK:-}" ]', '[ -n "${SOMETHING:-}" ]'),
        "netopt guarded on the wrong variable",
    ),
]


def test_checker_accepts_compliant_make_sh():
    assert not make_sh_violations(GOOD_MAKE_SH)


def test_checker_rejects_non_compliant_make_sh():
    for text, label in BAD_MAKE_SH:
        assert make_sh_violations(text), f"checker must reject: {label}"


def test_checker_accepts_compliant_run_sh():
    assert not run_sh_violations(GOOD_RUN_SH)


def test_checker_rejects_non_compliant_run_sh():
    for text, label in BAD_RUN_SH:
        assert run_sh_violations(text), f"checker must reject: {label}"


def test_checker_flags_missing_targets_entirely():
    """A script with none of the required arms/flags is rejected (the
    checkers cannot silently pass deleted functionality)."""
    assert make_sh_violations('case "$cmd" in\n  ci) gate ;;\nesac\n')
    assert run_sh_violations('ttyopt=""\nexec docker run "$@"\n')


GOOD_MAKEFILE = """
.PHONY: ci build sim sim-smoke tui help
ci:
\t./tools/make.sh ci
sim:
\t./tools/make.sh sim
sim-smoke:
\t./tools/make.sh sim-smoke
tui:
\t./tools/make.sh tui
"""

BAD_MAKEFILE = [
    (
        GOOD_MAKEFILE.replace("sim-smoke:\n\t./tools/make.sh sim-smoke\n", ""),
        "no sim-smoke forwarding target (`make sim-smoke` unreachable from root)",
    ),
    (
        GOOD_MAKEFILE.replace("tui:\n\t./tools/make.sh tui\n", ""),
        "no tui forwarding target (`make tui` fails with 'No rule to make target')",
    ),
    (
        GOOD_MAKEFILE.replace(
            "sim-smoke:\n\t./tools/make.sh sim-smoke",
            "sim-smoke:\n    ./tools/make.sh sim-smoke",
        ),
        "space-indented recipe (make requires TAB)",
    ),
    (
        GOOD_MAKEFILE.replace("./tools/make.sh tui", "./tools/make.sh tui-x"),
        "tui forwards to the wrong command",
    ),
    (
        GOOD_MAKEFILE.replace(
            ".PHONY: ci build sim sim-smoke tui help", ".PHONY: ci build sim help"
        ),
        ".PHONY missing sim-smoke and tui",
    ),
]


def test_checker_accepts_compliant_root_makefile():
    assert not root_makefile_violations(GOOD_MAKEFILE)


def test_checker_rejects_non_compliant_root_makefile():
    for text, label in BAD_MAKEFILE:
        assert root_makefile_violations(text), f"checker must reject: {label}"
