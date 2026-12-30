"""Unit tests for the validate metric family, baseline store, and planning.

X2 design (arlobot-5b5.2.1) §(a)–(c): metric windows, stall gating,
baseline thresholds, and profile planning (including the §3 inverse
kinematics sign convention and board-limit clamping).
"""

from __future__ import annotations

import json
import math

import pytest
from arlobot.gen import codec
from arlobot.validate import metrics as M
from arlobot.validate.baseline import (
    BaselineError,
    load_baseline,
    write_baseline,
)
from arlobot.validate.profiles import (
    PROFILE_NAMES,
    STEADY_SETTLE_MARGIN_S,
    cal_side_cps_bounds,
    mps_per_cps,
    plan_profiles,
    steady_skip_s,
    sweep_targets,
    wheel_speed_to_cmd,
)
from validate_fakes import default_cal_body


def _status(t_ms: int, v_meas: float = 0.0, w_meas: float = 0.0):
    return codec.StatusFields(
        mode=int(codec.Mode.PID),
        flags=0,
        cmd_age_ms=0,
        v_cmd=0.0,
        w_cmd=0.0,
        v_meas=v_meas,
        w_meas=w_meas,
        uptime_ms=t_ms,
        packet_number=0,
        resync_count=0,
    )


def _odom(t_ms: int, x: float = 0.0, y: float = 0.0, theta: float = 0.0):
    return codec.OdomFields(
        x=x, y=y, theta=theta, v=0.0, w=0.0, enc_l=0, enc_r=0, t_ms=t_ms
    )


def _sample(t_ms: float, cps: float, tgt: float):
    return codec.SampleFields(
        t_ms=int(t_ms),
        pwm_l_us=1500,
        pwm_r_us=1500,
        cps_l=int(cps),
        cps_r=int(cps),
        tgt_cps_l=int(tgt),
        tgt_cps_r=int(tgt),
    )


# -- straight ----------------------------------------------------------------


def test_straight_metrics_pass_and_values():
    status = [_status(t, v_meas=0.2) for t in range(0, 6000, 100)]
    odom = [_odom(t) for t in range(0, 6000, 20)]
    res = {
        m.name: m
        for m in M.straight_metrics(
            status,
            odom,
            0.2,
            steady_skip_s=1.0,
            hold_s=6.0,
            rms_thresh=0.05,
            heading_thresh_deg=5.0,
        )
    }
    assert res["v_rms_mps"].value == pytest.approx(0.0)
    assert res["v_rms_mps"].passed
    assert res["heading_drift_deg"].value == pytest.approx(0.0)


def test_straight_metrics_window_skips_ramp():
    # Ramp frames (v=0) sit inside the skipped region; window frames track.
    status = [_status(t, v_meas=0.0 if t < 1000 else 0.2) for t in range(0, 6000, 100)]
    res = M.straight_metrics(
        status,
        [],
        0.2,
        steady_skip_s=1.5,
        hold_s=4.0,
        rms_thresh=None,
        heading_thresh_deg=None,
    )
    by = {m.name: m for m in res}
    assert by["v_rms_mps"].value == pytest.approx(0.0)
    # No ODOM frames → heading row is a FAIL with an explanatory note.
    assert by["heading_drift_deg"].value is None
    assert not by["heading_drift_deg"].passed
    assert "odom" in by["heading_drift_deg"].note


def test_straight_metrics_fail_over_threshold_and_too_few():
    status = [_status(t, v_meas=0.3) for t in range(0, 6000, 100)]
    res = M.straight_metrics(
        status,
        [],
        0.2,
        steady_skip_s=0.0,
        hold_s=6.0,
        rms_thresh=0.05,
        heading_thresh_deg=None,
    )
    assert not res[0].passed and res[0].value == pytest.approx(0.1)

    thin = [_status(t, v_meas=0.2) for t in (0, 100)]
    res = M.straight_metrics(
        thin,
        [],
        0.2,
        steady_skip_s=0.0,
        hold_s=6.0,
        rms_thresh=0.05,
        heading_thresh_deg=None,
    )
    assert res[0].value is None and not res[0].passed


def test_heading_drift_unwraps_across_pi():
    thetas = [math.pi - 0.01 + i * 0.01 for i in range(10)]  # crosses ±π
    drift = M._heading_drift_deg(thetas)
    assert drift == pytest.approx(math.degrees(0.09), abs=1e-6)


# -- rotate -------------------------------------------------------------------


def test_rotate_metrics_values():
    status = [_status(t, w_meas=0.5) for t in range(0, 6000, 100)]
    odom = [_odom(t, x=0.01 * math.sin(t / 500), y=0.01) for t in range(0, 6000, 20)]
    res = {
        m.name: m
        for m in M.rotate_metrics(
            status,
            odom,
            0.5,
            steady_skip_s=0.5,
            hold_s=6.0,
            rms_thresh=0.05,
            radius_thresh_m=0.05,
        )
    }
    assert res["w_rms_rps"].value == pytest.approx(0.0)
    # Frames sample sin() on a 20 ms grid, so the peak is only approximated.
    assert res["hold_radius_m"].value == pytest.approx(math.hypot(0.01, 0.01), abs=1e-4)
    assert res["hold_radius_m"].passed


def test_rotate_metrics_radius_over_threshold():
    odom = [_odom(t, x=0.2) for t in range(0, 6000, 20)]
    res = M.rotate_metrics(
        [_status(t, w_meas=0.5) for t in range(0, 6000, 100)],
        odom,
        0.5,
        steady_skip_s=0.0,
        hold_s=6.0,
        rms_thresh=None,
        radius_thresh_m=0.05,
    )
    assert not res[1].passed


# -- sweep ---------------------------------------------------------------------


def test_sweep_metrics_boundaries_and_ramp_exclusion():
    boundaries = [0, 1500]
    frames = []
    # Step 0: 0.5 s ramp (excluded), then good tracking at tgt 1000.
    for i in range(150):
        t = i * 10
        frames.append(_sample(t, 400 if t < 500 else 1005, 1000))
    # Step 1: stalls (measured pinned near zero against tgt 2000).
    for i in range(100):
        frames.append(_sample(1500 + i * 10, 20, 2000))
    res = {
        m.name: m
        for m in M.sweep_metrics(
            frames,
            "left",
            boundaries,
            ramp_s=0.5,
            rms_thresh=None,
            stall_floor_cps=100,
            stall_fraction=0.5,
        )
    }
    assert res["step0_rms_cps"].value == pytest.approx(5.0, abs=1.0)
    assert res["step0_stall_frac"].value == 0.0
    assert res["step1_stall_frac"].value == 1.0
    assert not res["step1_stall_frac"].passed


def test_sweep_metrics_uses_board_target_not_host_units():
    # Board reports its own (unit-mismatched) plateau target 3875 for a
    # host schedule of 3500: the metric must reference the board value.
    frames = [_sample(t, 3875, 3875) for t in range(600, 1500, 10)]
    res = M.sweep_metrics(
        frames,
        "left",
        [500],
        ramp_s=0.0,
        rms_thresh=None,
        stall_floor_cps=100,
        stall_fraction=0.5,
    )
    by = {m.name: m for m in res}
    assert by["step0_rms_cps"].value == pytest.approx(0.0)
    assert by["step0_stall_frac"].value == 0.0


def test_sweep_metrics_below_floor_has_no_stall_row():
    frames = [_sample(t, 20, 50) for t in range(0, 1000, 10)]
    res = M.sweep_metrics(
        frames,
        "left",
        [0],
        ramp_s=0.0,
        rms_thresh=None,
        stall_floor_cps=100,
        stall_fraction=0.5,
    )
    assert [m.name for m in res] == ["step0_rms_cps"]


def test_sweep_metrics_empty_inputs():
    res = M.sweep_metrics(
        [],
        "left",
        [],
        ramp_s=0.5,
        rms_thresh=None,
        stall_floor_cps=100,
        stall_fraction=0.5,
    )
    assert res[0].name == "steps" and not res[0].passed

    res = M.sweep_metrics(
        [],
        "left",
        [0],
        ramp_s=0.5,
        rms_thresh=None,
        stall_floor_cps=100,
        stall_fraction=0.5,
    )
    by = {m.name: m for m in res}
    assert by["step0_rms_cps"].value is None
    assert by["step0_stall_frac"].value is None and not by["step0_stall_frac"].passed


def test_metric_result_as_dict_roundtrip():
    m = M.MetricResult("x", 1.5, 2.0, True, "note")
    assert m.as_dict() == {
        "name": "x",
        "value": 1.5,
        "threshold": 2.0,
        "passed": True,
        "note": "note",
    }


# -- baseline -------------------------------------------------------------------


def test_baseline_threshold_and_missing(tmp_path):
    path = tmp_path / "baseline.json"
    write_baseline(path, {"straight-fwd:v_rms_mps": 0.01}, source_commit="abc")
    b = load_baseline(path)
    assert b.threshold_for("straight-fwd:v_rms_mps") == pytest.approx(0.03)
    assert b.threshold_for("straight-fwd:nope") is None


def test_baseline_custom_margin(tmp_path):
    path = tmp_path / "baseline.json"
    write_baseline(path, {"a:b": 1.0}, source_commit="abc")
    doc = json.loads(path.read_text())
    doc["margin"]["a:b"] = 2.0
    path.write_text(json.dumps(doc))
    assert load_baseline(path).threshold_for("a:b") == pytest.approx(2.0)


def test_baseline_load_errors(tmp_path):
    with pytest.raises(BaselineError):
        load_baseline(tmp_path / "missing.json")
    bad = tmp_path / "bad.json"
    bad.write_text("{not json")
    with pytest.raises(BaselineError):
        load_baseline(bad)
    wrong = tmp_path / "wrong.json"
    wrong.write_text('{"schema": "other", "values": {"a:b": 1}}')
    with pytest.raises(BaselineError):
        load_baseline(wrong)
    keyless = tmp_path / "keyless.json"
    keyless.write_text(
        '{"schema": "arlo-validate-baseline-v0", "values": {"novalue": 1}}'
    )
    with pytest.raises(BaselineError):
        load_baseline(keyless)


def test_committed_baseline_loads():
    """The packaged sim baseline is present and covers all six profiles."""
    from arlobot.validate.baseline import default_baseline_path

    b = load_baseline()
    assert default_baseline_path().is_file()
    for name in PROFILE_NAMES:
        assert any(key.startswith(name + ":") for key in b.values), name


# -- profiles ---------------------------------------------------------------------


SNAPSHOT = {
    int(codec.ConfigKeyId.LIM_V_MAX): 1.0,
    int(codec.ConfigKeyId.LIM_W_MAX): 3.0,
    int(codec.ConfigKeyId.KIN_TRACK_WIDTH): 0.3968,
    int(codec.ConfigKeyId.KIN_WHEEL_RADIUS): 0.0775,
    int(codec.ConfigKeyId.KIN_CPR): 2000.0,
}


def _cal_table(n=8, cps_max=3500):
    if n < 2:
        return codec.CalTableFields(
            n_left=n,
            n_right=n,
            reserved=(0, 0),
            pwm_l_us=(0,) * 16,
            cps_l=(0,) * 16,
            pwm_r_us=(0,) * 16,
            cps_r=(0,) * 16,
            table_crc=0,
        )
    return codec.cal_table_decode(default_cal_body(n=n, cps_max=cps_max))


def test_plan_all_profiles_shapes():
    plans = plan_profiles(
        PROFILE_NAMES, speed_scale=1.0, snapshot=SNAPSHOT, cal_table=_cal_table()
    )
    assert [p.name for p in plans] == list(PROFILE_NAMES)
    fwd, bwd, cw, ccw = plans[:4]
    assert fwd.segments == ((0.2, 0.0),)
    assert bwd.segments == ((-0.2, 0.0),)
    # pid.c convention: cw is negative w, ccw positive.
    assert cw.segments == ((0.0, -0.5),)
    assert ccw.segments == ((0.0, 0.5),)
    for p in plans[4:]:
        assert p.kind == "sweep"
        assert len(p.segments) == 7
        assert p.sweep_cps[0] == 0 and p.sweep_cps[-1] == 3500


def test_plan_speed_scale_and_board_limits():
    plans = plan_profiles(
        ("straight-fwd", "rotate-ccw"),
        speed_scale=0.5,
        snapshot={**SNAPSHOT, int(codec.ConfigKeyId.LIM_V_MAX): 0.05},
        cal_table=None,
    )
    assert plans[0].segments == ((0.05, 0.0),)  # clamped to lim.v_max
    assert plans[1].segments == ((0.0, 0.25),)


def _sweep_plan(name, *, v_max=1.0, w_max=3.0, speed_scale=1.0, cps_max=3500):
    snap = {
        **SNAPSHOT,
        int(codec.ConfigKeyId.LIM_V_MAX): v_max,
        int(codec.ConfigKeyId.LIM_W_MAX): w_max,
    }
    return plan_profiles(
        (name,),
        speed_scale=speed_scale,
        snapshot=snap,
        cal_table=_cal_table(cps_max=cps_max),
    )[0]


def _assert_sweep_honors_limits(plan, v_max, w_max, speed_scale=1.0):
    """Every segment within lim.v_max/lim.w_max, isolation kept, targets match."""
    track = SNAPSHOT[int(codec.ConfigKeyId.KIN_TRACK_WIDTH)]
    mpc = mps_per_cps(
        SNAPSHOT[int(codec.ConfigKeyId.KIN_WHEEL_RADIUS)],
        SNAPSHOT[int(codec.ConfigKeyId.KIN_CPR)],
    )
    assert len(plan.segments) == len(plan.sweep_cps)
    for (v, w), cps in zip(plan.segments, plan.sweep_cps):
        assert abs(v) <= v_max + 1e-12
        assert abs(w) <= w_max + 1e-12
        if v != 0.0:
            # wheel isolation survives the clamp: |w|/|v| == 2/track
            assert abs(w) / abs(v) == pytest.approx(2.0 / track)
        # reported cps matches the commanded one-wheel speed (s = 2v)
        assert 2.0 * abs(v) == pytest.approx(abs(cps) * mpc * speed_scale)


@pytest.mark.parametrize("side", ["left", "right"])
def test_plan_sweep_clamps_to_low_v_max(side):
    # 2·v_max = 0.6 < w_max·track ≈ 1.19 ⇒ the v limit binds.
    plan = _sweep_plan(f"wheel-sweep-{side}", v_max=0.3)
    _assert_sweep_honors_limits(plan, 0.3, 3.0)
    # The top of the sweep sits exactly at the cap (s = 2·v_max).
    v, w = plan.segments[-1]
    assert abs(v) == pytest.approx(0.3)
    # Sign convention: left ⇒ w negative, right ⇒ w positive.
    assert (w < 0) if side == "left" else (w > 0)
    # Clamped targets are reported lowered, staircase stays monotone.
    assert plan.sweep_cps[-1] < 3500
    assert all(b >= a for a, b in zip(plan.sweep_cps, plan.sweep_cps[1:]))


@pytest.mark.parametrize("side", ["left", "right"])
def test_plan_sweep_clamps_to_low_w_max(side):
    # w_max·track ≈ 0.397 < 2·v_max = 2.0 ⇒ the w limit binds.
    plan = _sweep_plan(f"wheel-sweep-{side}", w_max=1.0)
    _assert_sweep_honors_limits(plan, 1.0, 1.0)
    v, w = plan.segments[-1]
    track = SNAPSHOT[int(codec.ConfigKeyId.KIN_TRACK_WIDTH)]
    assert abs(w) == pytest.approx(1.0)  # s = w_max·track ⇒ |w| = w_max
    assert abs(v) == pytest.approx(0.5 * 1.0 * track)
    assert (w < 0) if side == "left" else (w > 0)


def test_plan_sweep_clamp_only_lowers_out_of_range_steps():
    # With the default limits no clamping occurs (top speed 3500·mpc ≈ 0.85
    # < min(2·1.0, 3.0·0.3968) ≈ 1.19): the plan matches the raw staircase.
    plain = _sweep_plan("wheel-sweep-left")
    mpc = mps_per_cps(
        SNAPSHOT[int(codec.ConfigKeyId.KIN_WHEEL_RADIUS)],
        SNAPSHOT[int(codec.ConfigKeyId.KIN_CPR)],
    )
    assert plain.sweep_cps == tuple(sweep_targets(0, 3500))
    assert plain.segments == tuple(
        wheel_speed_to_cmd(
            c * mpc, "left", SNAPSHOT[int(codec.ConfigKeyId.KIN_TRACK_WIDTH)]
        )
        for c in sweep_targets(0, 3500)
    )
    # With a binding v cap, in-range lower steps are unchanged and only the
    # out-of-range top steps are lowered to the cap.
    clamped = _sweep_plan("wheel-sweep-left", v_max=0.3)
    s_cap = 0.6
    for i, ((v, _), cps) in enumerate(zip(clamped.segments, clamped.sweep_cps)):
        raw = sweep_targets(0, 3500)[i] * mpc
        if raw <= s_cap:
            assert cps == pytest.approx(sweep_targets(0, 3500)[i])
            assert clamped.segments[i] == plain.segments[i]
        else:
            assert abs(v) == pytest.approx(s_cap / 2.0)
            assert cps == pytest.approx(s_cap / mpc)


def test_plan_sweep_speed_scale_and_limits():
    # --speed-scale applies before the clamp: top raw speed 3500·mpc·0.5 ≈
    # 0.426 exceeds s_cap = 2·0.2 = 0.4, so the top is clamped to v_max.
    plan = _sweep_plan("wheel-sweep-right", v_max=0.2, speed_scale=0.5)
    _assert_sweep_honors_limits(plan, 0.2, 3.0, speed_scale=0.5)
    assert plan.segments[-1][0] == pytest.approx(0.2)
    assert plan.sweep_cps[-1] < 3500


def test_plan_rejects_bad_inputs():
    with pytest.raises(ValueError):
        plan_profiles(("nope",), speed_scale=1.0, snapshot=SNAPSHOT, cal_table=None)
    with pytest.raises(ValueError):
        plan_profiles(
            ("straight-fwd",), speed_scale=1.5, snapshot=SNAPSHOT, cal_table=None
        )
    with pytest.raises(ValueError):
        plan_profiles(
            ("wheel-sweep-left",), speed_scale=1.0, snapshot=SNAPSHOT, cal_table=None
        )


def test_plan_sweep_without_cal_range_is_refused():
    empty = _cal_table(n=0)
    with pytest.raises(ValueError):
        plan_profiles(
            ("wheel-sweep-left",), speed_scale=1.0, snapshot=SNAPSHOT, cal_table=empty
        )


def test_cal_side_cps_bounds_and_sweep_targets():
    table = _cal_table(n=4, cps_max=3000)
    assert cal_side_cps_bounds(table, "left") == (0, 3000)
    assert cal_side_cps_bounds(table, "right") == (0, 3000)
    assert cal_side_cps_bounds(_cal_table(n=1), "left") is None
    assert sweep_targets(0, 100, 3) == [0, 50, 100]
    assert sweep_targets(100, 0, 3) == [0, 50, 100]  # monotone ascending
    with pytest.raises(ValueError):
        sweep_targets(0, 1, 1)


def test_wheel_speed_to_cmd_sign_convention():
    track = 0.4
    # Left-only speed s: v = s/2, w = −s/track (pid.c: left = v − w·L/2).
    v, w = wheel_speed_to_cmd(0.8, "left", track)
    assert (v, w) == pytest.approx((0.4, -2.0))
    assert v - w * track / 2 == pytest.approx(0.8)  # left wheel sees s
    assert v + w * track / 2 == pytest.approx(0.0)  # right wheel idle
    v, w = wheel_speed_to_cmd(0.8, "right", track)
    assert v + w * track / 2 == pytest.approx(0.8)
    assert v - w * track / 2 == pytest.approx(0.0)
    with pytest.raises(ValueError):
        wheel_speed_to_cmd(1.0, "left", 0.0)


def test_steady_skip_s():
    # v=0.2 at accel 1.0 → 0.2 s ramp × 1.5 + plant settle margin.
    assert steady_skip_s(0.2, 0.0, 1.0, 3.0) == pytest.approx(
        1.5 * 0.2 + STEADY_SETTLE_MARGIN_S
    )
    assert steady_skip_s(0.0, 0.0, 1.0, 3.0) == pytest.approx(STEADY_SETTLE_MARGIN_S)
