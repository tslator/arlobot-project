"""Per-profile tracking metrics computed from captured frames.

X2 design (arlobot-5b5.2.1) §(c). Every metric compares what the board
*reported about itself* against what it was commanded, so host-side model
constants never enter the numbers:

* straight / rotate: RMS tracking error against the commanded setpoint,
  using STATUS ``v_meas``/``w_meas`` (the same values the PID loop closes
  on) sampled at the status rate.
* wheel sweep: RMS error between the board's own ``SAMPLE.cps_*`` and
  ``SAMPLE.tgt_cps_*`` per staircase step, so the host never needs to know
  the board's ticks-per-revolution or wheel geometry.

Each metric also reports a data-quality flag: too few samples inside the
measurement window is a FAIL, never a silently missing row.
"""

from __future__ import annotations

import math
import statistics
from collections.abc import Sequence
from dataclasses import dataclass


@dataclass(frozen=True)
class MetricResult:
    """One measured value with its threshold and pass/fail verdict.

    ``value`` is ``None`` when the measurement could not be made (too few
    samples); that is always a FAIL with ``note`` explaining why.
    """

    name: str
    value: float | None
    threshold: float | None
    passed: bool
    note: str = ""

    def as_dict(self) -> dict:
        return {
            "name": self.name,
            "value": self.value,
            "threshold": self.threshold,
            "passed": self.passed,
            "note": self.note,
        }


def _rms(errors: Sequence[float]) -> float:
    return math.sqrt(sum(e * e for e in errors) / len(errors))


def _passes(value: float, threshold: float | None) -> bool:
    return threshold is None or value <= threshold + 1e-12


def _window(
    frames, t0_ms: int, skip_s: float, hold_s: float, attr: str = "t_ms"
) -> list:
    """Frames inside [t0 + skip_s, t0 + skip_s + hold_s] on their own clock.

    ``attr`` selects the frame's own timestamp field (STATUS carries
    ``uptime_ms``, ODOM/SAMPLE carry ``t_ms``).
    """
    lo = t0_ms + int(skip_s * 1000)
    hi = lo + int(hold_s * 1000)
    return [f for f in frames if lo <= getattr(f, attr) <= hi]


def _rate_metric(
    name: str,
    errors: list[float],
    threshold: float | None,
    min_samples: int,
) -> MetricResult:
    if len(errors) >= min_samples:
        val = _rms(errors)
        return MetricResult(
            name, val, threshold, _passes(val, threshold), f"{len(errors)} frames"
        )
    return MetricResult(
        name, None, threshold, False, f"only {len(errors)} frames in window"
    )


def straight_metrics(
    status_frames,
    odom_frames,
    v_cmd_mps: float,
    *,
    steady_skip_s: float,
    hold_s: float,
    rms_thresh: float | None,
    heading_thresh_deg: float | None,
    min_samples: int = 5,
) -> list[MetricResult]:
    """Velocity tracking RMS plus heading drift for a straight drive.

    Velocity error uses STATUS frames (the PID's own feedback path);
    heading drift uses ODOM frames (the integrated pose). Both windows
    skip the acceleration ramp via ``steady_skip_s``.
    """
    results: list[MetricResult] = []

    if status_frames:
        win = _window(
            status_frames,
            status_frames[0].uptime_ms,
            steady_skip_s,
            hold_s,
            attr="uptime_ms",
        )
        errs = [f.v_meas - v_cmd_mps for f in win if math.isfinite(f.v_meas)]
    else:
        errs = []
    results.append(_rate_metric("v_rms_mps", errs, rms_thresh, min_samples))

    if odom_frames:
        win = _window(odom_frames, odom_frames[0].t_ms, steady_skip_s, hold_s)
        thetas = [f.theta for f in win if math.isfinite(f.theta)]
    else:
        thetas = []
    if len(thetas) >= min_samples:
        drift = _heading_drift_deg(thetas)
        results.append(
            MetricResult(
                "heading_drift_deg",
                drift,
                heading_thresh_deg,
                _passes(drift, heading_thresh_deg),
                f"{len(thetas)} odom frames",
            )
        )
    else:
        results.append(
            MetricResult(
                "heading_drift_deg",
                None,
                heading_thresh_deg,
                False,
                f"only {len(thetas)} odom frames in window",
            )
        )
    return results


def _heading_drift_deg(thetas: Sequence[float]) -> float:
    """Max |θ − θ₀| over the window, unwrapped, in degrees."""
    base = thetas[0]
    worst = 0.0
    prev = base
    for th in thetas[1:]:
        # Unwrap against the previous sample to survive ±π wraps.
        while th - prev > math.pi:
            th -= 2 * math.pi
        while th - prev < -math.pi:
            th += 2 * math.pi
        prev = th
        worst = max(worst, abs(th - base))
    return math.degrees(worst)


def rotate_metrics(
    status_frames,
    odom_frames,
    w_cmd_rps: float,
    *,
    steady_skip_s: float,
    hold_s: float,
    rms_thresh: float | None,
    radius_thresh_m: float | None,
    min_samples: int = 5,
) -> list[MetricResult]:
    """Rate tracking RMS plus max in-place hold radius for a rotation."""
    results: list[MetricResult] = []

    if status_frames:
        win = _window(
            status_frames,
            status_frames[0].uptime_ms,
            steady_skip_s,
            hold_s,
            attr="uptime_ms",
        )
        errs = [f.w_meas - w_cmd_rps for f in win if math.isfinite(f.w_meas)]
    else:
        errs = []
    results.append(_rate_metric("w_rms_rps", errs, rms_thresh, min_samples))

    if odom_frames:
        win = _window(odom_frames, odom_frames[0].t_ms, steady_skip_s, hold_s)
        radii = [
            math.hypot(f.x, f.y)
            for f in win
            if math.isfinite(f.x) and math.isfinite(f.y)
        ]
    else:
        radii = []
    if len(radii) >= min_samples:
        val = max(radii)
        results.append(
            MetricResult(
                "hold_radius_m",
                val,
                radius_thresh_m,
                _passes(val, radius_thresh_m),
                f"{len(radii)} odom frames",
            )
        )
    else:
        results.append(
            MetricResult(
                "hold_radius_m",
                None,
                radius_thresh_m,
                False,
                f"only {len(radii)} odom frames in window",
            )
        )
    return results


def sweep_metrics(
    sample_frames,
    wheel: str,
    boundaries_ms: Sequence[int],
    *,
    ramp_s: float,
    rms_thresh: float | None,
    stall_floor_cps: int,
    stall_fraction: float,
    min_samples: int = 3,
    window_s: float | None = None,
) -> list[MetricResult]:
    """Per-wheel CPS tracking across a staircase sweep.

    ``boundaries_ms`` is the board-clock timestamp of each commanded step
    (captured by the driver as it sent the step), so step windows anchor
    to the commands themselves and are immune to host/board clock skew
    and to the board's cps units. Within a step the board's own plateau
    ``tgt_cps_*`` (its median) is the reference, so board-side
    calibration units never reach the host metrics. The first ``ramp_s``
    of every step is excluded so the acceleration transient does not
    count as tracking error. ``window_s``, when given, caps the final
    step's window at the commanded dwell so post-run ramp-down frames
    are never attributed to it. One RMS row per step plus one stall row per
    step whose |target| ≥ ``stall_floor_cps``; a frame counts as stalled
    when its measured cps is below ``stall_fraction`` of the step target
    (a wheel stuck at its static floor reports near-zero cps there).
    """
    cps_attr = "cps_l" if wheel == "left" else "cps_r"
    tgt_attr = "tgt_cps_l" if wheel == "left" else "tgt_cps_r"

    n = len(boundaries_ms)
    if n == 0:
        return [MetricResult("steps", None, rms_thresh, False, "no step boundaries")]

    groups: list[list] = [[] for _ in range(n)]
    for f in sample_frames:
        cps = getattr(f, cps_attr)
        tgt = getattr(f, tgt_attr)
        if not (math.isfinite(cps) and math.isfinite(tgt)):
            continue
        if f.t_ms < boundaries_ms[0]:
            continue  # pre-first-step frames (lead-in residue)
        idx = 0
        for i, b in enumerate(boundaries_ms):
            if f.t_ms >= b:
                idx = i
        if (
            window_s is not None
            and idx == n - 1
            and f.t_ms > boundaries_ms[-1] + int(window_s * 1000)
        ):
            continue  # post-dwell frames (ramp-down) are not part of the last step
        groups[idx].append(f)

    results: list[MetricResult] = []
    for idx, frames in enumerate(groups):
        label = f"step{idx}"
        if frames:
            lo_ms = frames[0].t_ms + int(ramp_s * 1000)
            win = [f for f in frames if f.t_ms >= lo_ms]
        else:
            win = []
        if win:
            tgt_ref = statistics.median(getattr(f, tgt_attr) for f in win)
            errs = [float(getattr(f, cps_attr) - tgt_ref) for f in win]
        else:
            tgt_ref = None
            errs = []
        results.append(_rate_metric(f"{label}_rms_cps", errs, rms_thresh, min_samples))

        if tgt_ref is None:
            results.append(
                MetricResult(
                    f"{label}_stall_frac",
                    None,
                    stall_fraction,
                    False,
                    f"no sample frames after ramp (step {idx})",
                )
            )
        elif abs(tgt_ref) >= stall_floor_cps:
            limit = stall_fraction * abs(tgt_ref)
            stalled = sum(1 for f in win if abs(getattr(f, cps_attr)) < limit)
            frac = stalled / len(win)
            results.append(
                MetricResult(
                    f"{label}_stall_frac",
                    frac,
                    stall_fraction,
                    frac <= stall_fraction,
                    f"{stalled}/{len(win)} frames below "
                    f"{stall_fraction:.0%} of tgt={tgt_ref:.0f} cps",
                )
            )
        # Target below the stall floor: no stall row (a quiet wheel is
        # not stalled, it is simply commanded near zero).
    return results
