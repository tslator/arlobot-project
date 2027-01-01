"""test_cli_e2e.py — scripted ``arlo`` session against the built sim (H1).

The core acceptance evidence for repo-plan §7 H1: spawn ``arlobot_sim``
(S1) on a loopback port and drive every v1 verb through the real CLI
entry point — ``hello``, ``ping``, ``status`` stream, ``mode``
transitions, ``cmd`` (cmd_vel on the plant), ``estop`` latch semantics,
``estop-clear`` — asserting the frozen exit-code classes (cal §9) at
each step. The estop/mode behavior under test is the committed E3 FSM.

Skips when the sim binary is not built; ``tools/ci.sh`` builds the
firmware (step 3) before running pytest (step 4), and ``ARLOBOT_SIM``
overrides the binary path.
"""

from __future__ import annotations

import os
import pathlib
import re
import socket
import subprocess
import sys
import time
from collections.abc import Iterator

import pytest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
CLI_MODULE = ["-m", "arlobot.cli"]
# Gap between one-shot CLI invocations: the sim is single-client and must
# observe the previous socket's EOF before the next HELLO connects.
INTER_VERB_S = 0.15


def find_sim_binary() -> pathlib.Path | None:
    """Use an explicitly selected simulator or build before searching build trees."""
    explicit = os.environ.get("ARLOBOT_SIM")
    build_dir = os.environ.get("ARLOBOT_BUILD_DIR")
    if explicit:
        source = "ARLOBOT_SIM"
        binary = pathlib.Path(explicit)
    elif build_dir:
        source = "ARLOBOT_BUILD_DIR"
        binary = REPO_ROOT / build_dir / "arlobot_sim"
    else:
        return next(
            (
                c
                for c in sorted(REPO_ROOT.glob("build*/arlobot_sim"))
                if c.is_file() and os.access(c, os.X_OK)
            ),
            None,
        )
    if not binary.is_file() or not os.access(binary, os.X_OK):
        raise RuntimeError(
            f"{source} selects a missing or non-executable simulator: {binary}"
        )
    return binary


def test_find_sim_binary_uses_configured_build(
    tmp_path: pathlib.Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    stale = tmp_path / "build-a" / "arlobot_sim"
    current = tmp_path / "build-z" / "arlobot_sim"
    for binary in (stale, current):
        binary.parent.mkdir()
        binary.write_bytes(b"")
        binary.chmod(0o755)
    monkeypatch.setattr(sys.modules[__name__], "REPO_ROOT", tmp_path)
    monkeypatch.delenv("ARLOBOT_SIM", raising=False)
    monkeypatch.setenv("ARLOBOT_BUILD_DIR", "build-z")
    assert find_sim_binary() == current
    monkeypatch.setenv("ARLOBOT_SIM", str(stale))
    assert find_sim_binary() == stale
    stale.chmod(0o644)
    with pytest.raises(RuntimeError, match="ARLOBOT_SIM"):
        find_sim_binary()


@pytest.mark.parametrize("env_name", ["ARLOBOT_SIM", "ARLOBOT_BUILD_DIR"])
def test_find_sim_binary_rejects_missing_explicit_path(
    tmp_path: pathlib.Path, monkeypatch: pytest.MonkeyPatch, env_name: str
) -> None:
    fallback = tmp_path / "build" / "arlobot_sim"
    fallback.parent.mkdir()
    fallback.write_bytes(b"")
    fallback.chmod(0o755)
    monkeypatch.setattr(sys.modules[__name__], "REPO_ROOT", tmp_path)
    monkeypatch.delenv("ARLOBOT_SIM", raising=False)
    monkeypatch.delenv("ARLOBOT_BUILD_DIR", raising=False)
    monkeypatch.setenv(env_name, str(tmp_path / "missing"))
    with pytest.raises(RuntimeError, match=env_name):
        find_sim_binary()


def free_port() -> int:
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


@pytest.fixture(scope="module")
def sim_port(tmp_path_factory: pytest.TempPathFactory) -> Iterator[int]:
    """Boot the sim on a free loopback port; yield the port."""
    sim = find_sim_binary()
    if sim is None:
        pytest.skip("arlobot_sim not built (run tools/ci.sh build or set ARLOBOT_SIM)")
    port = free_port()
    nvm = tmp_path_factory.mktemp("cli-e2e-nvm") / "nvm.bin"
    proc = subprocess.Popen(
        [str(sim), "--tcp", f"127.0.0.1:{port}", "--nvm-file", str(nvm)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
    )
    try:
        # Wait for the listener (connect retry beats racing its stderr line).
        deadline = time.monotonic() + 5.0
        while True:
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                    break
            except OSError:
                if time.monotonic() > deadline:
                    raise RuntimeError("sim did not start listening") from None
                time.sleep(0.05)
        # The probe above was a refused newcomer (single-client sim): let it
        # drain before the first real session.
        time.sleep(0.2)
        yield port
    finally:
        proc.terminate()
        proc.wait(timeout=5)


def run_cli(*argv: str) -> subprocess.CompletedProcess[str]:
    """One ``arlo`` invocation as a real subprocess (entry-point fidelity)."""
    proc = subprocess.run(  # noqa: PLW1510 — exit codes are the assertions
        [sys.executable, *CLI_MODULE, *argv],
        capture_output=True,
        text=True,
        timeout=30,
    )
    time.sleep(INTER_VERB_S)  # let the sim observe this client's EOF
    return proc


def test_scripted_session_all_verbs_green(sim_port: int) -> None:
    """The H1 scripted session: every verb, in safety order, exit 0."""
    conn = ("--tcp", f"127.0.0.1:{sim_port}")

    r = run_cli("hello", *conn)
    assert r.returncode == 0, r.stderr
    assert re.search(r"protocol 0\.\d+ fw \d+\.\d+\.\d+ board 0x[0-9a-f]{8}", r.stdout)

    r = run_cli("ping", *conn)
    assert r.returncode == 0, r.stderr
    assert re.search(r"pong t_ms=\d+ rtt=\d+\.\d ms", r.stdout)

    r = run_cli("status", *conn, "--count", "3")
    assert r.returncode == 0, r.stderr
    assert r.stdout.count("mode=") == 3

    r = run_cli("mode", *conn, "pid")
    assert r.returncode == 0, r.stderr
    assert "set_mode(PID) accepted" in r.stdout and "mode=PID" in r.stdout

    r = run_cli("cmd", *conn, "0.2", "0.05", "--watch", "1.0")
    assert r.returncode == 0, r.stderr
    assert "accepted (PID mode)" in r.stdout and "returned to IDLE" in r.stdout
    # The plant actually tracked the command: some STATUS showed v_meas > 0.1.
    assert re.search(r"v_meas=\+0\.[1-9]", r.stdout), r.stdout

    r = run_cli("estop", *conn)
    assert r.returncode == 0, r.stderr
    assert "ESTOP asserted" in r.stdout and "ESTOP_LATCHED" in r.stdout

    r = run_cli("mode", *conn, "idle")
    assert r.returncode == 0, r.stderr


def test_estop_latch_blocks_and_clear_releases(sim_port: int) -> None:
    """E3 safety surface: latched ESTOP NACKs mode entry (exit 4); the
    magic ESTOP_CLEAR releases the latch and PID entry succeeds again."""
    conn = ("--tcp", f"127.0.0.1:{sim_port}")

    assert run_cli("estop", *conn).returncode == 0

    r = run_cli("mode", *conn, "pid")
    assert r.returncode == 4, f"latched ESTOP must block PID: {r.stdout}"
    assert "NACK(ESTOP_ACTIVE)" in r.stderr

    r = run_cli("estop-clear", *conn)
    assert r.returncode == 0, r.stderr

    r = run_cli("mode", *conn, "pid")
    assert r.returncode == 0, f"latch must be cleared: {r.stderr}"
    run_cli("mode", *conn, "idle")


def test_status_duration_streams_and_exits_clean(sim_port: int) -> None:
    r = run_cli("status", "--port", str(sim_port), "--duration", "1.0")
    assert r.returncode == 0, r.stderr
    assert "frame(s) in 1.0 s" in r.stdout


def test_ping_flag_forms_agree(sim_port: int) -> None:
    """--tcp and --port are interchangeable connect forms (H1 contract)."""
    a = run_cli("ping", "--tcp", f"127.0.0.1:{sim_port}")
    b = run_cli("ping", "--port", str(sim_port))
    assert a.returncode == b.returncode == 0
