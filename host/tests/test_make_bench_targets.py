"""test_make_bench_targets.py — the bench verb contract
(bead arlobot-vi1x, renamed from `hw` by bead arlobot-ofpj).

`make bench <platform> [device]` (e.g. `make bench psoc5 /dev/ttyACM1`,
`make bench sim`) runs the bench suite against a platform. The psoc5
runner performs the automatable checks from
docs/runbooks/psoc5-core-integration.md: the psoc_probe gate, the
port-close fault re-query, and the link RX timing continuity/eviction
suite. The sim runner runs the same shared series over TCP against
arlobot_sim, printing explicit SKIP lines for the psoc5-only steps so
the parity delta is auditable. The verb is generic on purpose — porting
to new hardware means adding a tools/bench_<platform>.sh runner and a
case arm in tools/make.sh, not a new make target.

The wiring spans five files, and each has a contract this gate pins:

  * tools/make.sh — a `bench)` dispatch arm: platform selects the runner,
    the device reaches the container via ARLOBOT_DEVICE, unknown platforms
    fail with a known-platforms message, and the usage printf lists bench.
  * tools/run.sh — ARLOBOT_DEVICE (unset default → no --device flag, so CI
    stays byte-identical) is validated by a POSIX case guard and reaches
    the CLI as exactly ONE quoted argument, same pattern as
    ARLOBOT_NETWORK (bead arlobot-4jd6.36).
  * Makefile — `bench:` forwards to tools/make.sh; the goals after `bench`
    are arguments, registered as no-op goals only when bench is the first
    goal, so every other invocation keeps make's unknown-target error.
  * tools/bench_psoc5.sh — the board runner: gate → port-close re-query
    (with the >=10 s closed window) → link_rx_timing with JSON evidence.
  * tools/bench_sim.sh — the sim runner: starts arlobot_sim itself on a
    free loopback port with a fresh NVM and trap cleanup, prints SKIP
    lines for the psoc5-only steps, runs link_rx_timing over --tcp with
    sim-prefixed JSON evidence.

The rename was a clean break (no `hw` alias), so this gate also guards
that no `hw` verb remnants survive.

Source grep gate (same pattern as test_make_sh_operator_targets.py): it
runs everywhere, no daemon or board needed; synthetic fixtures pin the
checkers so they cannot be silently weakened.
"""

from __future__ import annotations

import re
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
MAKE_SH = REPO_ROOT / "tools" / "make.sh"
RUN_SH = REPO_ROOT / "tools" / "run.sh"
ROOT_MAKEFILE = REPO_ROOT / "Makefile"
BENCH_PSOC5_SH = REPO_ROOT / "tools" / "bench_psoc5.sh"
BENCH_SIM_SH = REPO_ROOT / "tools" / "bench_sim.sh"
PSOC_PROBE = REPO_ROOT / "tools" / "psoc_probe.py"


def make_sh_violations(text: str) -> list[str]:
    """Reasons tools/make.sh fails the bench dispatch contract (empty = ok).

    The `bench)` arm contains a nested platform case (with its own ``;;``),
    so the checks scan the text from the arm start onward rather than a
    ``case_arm`` slice, which would stop at the first inner ``;;``.
    """
    violations: list[str] = []
    m = re.search(r"^[ \t]*bench\)[ \t]*", text, re.MULTILINE)
    if m is None:
        violations.append("no `bench)` dispatch arm (make bench <platform> [device])")
    else:
        arm = text[m.end() :]
        if not re.search(r"^[ \t]*psoc5\)", arm, re.MULTILINE):
            violations.append("`bench)` must have a psoc5 platform case")
        if "tools/bench_psoc5.sh" not in arm:
            violations.append("the psoc5 case must run tools/bench_psoc5.sh")
        if not re.search(r"^[ \t]*sim\)", arm, re.MULTILINE):
            violations.append("`bench)` must have a sim platform case")
        if "tools/bench_sim.sh" not in arm:
            violations.append("the sim case must run tools/bench_sim.sh")
        if "ARLOBOT_DEVICE=" not in arm:
            violations.append(
                "`bench)` must pass the device via ARLOBOT_DEVICE (tools/run.sh knob)"
            )
        if "unknown bench platform" not in arm:
            violations.append("`bench)` must reject unknown platforms loudly")
    if not re.search(r"usage: tools/make\.sh \[[^\]]*\bbench\b", text):
        violations.append("usage printf does not list `bench`")
    return violations


def run_sh_violations(text: str) -> list[str]:
    """Reasons tools/run.sh fails the ARLOBOT_DEVICE contract (empty = ok)."""
    violations: list[str] = []
    for var in ("devopt1", "devopt2"):
        if not re.search(rf'^{var}=""$', text, re.MULTILINE):
            violations.append(
                f'tools/run.sh must default `{var}=""` so the unset path '
                "passes no --device flag (CI behavior byte-identical)"
            )
    if not re.search(r"case\s+\$?\{?ARLOBOT_DEVICE\}?\s+in\b", text):
        violations.append(
            "tools/run.sh must validate ARLOBOT_DEVICE with a POSIX `case` "
            "guard before invoking the container CLI"
        )
    if "ERROR: ARLOBOT_DEVICE: invalid value" not in text:
        violations.append(
            "tools/run.sh must reject invalid ARLOBOT_DEVICE values loudly "
            "(`ERROR: ARLOBOT_DEVICE: invalid value ...` on stderr, exit 1)"
        )
    if not re.search(
        r'\$\{devopt1:\+"\$devopt1"\}\s+\$\{devopt2:\+"\$devopt2"\}', text
    ):
        violations.append(
            "tools/run.sh must pass the device as exactly one quoted "
            "argument on the exec line "
            '(`${devopt1:+"$devopt1"} ${devopt2:+"$devopt2"}`)'
        )
    if re.search(r"\$devopt\b", text) or "${devopt}" in text:
        violations.append(
            "tools/run.sh must not expand an unquoted $devopt string: it "
            "word-splits ARLOBOT_DEVICE into extra container-CLI arguments "
            "(argument injection, same rule as ARLOBOT_NETWORK)"
        )
    return violations


def root_makefile_violations(text: str) -> list[str]:
    """Reasons the root Makefile fails the bench forwarding contract (empty = ok)."""
    violations: list[str] = []
    if not re.search(r"^bench:[ \t]*$", text, re.MULTILINE):
        violations.append("root Makefile has no `bench:` target")
    elif not re.search(
        r"^bench:[ \t]*$\n\t\./tools/make\.sh bench \$\(BENCH_ARGS\)[ \t]*$",
        text,
        re.MULTILINE,
    ):
        violations.append(
            "`bench:` must forward to `./tools/make.sh bench $(BENCH_ARGS)` "
            "on a TAB-indented recipe line"
        )
    m = re.search(r"^\.PHONY:[ \t]*(.*)$", text, re.MULTILINE)
    if m is None or "bench" not in m.group(1).split():
        violations.append("`.PHONY` does not list `bench`")
    # The extra goals (platform, device) must be registered as no-op goals,
    # but only when bench is the FIRST goal — otherwise `make build test`
    # would silently swallow `test`.
    if "ifeq ($(firstword $(MAKECMDGOALS)),bench)" not in text:
        violations.append(
            "bench argument goals must be scoped with "
            "`ifeq ($(firstword $(MAKECMDGOALS)),bench)` so other invocations "
            "keep make's unknown-target error"
        )
    if "$(eval $(BENCH_ARGS):;@:)" not in text:
        violations.append("bench arguments are not registered as no-op goals")
    return violations


def psoc5_runner_violations(text: str) -> list[str]:
    """Reasons tools/bench_psoc5.sh fails the bench-suite contract (empty = ok)."""
    violations: list[str] = []
    if not text.startswith("#!/bin/sh"):
        violations.append(
            "tools/bench_psoc5.sh must be POSIX sh (like the other tools)"
        )
    if "psoc_probe.py" not in text or "gate" not in text:
        violations.append("runner must run the psoc_probe gate step")
    if "faultcheck" not in text:
        violations.append(
            "runner must do the port-close fault re-query (psoc_probe faultcheck)"
        )
    if not re.search(r"sleep\s+1[0-9]", text):
        violations.append(
            "runner must wait >=10 s with the port closed before the re-query "
            "(LOOP_OVERRUN latch window, runbook psoc5-core-integration)"
        )
    if "link_rx_timing.py" not in text or "--json" not in text:
        violations.append(
            "runner must run scripts/link_rx_timing.py with --json evidence"
        )
    return violations


def sim_runner_violations(text: str) -> list[str]:
    """Reasons tools/bench_sim.sh fails the sim parity contract (empty = ok).

    The sim runner must be self-contained (it starts and stops the sim
    itself), keep the shared step (link_rx_timing over --tcp with sim-
    prefixed evidence), and make the parity delta auditable with explicit
    SKIP lines for the psoc5-only steps.
    """
    violations: list[str] = []
    if not text.startswith("#!/bin/sh"):
        violations.append("tools/bench_sim.sh must be POSIX sh (like the other tools)")
    if "arlobot_sim" not in text or "--tcp" not in text:
        violations.append("runner must start arlobot_sim with --tcp")
    if not re.search(r"\btrap\b", text):
        violations.append(
            "runner must trap EXIT/INT/TERM so the sim process and its NVM "
            "temp file never outlive the run"
        )
    if "link_rx_timing.py" not in text or "--json" not in text:
        violations.append(
            "runner must run scripts/link_rx_timing.py with --json evidence"
        )
    if "link_rx_timing-sim-" not in text:
        violations.append(
            "evidence file must be sim-prefixed (link_rx_timing-sim-*.json) "
            "so sim runs can never masquerade as board evidence"
        )
    if text.count("SKIP") < 2:
        violations.append(
            "the psoc5-only steps (probe gate, port-close re-query) must "
            "print explicit SKIP lines so the parity delta is auditable"
        )
    return violations


def test_make_sh_bench_dispatch():
    assert MAKE_SH.exists(), f"missing command definition: {MAKE_SH}"
    text = MAKE_SH.read_text(encoding="utf-8")
    assert not make_sh_violations(text), "\n".join(make_sh_violations(text))


def test_run_sh_device_passthrough():
    assert RUN_SH.exists(), f"missing launcher: {RUN_SH}"
    text = RUN_SH.read_text(encoding="utf-8")
    assert not run_sh_violations(text), "\n".join(run_sh_violations(text))


def test_root_makefile_bench_target():
    assert ROOT_MAKEFILE.exists(), f"missing root Makefile: {ROOT_MAKEFILE}"
    text = ROOT_MAKEFILE.read_text(encoding="utf-8")
    assert not root_makefile_violations(text), "\n".join(root_makefile_violations(text))


def test_bench_psoc5_runner():
    assert BENCH_PSOC5_SH.exists(), f"missing bench runner: {BENCH_PSOC5_SH}"
    text = BENCH_PSOC5_SH.read_text(encoding="utf-8")
    assert not psoc5_runner_violations(text), "\n".join(psoc5_runner_violations(text))


def test_bench_sim_runner():
    assert BENCH_SIM_SH.exists(), f"missing bench runner: {BENCH_SIM_SH}"
    text = BENCH_SIM_SH.read_text(encoding="utf-8")
    assert not sim_runner_violations(text), "\n".join(sim_runner_violations(text))


def test_psoc_probe_has_faultcheck_verb():
    """The port-close re-query needs a pass/fail exit code (the `fault` verb
    only prints), so psoc_probe must carry the faultcheck verb the runner
    calls."""
    text = PSOC_PROBE.read_text(encoding="utf-8")
    assert 'verb == "faultcheck"' in text
    assert "active=0 latched=0" in text


def test_no_hw_verb_remnants():
    """The hw → bench rename was a clean break (bead arlobot-ofpj): no
    alias, no stale references in the wiring files."""
    assert not (
        REPO_ROOT / "tools" / "hw_psoc5.sh"
    ).exists(), "tools/hw_psoc5.sh must not survive the rename"
    make_text = MAKE_SH.read_text(encoding="utf-8")
    assert not re.search(
        r"^[ \t]*hw\)", make_text, re.MULTILINE
    ), "tools/make.sh still has an `hw)` dispatch arm"
    makefile_text = ROOT_MAKEFILE.read_text(encoding="utf-8")
    assert not re.search(
        r"^hw:", makefile_text, re.MULTILINE
    ), "root Makefile still has an `hw:` target"


# --- synthetic fixtures -------------------------------------------------------

GOOD_MAKE_SH = """
case "$cmd" in
  shell)               exec ./tools/run.sh ;;
  bench)
    platform="${1:-}"
    device="${2:-}"
    case "$platform" in
      psoc5)
        exec env ARLOBOT_DEVICE="$device" ./tools/run.sh \\
          sh tools/bench_psoc5.sh "$device" ;;
      sim)
        exec ./tools/run.sh sh tools/bench_sim.sh ;;
      *)
        echo "ERROR: unknown bench platform '$platform' (known: psoc5, sim)" >&2
        exit 2 ;;
    esac ;;
esac
usage() {
  printf 'usage: tools/make.sh [ci|shell|bench <platform> [device]]\\n'
}
"""

BAD_MAKE_SH = [
    (
        GOOD_MAKE_SH.replace("  bench)", "  bench-x)"),
        "no bench dispatch arm",
    ),
    (
        GOOD_MAKE_SH.replace("tools/bench_psoc5.sh", "tools/bench_other.sh"),
        "psoc5 routed to the wrong runner",
    ),
    (
        GOOD_MAKE_SH.replace("tools/bench_sim.sh", "tools/bench_other.sh"),
        "sim routed to the wrong runner",
    ),
    (
        GOOD_MAKE_SH.replace("      sim)", "      sim-x)"),
        "no sim platform case",
    ),
    (
        GOOD_MAKE_SH.replace("ARLOBOT_DEVICE=", "SOMETHING="),
        "device not passed via ARLOBOT_DEVICE",
    ),
    (
        GOOD_MAKE_SH.replace("unknown bench platform", "unknown thing"),
        "unknown platforms not reported against bench",
    ),
    (
        GOOD_MAKE_SH.replace("|bench <platform> [device]]", "]"),
        "usage printf missing bench",
    ),
]

GOOD_RUN_SH = """
devopt1=""
devopt2=""
if [ -n "${ARLOBOT_DEVICE:-}" ]; then
  case $ARLOBOT_DEVICE in
    -* | *[!a-zA-Z0-9/._-]*)
      printf "ERROR: ARLOBOT_DEVICE: invalid value '%s'\\n" "$ARLOBOT_DEVICE" >&2
      exit 1 ;;
  esac
  devopt1="--device"
  devopt2="$ARLOBOT_DEVICE:$ARLOBOT_DEVICE"
fi
exec "$cli" run --rm \\
  -w /work \\
  ${devopt1:+"$devopt1"} ${devopt2:+"$devopt2"} \\
  "$image" "$@"
"""

BAD_RUN_SH = [
    (
        GOOD_RUN_SH.replace('devopt1=""', 'devopt1="--device"'),
        "devopt1 defaults non-empty (CI would always get --device)",
    ),
    (
        GOOD_RUN_SH.replace("case $ARLOBOT_DEVICE in", "case $SOMETHING in"),
        "validation guard checks the wrong variable",
    ),
    (
        GOOD_RUN_SH.replace(
            "ERROR: ARLOBOT_DEVICE: invalid value", "ERROR: something else"
        ),
        "validation failure not reported against ARLOBOT_DEVICE",
    ),
    (
        GOOD_RUN_SH.replace(
            '${devopt1:+"$devopt1"} ${devopt2:+"$devopt2"}',
            "${devopt1:+$devopt1} ${devopt2:+$devopt2}",
        ),
        "device value expanded unquoted (word-splitting reintroduced)",
    ),
    (
        GOOD_RUN_SH.replace('${devopt1:+"$devopt1"} ${devopt2:+"$devopt2"}', "$devopt"),
        "unquoted $devopt string (argument injection)",
    ),
]

GOOD_MAKEFILE = """
.PHONY: ci bench help
ifeq ($(firstword $(MAKECMDGOALS)),bench)
BENCH_ARGS := $(wordlist 2,$(words $(MAKECMDGOALS)),$(MAKECMDGOALS))
ifneq ($(BENCH_ARGS),)
$(eval $(BENCH_ARGS):;@:)
endif
endif
ci:
\t./tools/make.sh ci
bench:
\t./tools/make.sh bench $(BENCH_ARGS)
"""

BAD_MAKEFILE = [
    (
        GOOD_MAKEFILE.replace("bench:\n\t./tools/make.sh bench $(BENCH_ARGS)\n", ""),
        "no bench target",
    ),
    (
        GOOD_MAKEFILE.replace(
            "./tools/make.sh bench $(BENCH_ARGS)", "./tools/make.sh bench"
        ),
        "bench forwards without the argument list",
    ),
    (
        GOOD_MAKEFILE.replace(
            "bench:\n\t./tools/make.sh", "bench:\n    ./tools/make.sh"
        ),
        "space-indented recipe (make requires TAB)",
    ),
    (
        GOOD_MAKEFILE.replace(".PHONY: ci bench help", ".PHONY: ci help"),
        ".PHONY missing bench",
    ),
    (
        GOOD_MAKEFILE.replace(
            "ifeq ($(firstword $(MAKECMDGOALS)),bench)", "ifeq (x,y)"
        ),
        "argument-goal registration not scoped to bench-first invocations",
    ),
    (
        GOOD_MAKEFILE.replace("$(eval $(BENCH_ARGS):;@:)", ""),
        "arguments never registered as no-op goals",
    ),
]

GOOD_PSOC5_RUNNER = """\
#!/bin/sh
set -eu
dev="${1:-}"
.venv/bin/python tools/psoc_probe.py "$dev" gate 5
sleep 12
.venv/bin/python tools/psoc_probe.py "$dev" faultcheck
.venv/bin/python scripts/link_rx_timing.py --port "$dev" --json build/evidence.json
"""

BAD_PSOC5_RUNNER = [
    (
        GOOD_PSOC5_RUNNER.replace("#!/bin/sh", "#!/usr/bin/env bash"),
        "not POSIX sh shebang",
    ),
    (
        GOOD_PSOC5_RUNNER.replace("psoc_probe.py", "other_tool.py"),
        "no psoc_probe gate step",
    ),
    (GOOD_PSOC5_RUNNER.replace("faultcheck", "hello"), "no faultcheck re-query"),
    (GOOD_PSOC5_RUNNER.replace("sleep 12", "sleep 2"), "closed-port window below 10 s"),
    (
        GOOD_PSOC5_RUNNER.replace(" --json build/evidence.json", ""),
        "link_rx_timing without JSON evidence",
    ),
]

GOOD_SIM_RUNNER = """\
#!/bin/sh
set -eu
nvm=$(mktemp); trap 'kill $sim 2>/dev/null || true; rm -f "$nvm"' EXIT INT TERM
build-tools/arlobot_sim --tcp "127.0.0.1:$port" --nvm-file "$nvm" &
sim=$!
echo "  SKIP (psoc5-only: probe gate)"
echo "  SKIP (psoc5-only: port-close re-query)"
.venv/bin/python scripts/link_rx_timing.py --tcp "127.0.0.1:$port" \\
  --json build/link_rx_timing-sim-$(date +%Y%m%d).json
"""

BAD_SIM_RUNNER = [
    (
        GOOD_SIM_RUNNER.replace("#!/bin/sh", "#!/usr/bin/env bash"),
        "not POSIX sh shebang",
    ),
    (GOOD_SIM_RUNNER.replace("arlobot_sim", "other_sim"), "does not start arlobot_sim"),
    (GOOD_SIM_RUNNER.replace("trap", "trapx"), "no trap cleanup"),
    (
        GOOD_SIM_RUNNER.replace("link_rx_timing-sim-", "link_rx_timing-hw-"),
        "evidence not sim-prefixed (could masquerade as board evidence)",
    ),
    (
        GOOD_SIM_RUNNER.replace(
            'echo "  SKIP (psoc5-only: port-close re-query)"\n', ""
        ),
        "parity delta not auditable (missing SKIP line)",
    ),
    (
        GOOD_SIM_RUNNER.replace(
            "  --json build/link_rx_timing-sim-$(date +%Y%m%d).json\n", ""
        ),
        "link_rx_timing without JSON evidence",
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


def test_checker_accepts_compliant_root_makefile():
    assert not root_makefile_violations(GOOD_MAKEFILE)


def test_checker_rejects_non_compliant_root_makefile():
    for text, label in BAD_MAKEFILE:
        assert root_makefile_violations(text), f"checker must reject: {label}"


def test_checker_accepts_compliant_psoc5_runner():
    assert not psoc5_runner_violations(GOOD_PSOC5_RUNNER)


def test_checker_rejects_non_compliant_psoc5_runner():
    for text, label in BAD_PSOC5_RUNNER:
        assert psoc5_runner_violations(text), f"checker must reject: {label}"


def test_checker_accepts_compliant_sim_runner():
    assert not sim_runner_violations(GOOD_SIM_RUNNER)


def test_checker_rejects_non_compliant_sim_runner():
    for text, label in BAD_SIM_RUNNER:
        assert sim_runner_violations(text), f"checker must reject: {label}"
