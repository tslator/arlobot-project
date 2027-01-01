"""test_make_hw_targets.py — the hardware-in-the-loop bench verb contract
(bead arlobot-vi1x).

`make hw <platform> <device>` (e.g. `make hw psoc5 /dev/ttyACM1`) runs the
automatable bench checks from docs/runbooks/psoc5-core-integration.md
against a live board: the psoc_probe gate, the port-close fault re-query,
and the link RX timing continuity/eviction suite. The verb is generic on
purpose — porting to new hardware means adding a tools/hw_<platform>.sh
runner and a case arm in tools/make.sh, not a new make target.

The wiring spans four files, and each has a contract this gate pins:

  * tools/make.sh — an `hw)` dispatch arm: platform selects the runner,
    the device reaches the container via ARLOBOT_DEVICE, unknown platforms
    fail with a known-platforms message, and the usage printf lists hw.
  * tools/run.sh — ARLOBOT_DEVICE (unset default → no --device flag, so CI
    stays byte-identical) is validated by a POSIX case guard and reaches
    the CLI as exactly ONE quoted argument, same pattern as
    ARLOBOT_NETWORK (bead arlobot-4jd6.36).
  * Makefile — `hw:` forwards to tools/make.sh; the goals after `hw` are
    arguments, registered as no-op goals only when hw is the first goal,
    so every other invocation keeps make's unknown-target error.
  * tools/hw_psoc5.sh — the runner: gate → port-close re-query (with the
    >=10 s closed window) → link_rx_timing with JSON evidence.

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
HW_PSOC5_SH = REPO_ROOT / "tools" / "hw_psoc5.sh"
PSOC_PROBE = REPO_ROOT / "tools" / "psoc_probe.py"


def make_sh_violations(text: str) -> list[str]:
    """Reasons tools/make.sh fails the hw dispatch contract (empty = ok).

    The `hw)` arm contains a nested platform case (with its own ``;;``),
    so the checks scan the text from the arm start onward rather than a
    ``case_arm`` slice, which would stop at the first inner ``;;``.
    """
    violations: list[str] = []
    m = re.search(r"^[ \t]*hw\)[ \t]*", text, re.MULTILINE)
    if m is None:
        violations.append("no `hw)` dispatch arm (make hw <platform> <device>)")
    else:
        arm = text[m.end() :]
        if "psoc5)" not in arm:
            violations.append("`hw)` must have a psoc5 platform case")
        if "tools/hw_psoc5.sh" not in arm:
            violations.append("the psoc5 case must run tools/hw_psoc5.sh")
        if "ARLOBOT_DEVICE=" not in arm:
            violations.append(
                "`hw)` must pass the device via ARLOBOT_DEVICE (tools/run.sh knob)"
            )
        if "unknown hw platform" not in arm:
            violations.append("`hw)` must reject unknown platforms loudly")
    if not re.search(r"usage: tools/make\.sh \[[^\]]*\bhw\b", text):
        violations.append("usage printf does not list `hw`")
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
    """Reasons the root Makefile fails the hw forwarding contract (empty = ok)."""
    violations: list[str] = []
    if not re.search(r"^hw:[ \t]*$", text, re.MULTILINE):
        violations.append("root Makefile has no `hw:` target")
    elif not re.search(
        r"^hw:[ \t]*$\n\t\./tools/make\.sh hw \$\(HW_ARGS\)[ \t]*$",
        text,
        re.MULTILINE,
    ):
        violations.append(
            "`hw:` must forward to `./tools/make.sh hw $(HW_ARGS)` "
            "on a TAB-indented recipe line"
        )
    m = re.search(r"^\.PHONY:[ \t]*(.*)$", text, re.MULTILINE)
    if m is None or "hw" not in m.group(1).split():
        violations.append("`.PHONY` does not list `hw`")
    # The extra goals (platform, device) must be registered as no-op goals,
    # but only when hw is the FIRST goal — otherwise `make build test` would
    # silently swallow `test`.
    if "ifeq ($(firstword $(MAKECMDGOALS)),hw)" not in text:
        violations.append(
            "hw argument goals must be scoped with "
            "`ifeq ($(firstword $(MAKECMDGOALS)),hw)` so other invocations "
            "keep make's unknown-target error"
        )
    if "$(eval $(HW_ARGS):;@:)" not in text:
        violations.append("hw arguments are not registered as no-op goals")
    return violations


def hw_runner_violations(text: str) -> list[str]:
    """Reasons tools/hw_psoc5.sh fails the bench-suite contract (empty = ok)."""
    violations: list[str] = []
    if not text.startswith("#!/bin/sh"):
        violations.append("tools/hw_psoc5.sh must be POSIX sh (like the other tools)")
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


def test_make_sh_hw_dispatch():
    assert MAKE_SH.exists(), f"missing command definition: {MAKE_SH}"
    text = MAKE_SH.read_text(encoding="utf-8")
    assert not make_sh_violations(text), "\n".join(make_sh_violations(text))


def test_run_sh_device_passthrough():
    assert RUN_SH.exists(), f"missing launcher: {RUN_SH}"
    text = RUN_SH.read_text(encoding="utf-8")
    assert not run_sh_violations(text), "\n".join(run_sh_violations(text))


def test_root_makefile_hw_target():
    assert ROOT_MAKEFILE.exists(), f"missing root Makefile: {ROOT_MAKEFILE}"
    text = ROOT_MAKEFILE.read_text(encoding="utf-8")
    assert not root_makefile_violations(text), "\n".join(root_makefile_violations(text))


def test_hw_psoc5_runner():
    assert HW_PSOC5_SH.exists(), f"missing bench runner: {HW_PSOC5_SH}"
    text = HW_PSOC5_SH.read_text(encoding="utf-8")
    assert not hw_runner_violations(text), "\n".join(hw_runner_violations(text))


def test_psoc_probe_has_faultcheck_verb():
    """The port-close re-query needs a pass/fail exit code (the `fault` verb
    only prints), so psoc_probe must carry the faultcheck verb the runner
    calls."""
    text = PSOC_PROBE.read_text(encoding="utf-8")
    assert 'verb == "faultcheck"' in text
    assert "active=0 latched=0" in text


# --- synthetic fixtures -------------------------------------------------------

GOOD_MAKE_SH = """
case "$cmd" in
  shell)               exec ./tools/run.sh ;;
  hw)
    platform="${1:-}"
    device="${2:-}"
    case "$platform" in
      psoc5)
        exec env ARLOBOT_DEVICE="$device" ./tools/run.sh \\
          sh tools/hw_psoc5.sh "$device" ;;
      *)
        echo "ERROR: unknown hw platform '$platform' (known: psoc5)" >&2
        exit 2 ;;
    esac ;;
esac
usage() {
  printf 'usage: tools/make.sh [ci|shell|hw <platform> <device>]\\n'
}
"""

BAD_MAKE_SH = [
    (
        GOOD_MAKE_SH.replace("  hw)", "  hw-x)"),
        "no hw dispatch arm",
    ),
    (
        GOOD_MAKE_SH.replace("tools/hw_psoc5.sh", "tools/hw_other.sh"),
        "psoc5 routed to the wrong runner",
    ),
    (
        GOOD_MAKE_SH.replace("ARLOBOT_DEVICE=", "SOMETHING="),
        "device not passed via ARLOBOT_DEVICE",
    ),
    (
        GOOD_MAKE_SH.replace("unknown hw platform", "unknown thing"),
        "unknown platforms not reported against hw",
    ),
    (
        GOOD_MAKE_SH.replace("|hw <platform> <device>]", "]"),
        "usage printf missing hw",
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
.PHONY: ci hw help
ifeq ($(firstword $(MAKECMDGOALS)),hw)
HW_ARGS := $(wordlist 2,$(words $(MAKECMDGOALS)),$(MAKECMDGOALS))
ifneq ($(HW_ARGS),)
$(eval $(HW_ARGS):;@:)
endif
endif
ci:
\t./tools/make.sh ci
hw:
\t./tools/make.sh hw $(HW_ARGS)
"""

BAD_MAKEFILE = [
    (
        GOOD_MAKEFILE.replace("hw:\n\t./tools/make.sh hw $(HW_ARGS)\n", ""),
        "no hw target",
    ),
    (
        GOOD_MAKEFILE.replace("./tools/make.sh hw $(HW_ARGS)", "./tools/make.sh hw"),
        "hw forwards without the argument list",
    ),
    (
        GOOD_MAKEFILE.replace("hw:\n\t./tools/make.sh", "hw:\n    ./tools/make.sh"),
        "space-indented recipe (make requires TAB)",
    ),
    (
        GOOD_MAKEFILE.replace(".PHONY: ci hw help", ".PHONY: ci help"),
        ".PHONY missing hw",
    ),
    (
        GOOD_MAKEFILE.replace("ifeq ($(firstword $(MAKECMDGOALS)),hw)", "ifeq (x,y)"),
        "argument-goal registration not scoped to hw-first invocations",
    ),
    (
        GOOD_MAKEFILE.replace("$(eval $(HW_ARGS):;@:)", ""),
        "arguments never registered as no-op goals",
    ),
]

GOOD_RUNNER = """\
#!/bin/sh
set -eu
dev="${1:-}"
.venv/bin/python tools/psoc_probe.py "$dev" gate 5
sleep 12
.venv/bin/python tools/psoc_probe.py "$dev" faultcheck
.venv/bin/python scripts/link_rx_timing.py --port "$dev" --json build/evidence.json
"""

BAD_RUNNER = [
    (GOOD_RUNNER.replace("#!/bin/sh", "#!/usr/bin/env bash"), "not POSIX sh shebang"),
    (GOOD_RUNNER.replace("psoc_probe.py", "other_tool.py"), "no psoc_probe gate step"),
    (GOOD_RUNNER.replace("faultcheck", "hello"), "no faultcheck re-query"),
    (GOOD_RUNNER.replace("sleep 12", "sleep 2"), "closed-port window below 10 s"),
    (
        GOOD_RUNNER.replace(" --json build/evidence.json", ""),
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


def test_checker_accepts_compliant_runner():
    assert not hw_runner_violations(GOOD_RUNNER)


def test_checker_rejects_non_compliant_runner():
    for text, label in BAD_RUNNER:
        assert hw_runner_violations(text), f"checker must reject: {label}"
