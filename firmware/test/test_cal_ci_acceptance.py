#!/usr/bin/env python3
"""test_cal_ci_acceptance.py — cal-capture-v0 §10 headless acceptance
(ci.sh step 6, bead arlobot-jk6.2).

Case 1 (clean plant, build/arlobot_sim): a full two-wheel capture exits 0
with every stored point within max(2%, 50 cps) of the sim plant's
9 cps/us ground truth, zero PAVA merges, zero failed points, and every
validation spin inside tolerance.

Case 2 (seeded stall, build/arlobot_sim_fi): a motion-triggered stall
freezes the left wheel after the 1520 point has measured real motion.
The 250 cps threshold lies between the plant's 1520 and 1540 steady-state
speeds, so the stall starts during the next point's discard interval and
lasts through both attempts. The capture must exit 2 and record the
failed point and run_end failure, not abort with a FAULT or link loss.
An intentional startup delay exceeds the old boot-relative stall window:
the scenario must not depend on how soon the capture connects.

Run under pytest from the repo root (ci.sh step 6); binaries from
$ARLOBOT_SIM / $ARLO_FI_SIM_BIN, else build/arlobot_sim(_fi), skipped
when not built.
"""

import json
import os
import pathlib
import socket
import subprocess
import sys
import time

import pytest

REPO = pathlib.Path(__file__).resolve().parents[2]
CAPTURE_TIMEOUT_S = 180
STALL_TIMEOUT_S = 120
INTER_SESSION_S = 0.25  # sim is single-client

DWELL_MS = "300"
STALL_SEED = "7"  # LCG a%2 == 0 -> left wheel (za9-verified)
STALL_TRIGGER_CPS = 250
STALL_DURATION_MS = 5000
STALL_STARTUP_DELAY_S = 5.2  # longer than the old 3100 + 2000 ms window
GROUND_TRUTH_CPS_PER_US = 9.0  # sim plant gain, cps per µs over 1500
ZERO_BAND_CPS = 30  # §3/§5.2 measured-zero band


def find_sim(env_var: str, name: str) -> pathlib.Path | None:
    env = os.environ.get(env_var)
    cand = pathlib.Path(env) if env else REPO / "build" / name
    return cand if cand.is_file() and os.access(cand, os.X_OK) else None


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def spawn_sim(binary: pathlib.Path, nvm: pathlib.Path, env_extra=None, stderr=subprocess.DEVNULL):
    """Boot a sim on a free port and wait for the listener. The S5-arming
    legacy var is stripped so only the intended injection is live."""
    port = free_port()
    env = dict(os.environ)
    for key in (
        "ARLO_SIM_STALL_AFTER_MS",
        "ARLO_SIM_STALL_SEED",
        "ARLO_SIM_STALL_START_MS",
        "ARLO_SIM_STALL_DURATION_MS",
        "ARLO_SIM_STALL_TRIGGER_CPS",
    ):
        env.pop(key, None)
    env.update(env_extra or {})
    proc = subprocess.Popen(
        [str(binary), "--tcp", f"127.0.0.1:{port}", "--nvm-file", str(nvm)],
        stdout=subprocess.DEVNULL,
        stderr=stderr,
        env=env,
    )
    deadline = time.monotonic() + 5.0
    while True:
        try:
            socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
            break
        except OSError:
            if time.monotonic() > deadline:
                proc.terminate()
                proc.wait(timeout=5)
                raise RuntimeError("sim did not start listening") from None
            time.sleep(0.05)
    time.sleep(INTER_SESSION_S)
    return proc, port


def run_capture_cli(port: int, out: pathlib.Path, timeout_s: int) -> subprocess.CompletedProcess:
    return subprocess.run(  # noqa: PLW1510 — exit codes are the assertions
        [
            sys.executable,
            "-m",
            "arlobot.cli",
            "cal",
            "capture",
            "--port",
            str(port),
            "--yes",
            "--dwell-ms",
            DWELL_MS,
            "--out",
            str(out),
        ],
        capture_output=True,
        text=True,
        timeout=timeout_s,
    )


def read_records(path: pathlib.Path) -> list[dict]:
    return [json.loads(line) for line in path.read_text().splitlines() if line.strip()]


# ---- case 1: clean plant ------------------------------------------------------


@pytest.fixture(scope="module")
def clean_capture(tmp_path_factory):
    sim = find_sim("ARLOBOT_SIM", "arlobot_sim")
    if sim is None:
        pytest.skip("arlobot_sim not built (run tools/ci.sh build or set ARLOBOT_SIM)")
    tmp = tmp_path_factory.mktemp("cal-acc-clean")
    proc, port = spawn_sim(sim, tmp / "nvm.bin")
    out = tmp / "clean.jsonl"
    try:
        cli = run_capture_cli(port, out, CAPTURE_TIMEOUT_S)
        assert cli.returncode == 0, cli.stdout + cli.stderr
        assert out.is_file() and out.stat().st_size > 0
        return read_records(out)
    finally:
        proc.terminate()
        proc.wait(timeout=5)


def test_clean_capture_run_end_ok(clean_capture):
    ends = [r for r in clean_capture if r["kind"] == "run_end"]
    assert ends, "no run_end record"
    assert ends[-1]["exit_code"] == 0, ends[-1]
    assert ends[-1]["message"] == "capture complete"


def test_clean_capture_ground_truth_no_merges(clean_capture):
    assemblies = [r for r in clean_capture if r["kind"] == "assembly"]
    assert {r["wheel"] for r in assemblies} == {"left", "right"}
    for asm in assemblies:
        assert asm["pava_merges"] == [], asm
        assert asm["failed_points"] == [], asm
        assert asm["full_scale_ok"] is True, asm
        for pwm, cps in asm["stored"]:
            expected = GROUND_TRUTH_CPS_PER_US * (pwm - 1500)
            assert abs(cps - expected) <= max(0.02 * expected, 50), (asm["wheel"], pwm, cps)


def test_clean_capture_spins_pass(clean_capture):
    spins = [r for r in clean_capture if r["kind"] == "spin"]
    assert len(spins) == 6, spins  # 3 setpoints x 2 wheels (§7.4)
    bad = [s for s in spins if not s["ok"]]
    assert not bad, bad


# ---- case 2: motion-triggered plant stall -> exit 2 --------------------------


def test_motion_triggered_stall_point_failure(tmp_path):
    sim = find_sim("ARLO_FI_SIM_BIN", "arlobot_sim_fi")
    if sim is None:
        pytest.skip("arlobot_sim_fi not built (run tools/ci.sh build or set ARLO_FI_SIM_BIN)")
    sim_log = tmp_path / "sim-stderr.log"
    with sim_log.open("w") as stderr:
        proc, port = spawn_sim(
            sim,
            tmp_path / "nvm.bin",
            {
                "ARLO_SIM_STALL_SEED": STALL_SEED,
                "ARLO_SIM_STALL_TRIGGER_CPS": str(STALL_TRIGGER_CPS),
                "ARLO_SIM_STALL_DURATION_MS": str(STALL_DURATION_MS),
            },
            stderr=stderr,
        )
    out = tmp_path / "stall.jsonl"
    try:
        time.sleep(STALL_STARTUP_DELAY_S)
        cli = run_capture_cli(port, out, STALL_TIMEOUT_S)
    finally:
        proc.terminate()
        proc.wait(timeout=5)
    records = read_records(out) if out.is_file() else []
    points = [r for r in records if r["kind"] == "point"]
    ends = [r for r in records if r["kind"] == "run_end"]
    # On mismatch, the artifact tail is the diagnostic: include it in every
    # failure message so CI output shows where the ladder actually stopped.
    sim_stderr = sim_log.read_text()
    diag = (
        f"rc={cli.returncode}\nstdout:\n{cli.stdout}\nsimulator stderr:\n{sim_stderr}"
        "\nartifact tail:\n" + "\n".join(json.dumps(r) for r in (points[-4:] + ends[-1:]))
    )

    assert cli.returncode == 2, diag
    assert "fault injection — left wheel stalled at " in sim_stderr, diag
    assert ends, diag
    end = ends[-1]
    assert end["exit_code"] == 2, diag
    assert end["message"].startswith("point failure:"), diag
    assert "stall" in end["message"], diag
    assert "link loss" not in end["message"], diag

    # The failed point is recorded: the last point record is the second
    # (retry=1) attempt of the failed point — left wheel, settled at
    # measured zero. Its pwm is named in the run_end message.
    assert points, diag
    failed = points[-1]
    assert failed["wheel"] == "left", diag
    assert failed["retry"] == 1, diag
    assert failed["settled"] is True, diag
    assert abs(failed["median"]) <= ZERO_BAND_CPS, diag
    assert f"point {failed['pwm_us']} us" in end["message"], diag
    # The deadband had closed before the stall: an earlier left point
    # measured real motion (the anchor), so zero-at-this-point is a
    # stall, not a deadband run (§5.5 vs §5.2).
    moving = [
        p
        for p in points
        if p["wheel"] == "left" and p["pwm_us"] < failed["pwm_us"] and p["median"] > ZERO_BAND_CPS
    ]
    assert moving, diag


if __name__ == "__main__":
    # Standalone run (same shape as test_fi_stall_pin.py's entry point).
    sys.exit(pytest.main([__file__, *sys.argv[1:]]))
