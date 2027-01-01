"""test_cal_e2e_sim.py — scripted ``arlo cal capture`` against the built sim.

The §10-style acceptance evidence for the capture procedure (spun up as
a bead-local test, not yet wired into ``tools/ci.sh cal``): boot the sim,
run a full both-wheel capture through the real CLI, read the stored
table back over a fresh session, and verify it against the sim plant
(9 cps per µs of offset). A second single-wheel capture must merge into
the stored table without touching the other side.

Skips when the sim binary is not built (same policy as test_cli_e2e).
"""

from __future__ import annotations

import pathlib
import subprocess
import sys
import time
from itertools import pairwise

import pytest
from arlobot.gen import codec
from arlobot.link import LinkClient, TcpTransport
from test_cli_e2e import find_sim_binary, free_port

# --dwell-ms 300 keeps the virtual-clock-adapted settling (>= 10 samples
# in the tail) honest at the sim's 50 Hz ENCODERS cap while cutting the
# frozen-timing run time (~2 min) to a CI-friendly ~25 s per capture.
CAPTURE_TIMEOUT_S = 180
INTER_SESSION_S = 0.25  # sim is single-client


@pytest.fixture(scope="module")
def sim_port(tmp_path_factory: pytest.TempPathFactory):
    sim = find_sim_binary()
    if sim is None:
        pytest.skip("arlobot_sim not built (run tools/ci.sh build or set ARLOBOT_SIM)")
    port = free_port()
    nvm = tmp_path_factory.mktemp("cal-e2e-nvm") / "nvm.bin"
    proc = subprocess.Popen(
        [str(sim), "--tcp", f"127.0.0.1:{port}", "--nvm-file", str(nvm)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        import socket as _socket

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


def run_capture_cli(
    port: int, out: pathlib.Path, *extra: str
) -> subprocess.CompletedProcess:
    proc = subprocess.run(  # noqa: PLW1510 — exit codes are the assertions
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
            "300",
            "--out",
            str(out),
            "--pack-state",
            "freshly charged",
            *extra,
        ],
        capture_output=True,
        text=True,
        timeout=CAPTURE_TIMEOUT_S,
    )
    time.sleep(INTER_SESSION_S)  # let the single-client sim drop the socket
    return proc


def read_cal_table(port: int) -> codec.CalTableFields:
    transport = TcpTransport.connect("127.0.0.1", port, 2.0)
    with LinkClient(transport) as client:
        client.hello()
        result = client.command(int(codec.MsgId.CAL_GET_TABLE), b"")
        assert result.ok
        deadline = time.monotonic() + 2.0
        while time.monotonic() < deadline:
            for f in client.poll(0.2):
                if f.msg_id == int(codec.MsgId.CAL_TABLE):
                    return codec.cal_table_decode(f.body)
    raise AssertionError("no CAL_TABLE reply from sim")


@pytest.fixture(scope="module")
def both_capture(sim_port, tmp_path_factory):
    out = tmp_path_factory.mktemp("cal-artifact") / "both.jsonl"
    proc = run_capture_cli(sim_port, out)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert out.is_file() and out.stat().st_size > 0
    time.sleep(INTER_SESSION_S)
    return {"port": sim_port, "out": out, "table": read_cal_table(sim_port)}


def _side_points(n, pwm, cps):
    return [(pwm[i], cps[i]) for i in range(n)]


def test_both_wheel_table_matches_sim_plant(both_capture):
    tbl = both_capture["table"]
    assert tbl.n_left > 1 and tbl.n_right > 1
    for n, pwm, cps in (
        (tbl.n_left, tbl.pwm_l_us, tbl.cps_l),
        (tbl.n_right, tbl.pwm_r_us, tbl.cps_r),
    ):
        pts = _side_points(n, pwm, cps)
        assert pts[0] == (1500, 0)  # stop anchor stored with measured zero
        # strictly monotonic (the MCU validator accepted it, re-check)
        assert all(b[0] > a[0] and b[1] > a[1] for a, b in pairwise(pts))
        for p, c in pts[1:]:
            expected = 9.0 * (p - 1500)  # sim plant gain, cps per µs offset
            assert abs(c - expected) <= max(0.02 * expected, 50), (p, c, expected)


def test_artifact_records_full_run(both_capture):
    import json

    kinds = [
        json.loads(line)["kind"]
        for line in both_capture["out"].read_text().splitlines()
        if line.strip()
    ]
    for kind in (
        "run_start",
        "sample",
        "point",
        "assembly",
        "final_table",
        "readback",
        "spin",
        "run_end",
    ):
        assert kind in kinds, kind
    # ADR-0049: the run-header record carries the --pack-state string.
    header = next(
        json.loads(line)
        for line in both_capture["out"].read_text().splitlines()
        if line.strip() and json.loads(line)["kind"] == "run_start"
    )
    assert header["pack_state"] == "freshly charged"
    end = json.loads(
        [
            line
            for line in both_capture["out"].read_text().splitlines()
            if '"run_end"' in line
        ][-1]
    )
    assert end["exit_code"] == 0


def test_single_wheel_capture_merges(sim_port, both_capture, tmp_path):
    before = both_capture["table"]
    out = tmp_path / "right.jsonl"
    proc = run_capture_cli(sim_port, out, "--wheels", "right")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    after = read_cal_table(sim_port)
    # untouched side preserved byte-for-byte
    assert after.pwm_l_us == before.pwm_l_us
    assert after.cps_l == before.cps_l
    # captured side replaced with fresh, valid points
    assert after.n_right > 1
    pts = _side_points(after.n_right, after.pwm_r_us, after.cps_r)
    assert pts[0][1] == 0
    assert all(b[1] > a[1] for a, b in pairwise(pts))
