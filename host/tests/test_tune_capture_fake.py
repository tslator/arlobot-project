"""test_tune_capture_fake.py — X1 capture/apply/rollback against a scripted board.

The board-side evidence for bead arlobot-5b5.1.2 that does not need a
compiled sim: a full ``run_capture`` (precheck → snapshot → PID step →
fit → proposal), the two-gated apply with the out-of-bounds refusal,
snapshot rollback, the exit-class preconditions, and the acceptance
comparison "captured-and-applied gains track better than factory
defaults" — all against ``tune_fakes.TuneFakeBoard`` on a virtual
clock, so the whole file runs in well under a second. The sim-plant
truth here is K = 9 cps/µs × 2πr/cpr ≈ 0.00219 (m/s)/µs, τ = 60 ms.
"""

from __future__ import annotations

import math

import pytest
from arlobot.gen import codec
from arlobot.tune import artifacts
from arlobot.tune.apply import apply_proposal, rollback_from_snapshot
from arlobot.tune.fit import iae
from arlobot.tune.run import CaptureConfig, run_capture
from tune_fakes import TuneFakeBoard, VClock

MPS_PER_CPS = 2.0 * math.pi * 0.0775 / 2000.0
TRUE_K_MPS_PER_US = 9.0 * MPS_PER_CPS
TRUE_TAU_S = 0.06
PID_KEYS = (
    codec.ConfigKeyId.PID_KP_L,
    codec.ConfigKeyId.PID_KI_L,
    codec.ConfigKeyId.PID_KP_R,
    codec.ConfigKeyId.PID_KI_R,
)


def set_gains(board: TuneFakeBoard, kp: float, ki: float) -> None:
    """CFG_SET both wheels' kp/ki over the fake's command path."""
    for key in PID_KEYS:
        value = kp if "KP" in key.name else ki
        result = board.command(
            int(codec.MsgId.CFG_SET),
            codec.cfg_set_encode(codec.CfgSetFields(key=int(key), value=value)),
        )
        assert result.ok


def capture(board: TuneFakeBoard, clock: VClock, out, **kw):
    cfg = CaptureConfig(out_dir=out, assume_yes=True, **kw)
    return run_capture(board, cfg, clock=clock.now, print_fn=lambda s: None)


def set_cfg(board: TuneFakeBoard, key: codec.ConfigKeyId, value: float) -> None:
    result = board.command(
        int(codec.MsgId.CFG_SET),
        codec.cfg_set_encode(codec.CfgSetFields(key=int(key), value=value)),
    )
    assert result.ok


def iae_left_from_record(run_dir) -> float:
    """IAE (left wheel, target vs measured) straight from capture.jsonl."""
    samples = [
        s for s in artifacts.load_capture_samples(run_dir) if s["kind"] == "sample"
    ]
    t = [s["t_ms"] / 1000.0 for s in samples]
    tgt = [s["tl"] * MPS_PER_CPS for s in samples]
    meas = [s["cl"] * MPS_PER_CPS for s in samples]
    return iae(t, tgt, meas)


class TestCapture:
    def test_recovers_plant_and_flags_out_of_bounds(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        res = capture(board, clock, tmp_path / "run")
        assert res.exit_code == 0, res.message
        prop = artifacts.read_json(res.run_dir / artifacts.PROPOSAL_NAME)
        assert prop["schema"] == artifacts.PROPOSAL_SCHEMA
        assert prop["board_id"] == 0x0A1B2C3D
        for wheel in ("left", "right"):
            data = prop["wheels"][wheel]
            fit = data["fit"]
            assert fit["K_mps_per_us"] == pytest.approx(TRUE_K_MPS_PER_US, rel=0.20)
            assert fit["tau_s"] == pytest.approx(TRUE_TAU_S, rel=0.35)
            assert fit["n_samples"] > 100
            # ZN on this plant lands far above the frozen [0,100] bounds —
            # the documented sim bounds tension (bead notes).
            assert not data["proposal"]["in_bounds"]
            assert data["proposal"]["kd"] == 0.0
            # current_gains = the pre-capture snapshot (100/100 set above,
            # kd untouched at ROM defaults).
            assert data["current_gains"] == {
                "kp": pytest.approx(100.0),
                "ki": pytest.approx(100.0),
                "kd": pytest.approx(0.525 if wheel == "left" else 0.53),
            }
        # capture.jsonl holds the header (full config snapshot) + samples.
        header = artifacts.load_capture_header(res.run_dir)
        assert header["config_snapshot"]["pid.kp_l"] == 100.0
        assert header["config_snapshot"]["lim.v_max"] == 1.0
        samples = artifacts.load_capture_samples(res.run_dir)
        assert sum(1 for s in samples if s["kind"] == "sample") > 150
        # telem.sample_hz was owned and restored (cal ownership rule).
        assert board.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)] == 0.0
        assert board.mode == int(codec.Mode.IDLE)

    def test_improvement_vs_factory_defaults(self, tmp_path):
        """Acceptance: captured-and-applied (in-range) gains beat factory."""
        clock = VClock()
        board = TuneFakeBoard(clock)
        base = capture(board, clock, tmp_path / "factory", record_s=6.0)
        # Factory gains barely move the plant past the cps floor; the fit
        # may or may not converge, but the record is always complete.
        assert base.exit_code in (0, 5)
        iae_factory = iae_left_from_record(base.run_dir)
        assert iae_factory > 0.9 * 0.2 * 6.0  # ≈ no tracking at all

        set_gains(board, 100.0, 100.0)
        good = capture(board, clock, tmp_path / "good", record_s=6.0)
        assert good.exit_code == 0
        iae_good = artifacts.read_json(good.run_dir / artifacts.PROPOSAL_NAME)[
            "wheels"
        ]["left"]["iae_mps_s"]
        assert iae_good < 0.75 * iae_factory


class TestApplyGates:
    def _captured(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        res = capture(board, clock, tmp_path / "run")
        assert res.exit_code == 0
        return board, res.run_dir

    def test_needs_confirm(self, tmp_path):
        board, run = self._captured(tmp_path)
        res = apply_proposal(board, run, save=False, confirm=False)
        assert res.exit_code == 5
        assert board.saves == 0

    def test_out_of_bounds_refused_before_link(self, tmp_path):
        board, run = self._captured(tmp_path)
        before = dict(board.cfg)
        res = apply_proposal(board, run, save=True, confirm=True)
        assert res.exit_code == 4  # ZN proposal exceeds [0,100]
        assert board.cfg == before  # nothing touched
        assert not (run / artifacts.APPLY_NAME).exists()

    def test_in_range_apply_then_rollback(self, tmp_path):
        board, run = self._captured(tmp_path)  # snapshot gains = 100/100
        # Operator-clamped proposal: same file, gains pulled into bounds
        # (80/80 differs from both the snapshot and the later live value).
        prop = artifacts.read_json(run / artifacts.PROPOSAL_NAME)
        for data in prop["wheels"].values():
            data["proposal"].update(kp=80.0, ki=80.0, kd=0.0, in_bounds=True)
        artifacts.write_json(run / artifacts.PROPOSAL_NAME, prop)

        res = apply_proposal(board, run, save=True, confirm=True)
        assert res.exit_code == 0, res.message
        for key in PID_KEYS:
            assert board.cfg[int(key)] == 80.0
        assert board.saves == 1
        audit = artifacts.read_json(run / artifacts.APPLY_NAME)
        assert audit["mode"] == "proposal" and audit["saved"] is True

        # Someone moves the gains again; rollback must restore the
        # capture's pre-capture snapshot (100/100), not the applied 80.
        set_gains(board, 50.0, 50.0)
        res = rollback_from_snapshot(board, run, confirm=True)
        assert res.exit_code == 0, res.message
        for key in PID_KEYS:
            assert board.cfg[int(key)] == 100.0
        assert board.cfg[int(codec.ConfigKeyId.PID_KD_L)] == pytest.approx(0.525)
        assert board.cfg[int(codec.ConfigKeyId.PID_KD_R)] == pytest.approx(0.53)
        audit = artifacts.read_json(run / artifacts.APPLY_NAME)
        assert audit["mode"] == "rollback" and audit["saved"] is False

    def test_rollback_needs_confirm(self, tmp_path):
        board, run = self._captured(tmp_path)
        assert rollback_from_snapshot(board, run, confirm=False).exit_code == 5


class TestExitClasses:
    def test_step_above_v_max_refused(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        res = capture(board, clock, tmp_path / "r", step_mps=5.0)
        assert res.exit_code == 5
        assert "lim.v_max" in res.message

    def test_isolated_wheel_step_above_w_max_refused(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        # A left-only step of s is (s/2, −s/track): with lim.w_max lowered
        # to 2.0 rad/s, the default 0.2 m/s step needs 0.504 — fine — but
        # a 1.0 m/s step needs 2.52 → refused (step ≤ v_max passes first).
        set_cfg(board, codec.ConfigKeyId.LIM_W_MAX, 2.0)
        res = capture(board, clock, tmp_path / "ok", step_mps=0.2, wheel="left")
        assert res.exit_code == 0, res.message
        res = capture(board, clock, tmp_path / "r", step_mps=1.0, wheel="left")
        assert res.exit_code == 5
        assert "lim.w_max" in res.message

    def test_non_idle_mode_refused(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        board.mode = int(codec.Mode.PID)
        res = capture(board, clock, tmp_path / "r")
        assert res.exit_code == 5

    def test_latched_estop_refused(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        board.latch_estop()
        res = capture(board, clock, tmp_path / "r")
        assert res.exit_code == 5

    def test_midrun_estop_aborts_and_cleans_up(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        board.estop_at = 2.0  # virtual: during the record window
        res = capture(board, clock, tmp_path / "r")
        assert res.exit_code == 3
        assert board.mode == int(codec.Mode.IDLE)
        # config ownership restore still ran on the abort path
        assert board.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)] == 0.0

    def test_no_sample_stream_is_precondition(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        board.suppress_sample = True  # e.g. a pre-X1 sim binary
        res = capture(board, clock, tmp_path / "r")
        assert res.exit_code == 5
        assert "SAMPLE" in res.message


class TestReportCli:
    def test_offline_report(self, tmp_path, capsys):
        from arlobot.cli.main import main

        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        res = capture(board, clock, tmp_path / "run")
        assert res.exit_code == 0
        capsys.readouterr()
        rc = main(["tune", "report", str(res.run_dir)])
        out = capsys.readouterr().out
        assert rc == 0
        assert "proposed: kp=" in out
        assert "OUT OF BOUNDS" in out
        assert "not applied yet" in out

    def test_report_missing_dir(self, tmp_path, capsys):
        from arlobot.cli.main import main

        assert main(["tune", "report", str(tmp_path / "nope")]) == 5
