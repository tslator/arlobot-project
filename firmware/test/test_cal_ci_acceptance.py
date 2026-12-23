#!/usr/bin/env python3
"""test_cal_ci_acceptance.py — cal-capture-v0 §10 headless acceptance
(ci.sh step 6, bead arlobot-jk6.2).

Case 1 (clean plant, build/arlobot_sim): a full two-wheel capture exits 0
with every stored point within max(2%, 50 cps) of the sim plant's
9 cps/us ground truth, zero PAVA merges, zero failed points, and every
validation spin inside tolerance.

Case 2 (seeded stall, build/arlobot_sim_fi): the plant-stall-only pins
from bead arlobot-za9 (ARLO_SIM_STALL_START_MS / ARLO_SIM_STALL_DURATION_MS,
boot-relative; the S5 superloop hang stays armed only by
ARLO_SIM_STALL_AFTER_MS, which yields exit 3 instead) freeze the left
wheel inside a pinned window. The window is placed so the §5.2 deadband
has already closed (the 1520 point measured real motion, anchor 1520)
when the stall starts, and so it fully covers both attempt windows of a
later ladder point: that point settles at measured zero with the
deadband closed — the §5.5 stall — the capture exits 2, and the artifact
records the failed point (both rejected attempts) plus the run_end
failure line. This is a point failure, not an abort: no FAULT frame, no
link loss, exit 2 not 3.

Timing margin (frozen §4 timing at --dwell-ms 300: discard 262 + window
300 = 562 ms per attempt; boot->ladder-start T0 measures in (1672, 1862]
ms): the 1520 window closes at T0+1124 <= 2986 ms, so the stall start is
pinned at 3100 ms — at least 114 ms clear of the 1520 window, and
clipping the 1520 median to zero would need T0 > 2126. The 2000 ms
duration covers both attempts (2 x 562 ms) of some post-anchor point for
every T0 in [1152, 2290]: >= 260 ms of margin on both sides of the
measured band. The failed point is asserted by shape (left wheel,
median 0, retry 1), not by a hard-coded pwm_us, so the ~190 ms
run-to-run T0 jitter cannot flip which point fails.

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

DWELL_MS = "300"  # the frozen §4 default the timing analysis assumes
STALL_SEED = "7"  # LCG a%2 == 0 -> left wheel (za9-verified)
STALL_START_MS = 3100
STALL_DURATION_MS = 2000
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


def spawn_sim(binary: pathlib.Path, nvm: pathlib.Path, env_extra=None):
    """Boot a sim on a free port and wait for the listener. The S5-arming
    legacy var is stripped so only the intended injection is live."""
    port = free_port()
    env = dict(os.environ)
    env.pop("ARLO_SIM_STALL_AFTER_MS", None)
    env.update(env_extra or {})
    proc = subprocess.Popen(
        [str(binary), "--tcp", f"127.0.0.1:{port}", "--nvm-file", str(nvm)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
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


# ---- case 2: pinned plant stall -> exit 2 with the failed point recorded ------


def test_pinned_stall_point_failure(tmp_path):
    sim = find_sim("ARLO_FI_SIM_BIN", "arlobot_sim_fi")
    if sim is None:
        pytest.skip("arlobot_sim_fi not built (run tools/ci.sh build or set ARLO_FI_SIM_BIN)")
    proc, port = spawn_sim(
        sim,
        tmp_path / "nvm.bin",
        {
            "ARLO_SIM_STALL_SEED": STALL_SEED,
            "ARLO_SIM_STALL_START_MS": str(STALL_START_MS),
            "ARLO_SIM_STALL_DURATION_MS": str(STALL_DURATION_MS),
        },
    )
    out = tmp_path / "stall.jsonl"
    try:
        cli = run_capture_cli(port, out, STALL_TIMEOUT_S)
    finally:
        proc.terminate()
        proc.wait(timeout=5)
    records = read_records(out) if out.is_file() else []
    points = [r for r in records if r["kind"] == "point"]
    ends = [r for r in records if r["kind"] == "run_end"]
    # On mismatch, the artifact tail is the diagnostic: include it in every
    # failure message so CI output shows where the ladder actually stopped.
    diag = f"rc={cli.returncode}\nstdout:\n{cli.stdout}\nartifact tail:\n" + "\n".join(
        json.dumps(r) for r in (points[-4:] + ends[-1:])
    )

    assert cli.returncode == 2, diag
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
