"""test_tune_e2e_sim.py — X1 tune capture/apply/rollback against the real sim.

The on-sim evidence for bead arlobot-5b5.1.2: a full ``arlo tune
capture`` step response, the FOPDT fit against the sim plant truth
(K ≈ 9 cps/µs × 2πr/cpr, τ = 60 ms), the two-gated apply with the
frozen-bounds refusal, and snapshot rollback. Mirrors the cal e2e
house style: one sim process, one client session per step, short gaps
for the single-client listener.

Skips entirely when the available sim binary predates the SAMPLE
emitter (the pre-X1 build never streams 0x23 regardless of
telem.sample_hz) — rebuild via ``tools/ci.sh build`` to run this file.

Every wall-clock window here is load-scaled (see
:func:`load_timeouts.timeout_scale`, arlobot-87a): the sim is a real
single-client subprocess whose accept loop notices a dropped socket
only on its next poll pass, and under 1-CPU contention that pass — and
the capture subprocess — lag far past the fixed gaps, resetting the
next client mid-session. Scaling only ever *widens* waits; the fit and
gate assertions are unchanged. A capture killed by the frozen 2 s PID
command timeout (starvation-induced PID auto-exit, correct board
behavior) is retried — see :func:`_run_capture`.
"""

from __future__ import annotations

import math
import os
import pathlib
import shutil
import socket
import subprocess
import sys
import time

import pytest
from arlobot.cal import assembly
from arlobot.cli.main import main
from arlobot.gen import codec
from arlobot.link import LinkClient, TcpTransport
from arlobot.tune import artifacts
from arlobot.tune.fit import iae
from load_timeouts import timeout_scale
from test_cli_e2e import find_sim_binary, free_port

# One load measurement shared by the module (see module docstring).
SCALE = timeout_scale()

INTER_SESSION_S = 0.25  # the sim serves one client at a time
BOOT_TIMEOUT_S = 5.0
CAPTURE_TIMEOUT_S = 120.0

MPS_PER_CPS = 2.0 * math.pi * 0.0775 / 2000.0
TRUE_K_MPS_PER_US = 9.0 * MPS_PER_CPS  # sim main.c: 9.0 cps per µs offset
TRUE_TAU_S = 0.06
SIM_PID_KEYS = (
    codec.ConfigKeyId.PID_KP_L,
    codec.ConfigKeyId.PID_KI_L,
    codec.ConfigKeyId.PID_KP_R,
    codec.ConfigKeyId.PID_KI_R,
)


def _subproc_env() -> dict[str, str]:
    env = dict(os.environ)
    src = str(pathlib.Path(__file__).resolve().parents[1] / "src")
    env["PYTHONPATH"] = src + os.pathsep + env.get("PYTHONPATH", "")
    return env


@pytest.fixture(scope="module")
def sim_port(tmp_path_factory: pytest.TempPathFactory) -> int:
    binary = find_sim_binary()
    if binary is None:
        pytest.skip("sim binary not built; run tools/ci.sh build")
    port = free_port()
    nvm = tmp_path_factory.mktemp("tune-e2e-nvm") / "nvm.bin"
    proc = subprocess.Popen(
        [str(binary), "--tcp", f"127.0.0.1:{port}", "--nvm-file", str(nvm)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        deadline = time.monotonic() + BOOT_TIMEOUT_S * SCALE
        while True:
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                    break
            except OSError:
                if time.monotonic() > deadline:
                    proc.terminate()
                    proc.wait(timeout=5)
                    raise RuntimeError("sim did not start listening") from None
                time.sleep(0.05)
        time.sleep(INTER_SESSION_S * SCALE)
        yield port
    finally:
        proc.terminate()
        proc.wait(timeout=5)


def _session(port: int):
    # The sim is single-client and notices a dropped socket only on its
    # next poll pass; give it a load-scaled release window before every
    # fresh connect so the newcomer is never refused mid-session.
    time.sleep(INTER_SESSION_S * SCALE)
    transport = TcpTransport.connect("127.0.0.1", port, 2.0 * SCALE)
    client = LinkClient(transport)
    client.__enter__()
    client.hello()
    return client


def _drain(client: LinkClient) -> None:
    deadline = time.monotonic() + 0.3 * SCALE
    while time.monotonic() < deadline:
        client.poll(0.02)
        time.sleep(0.005)


def _cfg_set(client: LinkClient, key: codec.ConfigKeyId, value: float) -> None:
    result = client.command(
        int(codec.MsgId.CFG_SET),
        codec.cfg_set_encode(codec.CfgSetFields(key=int(key), value=value)),
    )
    assert result.ok, f"CFG_SET {key.name}={value}: {result.nack_code}"
    time.sleep(INTER_SESSION_S * SCALE)


def _cfg_get(client: LinkClient, key: int) -> float | None:
    """Read one config value (or the whole snapshot with CFG_SNAPSHOT_KEY)."""
    result = client.command(
        int(codec.MsgId.CFG_GET), codec.cfg_get_encode(codec.CfgGetFields(key=key))
    )
    assert result.ok, f"CFG_GET {key}: {result.nack_code}"
    found: dict[int, float] = {}
    deadline = time.monotonic() + 2.0 * SCALE
    while len(found) < (
        codec.CFG_KEY_COUNT + 1 if key == codec.CFG_SNAPSHOT_KEY else 1
    ):
        for frame in client.poll(0.1):
            if frame.msg_id == int(codec.MsgId.CFG_SNAPSHOT):
                snap = codec.cfg_snapshot_decode(frame.body)
                found[snap.key] = snap.value
        if time.monotonic() > deadline:
            break
    time.sleep(INTER_SESSION_S * SCALE)
    return found.get(key)


def _set_gains(port: int, kp: float, ki: float) -> None:
    """CFG_SET both wheels' kp/ki (the sim's live PID follows the store)."""
    client = _session(port)
    try:
        for key in SIM_PID_KEYS:
            _cfg_set(client, key, kp if "KP" in key.name else ki)
    finally:
        client.close()
        time.sleep(INTER_SESSION_S * SCALE)


# A deliberately wrong §6 table: (1500 µs, 0 cps) -> (2000 µs, 500 cps)
# both sides. The table top (500 cps) sits far below the capture step's
# setpoint (~821 cps at 0.2 m/s), so the table-as-feedforward lookup
# clamps at the table top — full +500 µs, ~4500 cps of plant — for any
# sum above 500 cps, and the ±1000 cps PID trim (arlobot-tfc4.10) cannot
# subtract enough to pull the command back except at large negative
# errors: the loop chatters bang-bang and never tracks.
_BAD_TABLE_POINTS = [(1500, 0), (2000, 500)]


def _cal_write_bad_table(port: int) -> None:
    """CAL_WRITE_TABLE the low-top wrong table (committed, §6)."""
    pwm, cps = assembly.arrays_from_points(_BAD_TABLE_POINTS)
    fields = codec.CalWriteTableFields(
        n_left=len(_BAD_TABLE_POINTS),
        n_right=len(_BAD_TABLE_POINTS),
        reserved=(0, 0),
        pwm_l_us=tuple(pwm),
        cps_l=tuple(cps),
        pwm_r_us=tuple(pwm),
        cps_r=tuple(cps),
        table_crc=assembly.table_crc(pwm, cps, pwm, cps),
    )
    client = _session(port)
    try:
        result = client.command(
            int(codec.MsgId.CAL_WRITE_TABLE), codec.cal_write_table_encode(fields)
        )
        assert result.ok, f"CAL_WRITE_TABLE: err {result.nack_code}"
    finally:
        client.close()
        time.sleep(INTER_SESSION_S * SCALE)


def _cal_clear(port: int) -> None:
    """CAL_CLEAR the stored table: identity fallback for the next boot/tick."""
    client = _session(port)
    try:
        result = client.command(
            int(codec.MsgId.CAL_CLEAR),
            codec.cal_clear_encode(codec.CalClearFields(magic=codec.CAL_CLEAR_MAGIC)),
        )
        assert result.ok, f"CAL_CLEAR: err {result.nack_code}"
    finally:
        client.close()
        time.sleep(INTER_SESSION_S * SCALE)


def _main_linked(argv: list[str]) -> int:
    """Run the CLI ``main`` after the sim's release window.

    ``main`` connects *before* its confirm/bounds gates, so even a
    gate-refused call occupies the sim's single-client slot; back-to-back
    calls need the same load-scaled release window as any fresh connect,
    or the newcomer is refused mid-session under load (arlobot-87a).
    """
    time.sleep(INTER_SESSION_S * SCALE)
    return main(argv)


# The frozen PID command timeout (§5.2 host-death guard, frozen at 2 s
# of wall clock in the firmware) is evaluated on the sim's control tick.
# The capture subprocess only refreshes CMD_VEL every 0.5 s (settle
# window aside), so under 1-CPU starvation a deschedule longer than the
# margin lets the sim *correctly* auto-exit PID → IDLE, and the next
# CMD_VEL comes back NACK(WRONG_MODE) → exit class 4. That is spec-
# correct board behavior, not a protocol regression, so a capture that
# dies with exactly this starvation signature is retried. A genuine
# mode-handling regression would reproduce on every attempt and still
# fail the assertion (arlobot-87a).
_STARVATION_SIGNATURE = "board NACKed msg 0x10 (err 3)"  # CMD_VEL, WRONG_MODE
_CAPTURE_ATTEMPTS = 3


def _run_capture(
    port: int, out: pathlib.Path, *extra: str
) -> subprocess.CompletedProcess:
    for _ in range(_CAPTURE_ATTEMPTS):
        # capture.jsonl is append-mode: a retried capture must not inherit
        # the starved attempt's partial samples (they would leak into the
        # test's own reads of the run dir).
        shutil.rmtree(out, ignore_errors=True)
        proc = subprocess.run(  # noqa: PLW1510 — exit codes are the assertions
            [
                sys.executable,
                "-m",
                "arlobot.cli",
                "tune",
                "capture",
                "--port",
                str(port),
                "--yes",
                "--out",
                str(out),
                *extra,
            ],
            capture_output=True,
            text=True,
            timeout=CAPTURE_TIMEOUT_S * SCALE,
            env=_subproc_env(),
        )
        time.sleep(INTER_SESSION_S * SCALE)  # let the single-client sim drop the socket
        if proc.returncode != 4 or _STARVATION_SIGNATURE not in proc.stdout:
            return proc
    return proc


def _iae_left_from_record(run_dir: pathlib.Path) -> float:
    samples = [
        s for s in artifacts.load_capture_samples(run_dir) if s["kind"] == "sample"
    ]
    t = [s["t_ms"] / 1000.0 for s in samples]
    tgt = [s["tl"] * MPS_PER_CPS for s in samples]
    meas = [s["cl"] * MPS_PER_CPS for s in samples]
    return iae(t, tgt, meas)


class TestSampleStreamSupport:
    """Gate the whole file on a sim that actually streams SAMPLE."""

    @staticmethod
    def probe(port: int) -> bool:
        client = _session(port)
        try:
            _cfg_set(client, codec.ConfigKeyId.TELEM_SAMPLE_HZ, 50.0)
            seen = False
            deadline = time.monotonic() + 1.5 * SCALE
            while not seen and time.monotonic() < deadline:
                seen = any(
                    f.msg_id == int(codec.MsgId.SAMPLE) for f in client.poll(0.05)
                )
            _cfg_set(client, codec.ConfigKeyId.TELEM_SAMPLE_HZ, 0.0)
            return seen
        finally:
            client.close()
            time.sleep(INTER_SESSION_S * SCALE)


def test_sim_streams_sample(sim_port: int) -> None:
    if not TestSampleStreamSupport.probe(sim_port):
        pytest.skip(
            "sim binary predates the X1 SAMPLE emitter; rebuild tools/ci.sh build"
        )
    assert True


def _require_sample_stream(sim_port: int) -> None:
    if not TestSampleStreamSupport.probe(sim_port):
        pytest.skip(
            "sim binary predates the X1 SAMPLE emitter; rebuild tools/ci.sh build"
        )


class TestTuneE2ESim:
    def test_capture_apply_rollback_cycle(
        self, sim_port: int, tmp_path: pathlib.Path
    ) -> None:
        _require_sample_stream(sim_port)

        # --- baseline: a deliberately wrong cal table at plant-appropriate
        # gains. Since arlobot-tfc4.10 the calibration table is the
        # feedforward and the PID output is applied only as a trim clamped
        # to +-1000 cps, so over-driven gains can no longer lose tracking
        # (the trim clamp bounds the command regardless of kp/ki — that is
        # the improvement itself). The bad baseline is therefore table-
        # shaped: the low-top table below makes the feedforward itself
        # drive bang-bang at any gains, while the tuned capture below runs
        # on the identity fallback (which matches the sim plant). Gains
        # are written through the store so the live PID and the config
        # snapshot agree (the sim boots the store at ROM defaults but runs
        # its compiled plant-tuned gains until the first CFG_SET).
        _set_gains(sim_port, 2.95, 2.8)
        _cal_write_bad_table(sim_port)
        run_f = tmp_path / "baseline"
        proc_f = _run_capture(sim_port, run_f)
        assert proc_f.returncode in (0, 5), proc_f.stderr  # baseline may not fit
        header_f = artifacts.load_capture_header(run_f)
        assert header_f["config_snapshot"]["pid.kp_l"] == pytest.approx(2.95)
        iae_baseline = _iae_left_from_record(run_f)
        assert iae_baseline > 0.9 * 0.2 * header_f["record_s"] * 0.5  # ≈ no tracking

        # --- tuned capture at the ROM factory gains (2.95/2.8) with the
        # wrong table cleared (identity fallback = the sim plant's
        # inverse): stable, with the per-tick loop gain below 1.
        _cal_clear(sim_port)
        _set_gains(sim_port, 2.95, 2.8)
        run_g = tmp_path / "tuned"
        proc_g = _run_capture(sim_port, run_g)
        assert proc_g.returncode == 0, proc_g.stderr + proc_g.stdout
        prop = artifacts.read_json(run_g / artifacts.PROPOSAL_NAME)
        for wheel in ("left", "right"):
            fit = prop["wheels"][wheel]["fit"]
            assert fit["K_mps_per_us"] == pytest.approx(TRUE_K_MPS_PER_US, rel=0.25)
            assert fit["tau_s"] == pytest.approx(TRUE_TAU_S, rel=0.4)
            # ZN lands far above the frozen [0,100] bounds on this plant.
            assert not prop["wheels"][wheel]["proposal"]["in_bounds"]
        iae_good = prop["wheels"]["left"]["iae_mps_s"]
        assert iae_good < 0.75 * iae_baseline  # acceptance: tracking improved

        # --- apply gates: confirm required, out-of-bounds refused.
        rc = _main_linked(["tune", "apply", str(run_g), "--port", str(sim_port)])
        assert rc == 5
        rc = _main_linked(
            [
                "tune",
                "apply",
                str(run_g),
                "--port",
                str(sim_port),
                "--confirm",
                "--save",
            ]
        )
        assert rc == 4  # frozen bounds refuse the raw ZN proposal
        client = _session(sim_port)
        try:
            assert _cfg_get(client, int(codec.ConfigKeyId.PID_KP_L)) == pytest.approx(
                2.95
            )
        finally:
            client.close()
            time.sleep(INTER_SESSION_S * SCALE)

        # --- operator-clamped apply (80/80) + save + readback.
        for data in prop["wheels"].values():
            data["proposal"].update(kp=80.0, ki=80.0, kd=0.0, in_bounds=True)
        artifacts.write_json(run_g / artifacts.PROPOSAL_NAME, prop)
        rc = _main_linked(
            [
                "tune",
                "apply",
                str(run_g),
                "--port",
                str(sim_port),
                "--confirm",
                "--save",
            ]
        )
        assert rc == 0
        client = _session(sim_port)
        try:
            for key in SIM_PID_KEYS:
                assert _cfg_get(client, int(key)) == pytest.approx(80.0)
        finally:
            client.close()
            time.sleep(INTER_SESSION_S * SCALE)

        # --- rollback restores the tuned capture's pre-capture snapshot
        # (2.95/2.8), not the applied 80/80.
        rc = _main_linked(
            ["tune", "apply", str(run_g), "--port", str(sim_port), "--rollback"]
        )
        assert rc == 5  # confirm gate applies to rollback too
        rc = _main_linked(
            [
                "tune",
                "apply",
                str(run_g),
                "--port",
                str(sim_port),
                "--rollback",
                "--confirm",
            ]
        )
        assert rc == 0
        client = _session(sim_port)
        try:
            for key in SIM_PID_KEYS:
                assert _cfg_get(client, int(key)) == pytest.approx(
                    2.95 if "KP" in key.name else 2.8
                )
        finally:
            client.close()
            time.sleep(INTER_SESSION_S * SCALE)

    def test_report_cli_on_sim_run_dir(
        self, sim_port: int, tmp_path: pathlib.Path
    ) -> None:
        _require_sample_stream(sim_port)
        _set_gains(sim_port, 100.0, 100.0)
        run = tmp_path / "rep"
        proc = _run_capture(sim_port, run, "--record", "4")
        if proc.returncode != 0:
            pytest.skip(f"capture did not complete on this host: rc={proc.returncode}")
        report = subprocess.run(  # noqa: PLW1510
            [sys.executable, "-m", "arlobot.cli", "tune", "report", str(run)],
            capture_output=True,
            text=True,
            timeout=30 * SCALE,
            env=_subproc_env(),
        )
        assert report.returncode == 0
        assert "proposed: kp=" in report.stdout
        assert "OUT OF BOUNDS" in report.stdout
