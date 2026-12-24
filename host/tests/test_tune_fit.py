"""test_tune_fit.py — X1 tuner math on synthetic records with known truth.

The acceptance evidence for the fit + synthesis math (bead arlobot-5b5.1.2):
recover a known FOPDT from an open-loop step record, recover the plant from
a *closed-loop* record (PID-driven PWM, exactly what the capture sees),
and pin the ZN-PI arithmetic, the IAE metric, and the bounds verdict.
"""

from __future__ import annotations

import math

import pytest
from arlobot.tune.fit import (
    FitError,
    FopdtFit,
    fit_fopdt,
    iae,
    zn_pi_synthesis,
)

DT = 0.02  # the sim tick (50 Hz effective SAMPLE rate)


def simulate_fopdt(
    u: list[float], *, gain: float, tau_s: float, theta_s: float, dt: float = DT
) -> list[float]:
    """Ground-truth FOPDT response, same discretization as plant.c."""
    delay = round(theta_s / dt)
    y: list[float] = []
    yy = 0.0
    for i in range(len(u)):
        src = i - delay
        u_lag = u[src] if src >= 0 else 0.0
        yy = yy + (u_lag - yy) * (dt / (tau_s + dt))
        y.append(yy * gain)
    return y


def closed_loop_record(
    *,
    kp: float,
    ki: float,
    step_mps: float,
    n: int,
    plant_k_cps_per_us: float = 9.0,
    plant_tau_s: float = 0.06,
    mps_per_cps: float = 2.0 * math.pi * 0.0775 / 2000.0,
    clamp_us: float = 500.0,
    integral_clamp: float = 500.0,
):
    """Replay the firmware PID law (pid.c units) over the sim plant.

    Returns (t_s, pwm_us, speed_mps) — the same triple the capture
    assembles from SAMPLE frames (cps converted to m/s upstream).
    """
    t: list[float] = []
    u: list[float] = []
    y: list[float] = []
    yy = 0.0
    integral = 0.0
    out = 0.0
    meas = 0.0
    for i in range(n):
        sp = step_mps if i >= 25 else 0.0
        err = sp - meas
        integral = max(-integral_clamp, min(integral_clamp, integral + ki * err * DT))
        out = max(-clamp_us, min(clamp_us, kp * err + integral))
        yy = yy + (out - yy) * (DT / (plant_tau_s + DT))
        meas = yy * plant_k_cps_per_us * mps_per_cps
        t.append(i * DT)
        u.append(out)
        y.append(meas)
    return t, u, y


class TestOpenLoopFit:
    def test_recovers_known_fopdt(self):
        n = 250
        u = [0.0] * 25 + [140.0] * (n - 25)
        t = [i * DT for i in range(n)]
        y = simulate_fopdt(u, gain=0.002, tau_s=0.06, theta_s=0.02)
        fit = fit_fopdt(t, u, y)
        assert fit.gain_mps_per_us == pytest.approx(0.002, rel=0.05)
        assert fit.tau_s == pytest.approx(0.06, rel=0.15)
        assert fit.theta_s == pytest.approx(0.02, abs=DT)
        assert fit.rms_error_mps < 5e-4

    def test_recovers_slower_plant(self):
        # a slower, weaker plant (closer to a real motor): K larger, τ larger
        n = 400
        u = [0.0] * 30 + [120.0] * (n - 30)
        t = [i * DT for i in range(n)]
        y = simulate_fopdt(u, gain=0.004, tau_s=0.30, theta_s=0.04)
        fit = fit_fopdt(t, u, y)
        assert fit.gain_mps_per_us == pytest.approx(0.004, rel=0.05)
        assert fit.tau_s == pytest.approx(0.30, rel=0.15)


class TestClosedLoopFit:
    """The capture records the *closed loop*: PWM is the PID output, not a
    step. The input-error fit must still identify the open-loop plant."""

    def test_recovers_plant_from_pid_record(self):
        t, u, y = closed_loop_record(kp=150.0, ki=1500.0, step_mps=0.2, n=300)
        fit = fit_fopdt(t, u, y)
        true_k = 9.0 * 2.0 * math.pi * 0.0775 / 2000.0
        assert fit.gain_mps_per_us == pytest.approx(true_k, rel=0.10)
        assert fit.tau_s == pytest.approx(0.06, rel=0.25)

    def test_weak_gains_still_identifiable(self):
        # factory-default-like gains: tiny PWM motion, slow integral
        t, u, y = closed_loop_record(kp=2.95, ki=2.8, step_mps=0.2, n=300)
        fit = fit_fopdt(t, u, y)
        assert fit.gain_mps_per_us > 0.0
        assert fit.n_samples == len(t)


class TestFitErrors:
    def test_too_short(self):
        with pytest.raises(FitError):
            fit_fopdt([i * DT for i in range(10)], [0.0] * 10, [0.0] * 10)

    def test_flat_input_rejected(self):
        n = 100
        with pytest.raises(FitError, match="no input excitation"):
            fit_fopdt([i * DT for i in range(n)], [80.0] * n, [0.1] * n)

    def test_non_increasing_time_rejected(self):
        n = 100
        t = [i * DT for i in range(n)]
        t[50] = t[49]
        with pytest.raises(FitError, match="strictly increasing"):
            fit_fopdt(t, [0.0] * 25 + [80.0] * (n - 25), [0.0] * n)

    def test_misaligned_arrays_rejected(self):
        with pytest.raises(FitError):
            fit_fopdt([i * DT for i in range(50)], [0.0] * 50, [0.0] * 49)


class TestZnSynthesis:
    def test_pi_arithmetic(self):
        fit = FopdtFit(
            gain_mps_per_us=0.004,
            tau_s=0.30,
            theta_s=0.05,
            rms_error_mps=1e-4,
            n_samples=200,
            sample_dt_s=DT,
        )
        p = zn_pi_synthesis(fit)
        # Kp = 0.9·τ/(K·θ) = 0.9·0.30/(0.004·0.05) = 1350
        assert p.kp == pytest.approx(1350.0)
        assert p.ti_s == pytest.approx(10 * 0.05 / 3)
        assert p.ki == pytest.approx(p.kp / p.ti_s)
        assert p.kd == 0.0
        assert not p.theta_clamped

    def test_small_theta_clamped_and_flagged(self):
        fit = FopdtFit(
            gain_mps_per_us=0.002,
            tau_s=0.06,
            theta_s=0.0,  # grid floor: not identifiable
            rms_error_mps=1e-4,
            n_samples=200,
            sample_dt_s=DT,
        )
        p = zn_pi_synthesis(fit)
        assert p.theta_clamped
        assert p.theta_used_s == pytest.approx(DT)
        # clamping θ up lowers kp vs the unclamped (infinite) value
        assert p.kp == pytest.approx(0.9 * 0.06 / (0.002 * DT))

    def test_bounds_flag(self):
        # strong plant (large K) → ZN gains land inside [0,100]
        good = FopdtFit(0.4, 0.05, 0.02, 1e-4, 200, DT)
        bad = FopdtFit(0.002, 0.06, 0.02, 1e-4, 200, DT)  # the sim plant
        assert zn_pi_synthesis(good).in_bounds
        assert not zn_pi_synthesis(bad).in_bounds


class TestIae:
    def test_known_area(self):
        # constant error of 1.0 over 2 s → IAE = 2.0
        t = [i * 0.1 for i in range(21)]
        assert iae(t, [2.0] * 21, [1.0] * 21) == pytest.approx(2.0)

    def test_trapezoidal_not_rectangle(self):
        # error ramps 0 → 2 over 1 s: triangle area = 1.0
        t = [i * 0.1 for i in range(11)]
        err_target = [i * 0.2 for i in range(11)]
        assert iae(t, err_target, [0.0] * 11) == pytest.approx(1.0)

    def test_misaligned_rejected(self):
        with pytest.raises(FitError):
            iae([0.0, 1.0], [1.0], [0.0, 0.0])
