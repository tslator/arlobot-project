"""fit.py — FOPDT fit + Ziegler–Nichols PI synthesis (X1 design (a)).

The capture runs with the MCU's own PID closing the loop, so the recorded
``pwm_*_us`` is *not* a step even though the commanded velocity is. The fit
therefore uses the input-error method: simulate the candidate FOPDT model
driven by the recorded PWM record and compare its output against the
recorded wheel rate. That identifies the open-loop plant from closed-loop
data, which is what ZN synthesis requires (design (a): "the MCU's own PID
closes the loop; the host is a passive recorder").

Pure stdlib and deterministic: a fixed grid over (dead time θ, time
constant τ) with the process gain K solved in closed form per grid point
(linear least squares). No numpy dependency (host v1 stays stdlib-only,
same discipline as the cal package).

Units contract (design (a)/(e)): the firmware PID works in m/s errors and
µs outputs (``firmware/core/pid.c``), so K is (m/s)/µs, kp is µs/(m/s),
ki is µs/((m/s)·s), and kd is µs·s/(m/s). Callers convert SAMPLE cps to
m/s with the kinematics from the capture's config snapshot.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

# ZN reaction-curve PI row: Kp = 0.9·τ/(K·θ), Ti = 10θ/3 (the same ZN
# table family the reference atune.py applied to its Ku/Pu).
ZN_PI_KP_FACTOR = 0.9
ZN_PI_TI_FACTOR = 10.0 / 3.0

# ROM bounds for pid.* keys (safety-v0 §7, protocol §7).
GAIN_BOUNDS = (0.0, 100.0)

# Fit grid: θ spans 0..10 sample periods in one-sample steps (the sim
# plant has no transport delay; θ there is quantization + one-tick
# measurement lag), τ spans one sample period to 2 s on a 24-point log
# grid. Fixed sizes keep the search deterministic and cheap. A second
# local pass refines τ around the coarse best (same deterministic rule).
THETA_MAX_SAMPLES = 10
TAU_GRID_POINTS = 24
TAU_MAX_S = 2.0
REFINE_FACTOR = 1.6
REFINE_POINTS = 12


class FitError(Exception):
    """The record cannot support a fit (too short, non-monotone, no
    excitation). Callers map this to a precondition failure, never a
    silent bad proposal."""


@dataclass(frozen=True)
class FopdtFit:
    """One-wheel FOPDT model: y(s) = K·e^(−θs)/(τs+1) driven by the
    recorded PWM input."""

    gain_mps_per_us: float
    tau_s: float
    theta_s: float
    rms_error_mps: float
    n_samples: int
    sample_dt_s: float
    theta_clamped: bool = False


@dataclass(frozen=True)
class PiProposal:
    """ZN-PI synthesis result for one wheel, with the bounds verdict the
    apply gate needs (design (e))."""

    kp: float
    ki: float
    kd: float
    ti_s: float
    theta_used_s: float
    theta_clamped: bool
    in_bounds: bool


def _geomspace(lo: float, hi: float, n: int) -> list[float]:
    if n == 1:
        return [lo]
    k = math.log(hi / lo) / (n - 1)
    return [lo * math.exp(i * k) for i in range(n)]


def _simulate_fopdt(
    t_s: list[float], u: list[float], *, tau_s: float, delay_samples: int
) -> list[float]:
    """Unit-gain FOPDT response driven by ``u`` on grid ``t_s``.

    Same implicit discretization the sim plant uses (``plant.c``:
    ``alpha = dt/(dt+tau)``), so a fit against the sim recovers the plant
    parameters without a discretization bias. The output is linear in the
    gain, so the caller scales this unit response by the solved K.
    """
    y = [0.0] * len(t_s)
    for i in range(1, len(t_s)):
        src = i - delay_samples
        u_lag = u[src] if src >= 0 else 0.0
        dt = t_s[i] - t_s[i - 1]
        y[i] = y[i - 1] + (u_lag - y[i - 1]) * (dt / (tau_s + dt))
    return y


def fit_fopdt(t_s: list[float], u_us: list[float], y_mps: list[float]) -> FopdtFit:
    """Fit FOPDT (K, τ, θ) to one wheel's record by input-error grid search.

    ``t_s`` strictly increasing (board clock seconds), ``u_us`` the applied
    PWM record, ``y_mps`` the measured wheel rate *relative to its pre-step
    baseline* (the plant has no output offset: zero PWM holds zero rate).
    Raises :class:`FitError` on unusable records.
    """
    n = len(t_s)
    if n < 20 or len(u_us) != n or len(y_mps) != n:
        raise FitError(f"need >= 20 aligned samples, got n={n}")
    diffs = [t_s[i] - t_s[i - 1] for i in range(1, n)]
    if any(d <= 0.0 for d in diffs):
        raise FitError("time axis not strictly increasing")
    diffs_sorted = sorted(diffs)
    dt_s = diffs_sorted[len(diffs_sorted) // 2]  # median dt
    span = t_s[-1] - t_s[0]
    if span < 0.5 or dt_s <= 0.0:
        raise FitError("record too short for a fit (< 0.5 s)")
    excitation = max(u_us) - min(u_us)
    if excitation <= 0.0:
        raise FitError("PWM record is flat — no input excitation")

    def best_for(tau_candidates: list[float]) -> tuple[float, float, float, float]:
        best: tuple[float, float, float, float] | None = None  # sse, K, tau, theta
        for delay in range(THETA_MAX_SAMPLES + 1):
            theta = delay * dt_s
            for tau in tau_candidates:
                g = _simulate_fopdt(t_s, u_us, tau_s=tau, delay_samples=delay)
                gg = sum(v * v for v in g)
                if gg <= 1e-12:
                    continue
                k_hat = sum(gv * yv for gv, yv in zip(g, y_mps)) / gg
                sse = sum((gv * k_hat - yv) ** 2 for gv, yv in zip(g, y_mps))
                if best is None or sse < best[0]:
                    best = (sse, k_hat, tau, theta)
        if best is None or best[1] <= 0.0:
            raise FitError("no positive-gain FOPDT fits the record")
        return best

    sse, k_hat, tau, theta = best_for(_geomspace(dt_s, TAU_MAX_S, TAU_GRID_POINTS))
    # Local refinement around the coarse best (log bracket, fixed count).
    sse, k_hat, tau, theta = best_for(
        _geomspace(tau / REFINE_FACTOR, tau * REFINE_FACTOR, REFINE_POINTS)
    )
    return FopdtFit(
        gain_mps_per_us=k_hat,
        tau_s=tau,
        theta_s=theta,
        rms_error_mps=math.sqrt(sse / n),
        n_samples=n,
        sample_dt_s=dt_s,
    )


def zn_pi_synthesis(
    fit: FopdtFit, *, bounds: tuple[float, float] = GAIN_BOUNDS
) -> PiProposal:
    """ZN reaction-curve PI gains for one fitted wheel (kd = 0, design (a)).

    A θ below one sample period is not identifiable (the grid floor), so
    it is clamped up to one sample period and flagged — the same
    conservative direction the design requires (smaller θ would inflate
    kp without evidence).
    """
    theta = fit.theta_s
    clamped = False
    if theta < fit.sample_dt_s:
        theta = fit.sample_dt_s
        clamped = True
    kp = ZN_PI_KP_FACTOR * fit.tau_s / (fit.gain_mps_per_us * theta)
    ti = ZN_PI_TI_FACTOR * theta
    ki = kp / ti
    lo, hi = bounds
    in_bounds = lo <= kp <= hi and lo <= ki <= hi
    return PiProposal(
        kp=kp,
        ki=ki,
        kd=0.0,
        ti_s=ti,
        theta_used_s=theta,
        theta_clamped=clamped,
        in_bounds=in_bounds,
    )


def iae(t_s: list[float], target: list[float], measured: list[float]) -> float:
    """Integral of |target − measured| over the record (trapezoidal).

    The relative-improvement metric for design (f): compare IAE across
    captures of the same step, never absolute gain values.
    """
    if len(t_s) != len(target) or len(t_s) != len(measured) or len(t_s) < 2:
        raise FitError("iae needs aligned target/measured arrays")
    total = 0.0
    for i in range(1, len(t_s)):
        e0 = abs(target[i - 1] - measured[i - 1])
        e1 = abs(target[i] - measured[i])
        total += 0.5 * (e0 + e1) * (t_s[i] - t_s[i - 1])
    return total
