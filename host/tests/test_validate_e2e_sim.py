"""test_validate_e2e_sim.py — ``arlo validate`` end-to-end against the built sim.

Boots the sim once per module, captures a calibration through the real
CLI (the sweep profiles require a stored CAL_TABLE), then runs the full
``arlo validate run all`` set through the CLI and asserts every profile
passes against the committed sim baseline. ``arlo validate report`` is
then re-rendered from the run dir offline, and a single-profile run
proves profile selection.

Skips when the sim binary is not built (same policy as test_cli_e2e).
"""

from __future__ import annotations

import json
import pathlib
import socket as _socket
import subprocess
import sys
import time

import pytest
from test_cli_e2e import find_sim_binary, free_port

# Same shortened-dwell policy as the cal e2e test (~25 s per capture).
CAPTURE_TIMEOUT_S = 180
# Full set is ~70 s of profile motion plus session setup slack.
VALIDATE_TIMEOUT_S = 240
INTER_SESSION_S = 0.25  # sim is single-client


@pytest.fixture(scope="module")
def sim_port(tmp_path_factory: pytest.TempPathFactory):
    sim = find_sim_binary()
    if sim is None:
        pytest.skip("arlobot_sim not built (run tools/ci.sh build or set ARLOBOT_SIM)")
    port = free_port()
    nvm = tmp_path_factory.mktemp("validate-e2e-nvm") / "nvm.bin"
    proc = subprocess.Popen(
        [str(sim), "--tcp", f"127.0.0.1:{port}", "--nvm-file", str(nvm)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        deadline = time.monotonic() + 5.0
        while True:
            try:
                with _socket.create_connection(("127.0.0.1", port), timeout=0.2):
                    break
            except OSError:
                if time.monotonic() > deadline:
                    raise RuntimeError("sim did not start listening") from None
                time.sleep(0.05)
        time.sleep(INTER_SESSION_S)
        yield port
    finally:
        proc.terminate()
        proc.wait(timeout=5)


def _cli(*args: str, timeout: float) -> subprocess.CompletedProcess:
    proc = subprocess.run(  # noqa: PLW1510 — exit codes are the assertions
        [sys.executable, "-m", "arlobot.cli", *args],
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    time.sleep(INTER_SESSION_S)  # let the single-client sim drop the socket
    return proc


@pytest.fixture(scope="module")
def full_run(sim_port: int, tmp_path_factory: pytest.TempPathFactory) -> dict:
    """Calibrate once, then run the full profile set; returns run metadata."""
    cap = _cli(
        "cal",
        "capture",
        "--port",
        str(sim_port),
        "--yes",
        "--dwell-ms",
        "300",
        timeout=CAPTURE_TIMEOUT_S,
    )
    assert cap.returncode == 0, cap.stdout + cap.stderr
    run_dir = tmp_path_factory.mktemp("validate-run") / "run"
    proc = _cli(
        "validate",
        "run",
        "all",
        "--port",
        str(sim_port),
        "--out",
        str(run_dir),
        timeout=VALIDATE_TIMEOUT_S,
    )
    return {"proc": proc, "run_dir": run_dir, "port": sim_port}


def test_validate_run_all_passes(full_run: dict):
    proc, run_dir = full_run["proc"], full_run["run_dir"]
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert "overall: PASS" in proc.stdout
    for name in (
        "straight-fwd",
        "straight-bwd",
        "rotate-cw",
        "rotate-ccw",
        "wheel-sweep-left",
        "wheel-sweep-right",
    ):
        assert f"{name}: PASS" in proc.stdout, name
    summary = json.loads((run_dir / "summary.json").read_text())
    assert summary["overall"] == "PASS"
    assert len(summary["profiles"]) == 6
    # One artifact per profile plus the summary, with the run header schema.
    files = sorted(p.name for p in run_dir.glob("*.jsonl"))
    assert len(files) == 6
    first = run_dir / files[0]
    header = json.loads(first.read_text().splitlines()[0])
    assert header["schema"] == "arlo-validate-run-v0"


def test_validate_run_single_profile(full_run: dict):
    """Selection works: one profile runs alone and passes."""
    out = full_run["run_dir"].parent / "single"
    proc = _cli(
        "validate",
        "run",
        "straight-fwd",
        "--port",
        str(full_run["port"]),
        "--out",
        str(out),
        timeout=VALIDATE_TIMEOUT_S,
    )
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert "straight-fwd: PASS" in proc.stdout
    assert "rotate-cw" not in proc.stdout


def test_validate_report_matches_run(full_run: dict):
    proc = _cli("validate", "report", str(full_run["run_dir"]), timeout=30)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert "overall: PASS" in proc.stdout
    summary = json.loads((full_run["run_dir"] / "summary.json").read_text())
    for prof in summary["profiles"]:
        assert f"{prof['name']}: PASS" in proc.stdout


def test_validate_report_missing_dir(tmp_path: pathlib.Path):
    proc = _cli("validate", "report", str(tmp_path / "nope"), timeout=30)
    assert proc.returncode == 5
    assert "cannot read" in proc.stderr
