"""Driver tests for ``arlo validate run`` (X2 design §(a)–(e)).

Every exit class is exercised against the deterministic virtual-clock
FakePidBoard: success (0), abort (3), NACK (4), precondition (5), and
validation failure (6). Artifact layout and the offline report rendering
are checked against the run dir the driver writes.
"""

from __future__ import annotations

import json

import pytest
from arlobot.gen import codec
from arlobot.validate import artifacts
from arlobot.validate.baseline import Baseline
from arlobot.validate.run import ValidateConfig, run_validation
from cal_fakes import VClock
from validate_fakes import FakePidBoard, default_cal_body


def _empty_cal_body() -> bytes:
    return codec.cal_table_encode(
        codec.CalTableFields(
            n_left=0,
            n_right=0,
            reserved=(0, 0),
            pwm_l_us=(0,) * 16,
            cps_l=(0,) * 16,
            pwm_r_us=(0,) * 16,
            cps_r=(0,) * 16,
            table_crc=0,
        )
    )


def run(board, tmp_path, **cfg_kwargs) -> tuple[int, object]:
    cfg = ValidateConfig(out_dir=tmp_path / "run", **cfg_kwargs)
    result = run_validation(board, cfg, clock=board.clock.now, print_fn=lambda s: None)
    return result.exit_code, result


def test_full_run_measured_mode(tmp_path):
    board = FakePidBoard(VClock())
    code, result = run(board, tmp_path)
    assert code == 0, result.message
    assert result.summary is not None
    assert [p["name"] for p in result.summary["profiles"]] == [
        "straight-fwd",
        "straight-bwd",
        "rotate-cw",
        "rotate-ccw",
        "wheel-sweep-left",
        "wheel-sweep-right",
    ]
    assert all(p["verdict"] == "MEASURED" for p in result.summary["profiles"])
    # Artifacts: six numbered jsonl files + summary.json, header first.
    files = sorted(p.name for p in (tmp_path / "run").iterdir())
    assert files == [
        "01-straight-fwd.jsonl",
        "02-straight-bwd.jsonl",
        "03-rotate-cw.jsonl",
        "04-rotate-ccw.jsonl",
        "05-wheel-sweep-left.jsonl",
        "06-wheel-sweep-right.jsonl",
        "summary.json",
    ]
    first = (tmp_path / "run" / "01-straight-fwd.jsonl").read_text().splitlines()[0]
    header = json.loads(first)
    assert header["schema"] == artifacts.RUN_SCHEMA
    assert header["profile"] == "straight-fwd"
    kinds = {
        json.loads(line)["kind"]
        for line in (tmp_path / "run" / "01-straight-fwd.jsonl")
        .read_text()
        .splitlines()
    }
    assert {"status", "odom"} <= kinds
    # Sweep files carry SAMPLE records too.
    kinds = {
        json.loads(line)["kind"]
        for line in (tmp_path / "run" / "05-wheel-sweep-left.jsonl")
        .read_text()
        .splitlines()
    }
    assert "sample" in kinds
    # The board's telem.sample_hz was owned and restored.
    assert board.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)] == 0.0


def test_sweep_metrics_are_small_on_healthy_board(tmp_path):
    board = FakePidBoard(VClock())
    code, result = run(board, tmp_path)
    assert code == 0
    sweep = next(
        p for p in result.summary["profiles"] if p["name"] == "wheel-sweep-left"
    )
    rms = [
        m["measured"]
        for name, m in sweep["metrics"].items()
        if name.endswith("_rms_cps")
    ]
    assert rms and all(v is not None and v < 50.0 for v in rms)
    stalls = [
        m["measured"]
        for name, m in sweep["metrics"].items()
        if name.endswith("_stall_frac")
    ]
    assert stalls and all(v == 0.0 for v in stalls)


def test_run_with_baseline_passes(tmp_path):
    # Values are the fake board's natural steady-window magnitudes with
    # margin: the plant lag leaves a ~0.03 m/s RMS tail whose exact value
    # depends on window phase, so the gate must sit above it (a real
    # baseline is generated the same way — see baseline/README.md).
    baseline = Baseline(
        values={
            "straight-fwd:v_rms_mps": 0.02,
            "straight-fwd:heading_drift_deg": 5.0,
            "straight-bwd:v_rms_mps": 0.02,
            "straight-bwd:heading_drift_deg": 5.0,
            "rotate-cw:w_rms_rps": 0.05,
            "rotate-cw:hold_radius_m": 0.05,
            "rotate-ccw:w_rms_rps": 0.05,
            "rotate-ccw:hold_radius_m": 0.05,
        }
    )
    board = FakePidBoard(VClock())
    code, result = run(
        board, tmp_path, baseline=baseline, profiles=("straight-fwd", "rotate-cw")
    )
    assert code == 0, result.message
    assert all(p["verdict"] == "PASS" for p in result.summary["profiles"])


def test_run_fails_over_baseline_exit_six(tmp_path):
    # The noise floor keeps a zero baseline from being the failure signal:
    # the board must actually mis-track, here by a 15 % authority shortfall
    # that leaves v_meas well above the floor all window.
    baseline = Baseline(values={"straight-fwd:v_rms_mps": 1e-9})
    board = FakePidBoard(VClock(), speed_gain=0.85)
    code, result = run(board, tmp_path, baseline=baseline, profiles=("straight-fwd",))
    assert code == 6
    assert result.summary["profiles"][0]["verdict"] == "FAIL"


def test_stall_fails_even_without_baseline(tmp_path):
    # The stall gate is fixed, not baseline-derived: a stuck wheel fails
    # even in metrics-only (MEASURED) mode.
    board = FakePidBoard(VClock(), stall_wheel="left")
    code, result = run(board, tmp_path, profiles=("wheel-sweep-left",))
    assert code == 6
    prof = result.summary["profiles"][0]
    assert prof["verdict"] == "FAIL"
    assert any(
        m["verdict"] == "FAIL" and name.endswith("_stall_frac")
        for name, m in prof["metrics"].items()
    )


def test_report_renders_from_run_dir(tmp_path):
    board = FakePidBoard(VClock())
    code, result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 0
    summary = artifacts.load_summary(result.run_dir)
    lines = artifacts.render_summary(summary)
    assert lines[0].startswith("validate: board 0x5eed0001")
    assert any("straight-fwd: MEASURED" in line for line in lines)
    assert lines[-1] == "overall: MEASURED"


# -- exit class 3 / 4 / 5 -------------------------------------------------------


def test_estop_mid_run_aborts(tmp_path):
    board = FakePidBoard(VClock(), estop_at=3.0)
    code, result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 3
    assert "ESTOP" in result.message


def test_link_loss_aborts(tmp_path):
    board = FakePidBoard(VClock(), link_dead_at=3.0)
    code, _result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 3


def test_nack_maps_to_rejected(tmp_path):
    board = FakePidBoard(VClock(), nack_ids=(int(codec.MsgId.SET_MODE),))
    code, _result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 4


@pytest.mark.parametrize(
    "kwargs",
    [
        {"start_mode": int(codec.Mode.PID)},  # not IDLE
        {"initial_flags": int(codec.StatusFlag.ESTOP_LATCHED)},
        {"initial_flags": int(codec.StatusFlag.FW_FAULT)},
        {"initial_flags": int(codec.StatusFlag.NVM_ERROR)},
    ],
)
def test_precondition_refusals(tmp_path, kwargs):
    board = FakePidBoard(VClock(), **kwargs)
    code, _result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 5


def test_sweep_without_cal_table_refused(tmp_path):
    board = FakePidBoard(VClock(), cal_body=_empty_cal_body())
    code, result = run(board, tmp_path, profiles=("wheel-sweep-left",))
    assert code == 5
    assert "calibration" in result.message or "cal" in result.message


def test_unknown_profile_and_speed_scale_refused(tmp_path):
    board = FakePidBoard(VClock())
    code, _ = run(board, tmp_path, profiles=("nope",))
    assert code == 5
    board = FakePidBoard(VClock())
    code, _ = run(board, tmp_path, profiles=("straight-fwd",), speed_scale=1.5)
    assert code == 5


def test_speed_scale_scales_down_only(tmp_path):
    board = FakePidBoard(VClock())
    code, result = run(board, tmp_path, profiles=("straight-fwd",), speed_scale=0.5)
    assert code == 0
    entry = result.summary["profiles"][0]
    # v = 0.1 m/s instead of 0.2: still tracked, and the plan is recorded.
    assert entry["verdict"] == "MEASURED"
    header = json.loads(
        (result.run_dir / "01-straight-fwd.jsonl").read_text().splitlines()[0]
    )
    assert header["plan"]["segments"] == [[0.1, 0.0]]


def test_default_cal_body_round_trips():
    table = codec.cal_table_decode(default_cal_body(n=6, cps_max=3000))
    assert table.n_left == 6 and table.cps_l[5] == 3000
