"""test_run_sh_network.py — tools/run.sh must validate ARLOBOT_NETWORK and
pass it as exactly ONE argument (bead arlobot-4jd6.36).

Historically run.sh expanded a single ``netopt`` string UNQUOTED on the
``docker run`` exec line, so ``ARLOBOT_NETWORK="host --privileged"`` word-split
into multiple container-CLI arguments and an option-like value such as
``--privileged`` became its own option (argument injection). The value must
now be validated before the container CLI is invoked — a single safe token
(``[a-zA-Z0-9_.:/-]``, no leading ``-`` or ``.``, a colon only in the
documented ``container:<name>`` form) — and passed as one argument regardless
of content. The unset/empty default stays byte-identical: no ``--network``
flag at all, so CI is untouched.

Unlike the grep gates (test_run_sh_tty.py), this drives tools/run.sh for real
with a STUB container CLI, so it needs no docker daemon: the stub prints a
benign ``info`` line and echoes each ``run`` argument on its own line. The
stub also drops a marker file when invoked, so a rejected run can be proven
to never have reached the CLI.
"""

from __future__ import annotations

import os
import subprocess
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
RUN_SH = REPO_ROOT / "tools" / "run.sh"

# Written by the stub as its first action on `run ...` — proves the CLI was
# (or was not) invoked even when stdout is empty.
MARKER_ENV = "ARLOBOT_STUB_MARKER"

STUB_CLI = """#!/bin/sh
case "$1" in
  info)
    printf 'Stub Container Engine (no rootless here)\\n'
    exit 0
    ;;
  run)
    shift
    printf 'invoked\\n' > "$ARLOBOT_STUB_MARKER"
    for arg in "$@"; do
      printf '%s\\n' "$arg"
    done
    exit 0
    ;;
esac
exit 0
"""


def _run_run_sh(
    tmp_path: Path, network: str | None
) -> tuple[subprocess.CompletedProcess[str], Path]:
    """Invoke tools/run.sh with a stub container CLI; return the result and
    the stub's marker path (present only if the stub's `run` ran)."""
    stub = tmp_path / "stub-cli"
    stub.write_text(STUB_CLI, encoding="utf-8")
    stub.chmod(0o755)
    marker = tmp_path / "stub-invoked"
    env = {
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        "HOME": "/tmp",
        # Deterministic host-path branch (no OPENCODE refusal, no guessing).
        "OPENCODE_WORKSPACE_HOST_PATH": str(REPO_ROOT),
        "ARLOBOT_CONTAINER_CLI": str(stub),
        MARKER_ENV: str(marker),
    }
    if network is not None:
        env["ARLOBOT_NETWORK"] = network
    result = subprocess.run(
        [str(RUN_SH), "true"],
        check=False,
        cwd=REPO_ROOT,
        env=env,
        capture_output=True,
        text=True,
        timeout=60,
    )
    return result, marker


def _stub_argv(result: subprocess.CompletedProcess[str]) -> list[str]:
    """Arguments the stub received for `run` (argv[0] excluded by the stub)."""
    return result.stdout.splitlines()


def test_forwarded_configuration_uses_arlobot_prefix(tmp_path: Path) -> None:
    result, marker = _run_run_sh(tmp_path, None)
    assert result.returncode == 0, result.stderr
    assert marker.exists()
    argv = _stub_argv(result)
    forwarded = [argv[i + 1] for i, arg in enumerate(argv[:-1]) if arg == "-e"]
    assert forwarded == [
        "HOME=/tmp",
        "ARLOBOT_BUILD_DIR",
        "ARLOBOT_TOOL_PREFERENCE",
        "ARLOBOT_BUILD_JOBS",
        "ARLOBOT_TEST_JOBS",
        "ARLOBOT_PYTEST_JOBS",
    ]


VALID_VALUES = [
    "host",
    "bridge",
    "none",
    "my-net.v1",
    "0123456789ab",  # hex network id
    "container:abc123",  # documented container:<name> form
]


@pytest.mark.parametrize("value", VALID_VALUES)
def test_valid_network_passes_as_one_argument(tmp_path: Path, value: str) -> None:
    """A valid ARLOBOT_NETWORK reaches the CLI as `--network` followed by
    EXACTLY that value as one argument — never split into extra arguments."""
    result, marker = _run_run_sh(tmp_path, value)
    assert result.returncode == 0, result.stderr
    assert marker.exists(), "stub CLI was not invoked"
    argv = _stub_argv(result)
    assert argv.count("--network") == 1
    idx = argv.index("--network")
    assert argv[idx + 1] == value
    # No argument derived from word-splitting the value.
    assert not [a for a in argv if " " in a]


REJECTED_VALUES = [
    "host --privileged",  # whitespace injection (the confirmed exploit)
    "--privileged",  # option-like value
    "net;rm -rf /",  # shell metacharacters + whitespace
    "net$(x)",  # command substitution characters
    "container:",  # colon form with empty name
    "a:b:c",  # colon outside the container:<name> form
]


@pytest.mark.parametrize("value", REJECTED_VALUES)
def test_invalid_network_fails_before_cli(tmp_path: Path, value: str) -> None:
    """An invalid ARLOBOT_NETWORK fails explicitly before the container CLI
    is invoked: non-zero exit, stderr names the variable, stub never runs."""
    result, marker = _run_run_sh(tmp_path, value)
    assert result.returncode != 0, f"value {value!r} must be rejected"
    assert "ARLOBOT_NETWORK" in result.stderr
    assert "invalid value" in result.stderr
    assert not marker.exists(), "container CLI must not be invoked"
    assert result.stdout == ""


def test_empty_network_keeps_default_path(tmp_path: Path) -> None:
    """ARLOBOT_NETWORK="" (set but empty) keeps the default path exactly as
    before: the CLI runs and no --network flag appears anywhere."""
    result, marker = _run_run_sh(tmp_path, "")
    assert result.returncode == 0, result.stderr
    assert marker.exists(), "stub CLI was not invoked"
    argv = _stub_argv(result)
    assert "--network" not in argv


def test_unset_network_keeps_default_path(tmp_path: Path) -> None:
    """Unset ARLOBOT_NETWORK (the CI default) passes no --network flag."""
    result, marker = _run_run_sh(tmp_path, None)
    assert result.returncode == 0, result.stderr
    assert marker.exists(), "stub CLI was not invoked"
    assert "--network" not in _stub_argv(result)
