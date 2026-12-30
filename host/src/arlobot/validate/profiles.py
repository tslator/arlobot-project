"""profiles.py — the six v0 motion-validation profiles (X2 design §(a)).

Each profile is a short open-loop-commanded, closed-loop-measured motion:

* ``straight-fwd`` / ``straight-bwd`` — CMD_VEL(v=±0.2 m/s, w=0);
* ``rotate-cw`` / ``rotate-ccw`` — CMD_VEL(v=0, w=∓0.5 rad/s) (pid.c
  convention: positive w turns left-forward, i.e. counter-clockwise);
* ``wheel-sweep-left`` / ``wheel-sweep-right`` — a staircase of one-wheel
  cps targets across the wheel's calibrated range, commanded through the
  §3 inverse kinematics (left-only speed s ⇒ CMD_VEL(v=s/2, w=−s/track);
  right-only ⇒ (s/2, +s/track), per the frozen pid.c sign convention).

``--speed-scale`` only scales commands *down* (the CLI refuses f > 1);
planned commands are additionally clamped to the board's own lim.v_max /
lim.w_max from the config snapshot, so a board configured below the
profile defaults degrades instead of being NACKed. For sweeps the clamp
applies to the one-wheel speed (|s| ≤ min(2·v_max, w_max·track)), which
keeps the wheel-isolation ratio intact.

The sweep bounds come from the stored CAL_TABLE (per-side cps min/max of
the populated entries), so the sweep exercises exactly the range the
wheel was calibrated over.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

PROFILE_NAMES: tuple[str, ...] = (
    "straight-fwd",
    "straight-bwd",
    "rotate-cw",
    "rotate-ccw",
    "wheel-sweep-left",
    "wheel-sweep-right",
)

# X2 design §(a) nominal commands (before --speed-scale / board limits).
STRAIGHT_V_MPS = 0.2
ROTATE_W_RAD_S = 0.5

# Sweep staircase shape (X2 design §(a)): 7 steps across the calibrated
# cps range, 1.5 s dwell each; the first 0.5 s of every step is a ramp
# excluded from the tracking metric.
SWEEP_STEPS = 7
SWEEP_DWELL_S = 1.5
SWEEP_RAMP_EXCLUDE_S = 0.5

# Stall gate (X2 design §(c)): a step commanding at least this many cps
# fails when more than this fraction of its post-ramp samples report
# zero. A stall is always a failure — there is no baseline for it.
STALL_FLOOR_CPS = 100
STALL_FRACTION = 0.5

# Steady-window skip: time for the accel limiter to reach the command
# (|cmd| / lim.accel) times 1.5, plus a settle allowance. The margin is
# sized to the reference sim plant, not just the limiter: after a command
# edge the PID + friction plant takes ~2.3 s to settle, and a straight
# drive started from a rotating state yaws ~7 deg during that transient
# (asymmetric wheel loop gains). The window must start after it, or the
# heading metric measures the transient instead of steady tracking.
STEADY_SETTLE_MARGIN_S = 2.45
STEADY_RAMP_FACTOR = 1.5


@dataclass(frozen=True)
class ProfileParams:
    """One planned profile run: identity + commanded motion.

    ``kind`` selects the metric family in :mod:`arlobot.validate.metrics`;
    ``segments`` is the time-ordered list of ``(v_m_s, w_rad_s)``
    commands (one for straight/rotate, ``SWEEP_STEPS`` for sweeps).
    """

    name: str
    kind: str  # "straight" | "rotate" | "sweep"
    segments: tuple[tuple[float, float], ...]
    segment_s: float  # duration of each segment
    wheel: str | None = None  # sweeps only: "left" | "right"
    # sweeps only: commanded cps per step (post board-limit clamp, so it
    # always matches ``segments``)
    sweep_cps: tuple[float, ...] = ()

    @property
    def duration_s(self) -> float:
        return len(self.segments) * self.segment_s


def cal_side_cps_bounds(table, side: str) -> tuple[float, float] | None:
    """(min, max) cps over the populated entries of one CAL_TABLE side.

    ``table`` is a decoded ``CalTableFields``. Returns None when the side
    has fewer than two points (no usable calibrated range). The stored
    table is forward-only (0 → max), so this is normally (0, max).
    """
    if side == "left":
        n, cps = table.n_left, table.cps_l
    else:
        n, cps = table.n_right, table.cps_r
    if n < 2:
        return None
    pts = [float(c) for c in cps[:n]]
    return min(pts), max(pts)


def sweep_targets(lo: float, hi: float, steps: int = SWEEP_STEPS) -> list[float]:
    """Staircase cps targets from lo to hi inclusive (monotone)."""
    if steps < 2:
        raise ValueError("sweep needs at least two steps")
    if hi < lo:
        lo, hi = hi, lo
    step = (hi - lo) / (steps - 1)
    return [lo + i * step for i in range(steps)]


def wheel_speed_to_cmd(
    speed_mps: float, side: str, track_m: float
) -> tuple[float, float]:
    """§3 inverse kinematics for a one-wheel speed (pid.c sign convention).

    pid.c: left = v − w·track/2, right = v + w·track/2, so a left-only
    speed s is CMD_VEL(s/2, −s/track) and a right-only speed s is
    CMD_VEL(s/2, +s/track).
    """
    if track_m <= 0.0:
        raise ValueError(f"invalid kin.track_width {track_m}")
    w = speed_mps / track_m
    return (speed_mps / 2.0, -w if side == "left" else w)


def mps_per_cps(wheel_radius_m: float, cpr: float) -> float:
    """Linear speed per encoder count-rate (kin.* config units)."""
    if cpr <= 0.0:
        raise ValueError(f"invalid kin.cpr {cpr}")
    return 2.0 * math.pi * wheel_radius_m / cpr


def steady_skip_s(v_mps: float, w_rad_s: float, accel: float, accel_w: float) -> float:
    """Seconds to skip before the steady-state window (ramp + settle)."""
    ramp = max(abs(v_mps) / max(accel, 1e-9), abs(w_rad_s) / max(accel_w, 1e-9))
    return STEADY_RAMP_FACTOR * ramp + STEADY_SETTLE_MARGIN_S


def plan_profiles(
    names: tuple[str, ...],
    *,
    speed_scale: float,
    snapshot: dict[int, float],
    cal_table,  # codec.CalTableFields | None — required for sweeps
    duration_s: float = 6.0,
) -> list[ProfileParams]:
    """Plan the requested profiles against the board's config snapshot.

    ``duration_s`` is the straight/rotate observation window; sweeps use
    ``SWEEP_STEPS × SWEEP_DWELL_S`` instead.
    """
    from arlobot.gen import codec  # local import: keeps planning testable alone

    if not 0.0 < speed_scale <= 1.0:
        raise ValueError(f"speed_scale must be in (0, 1], got {speed_scale}")
    if duration_s <= 0.0:
        raise ValueError(f"duration must be positive, got {duration_s}")
    lim = codec.ConfigKeyId
    v_max = snapshot.get(int(lim.LIM_V_MAX), 1.0)
    w_max = snapshot.get(int(lim.LIM_W_MAX), 3.0)
    track = snapshot.get(int(lim.KIN_TRACK_WIDTH), 0.3968)
    radius = snapshot.get(int(lim.KIN_WHEEL_RADIUS), 0.0775)
    cpr = snapshot.get(int(lim.KIN_CPR), 2000.0)

    plans: list[ProfileParams] = []
    for name in names:
        if name == "straight-fwd" or name == "straight-bwd":
            sign = 1.0 if name.endswith("fwd") else -1.0
            v = min(STRAIGHT_V_MPS * speed_scale, v_max) * sign
            plans.append(ProfileParams(name, "straight", ((v, 0.0),), duration_s))
        elif name == "rotate-cw" or name == "rotate-ccw":
            # pid.c: positive w = left forward = counter-clockwise.
            # (Check "ccw" first: "rotate-ccw" also ends with "cw".)
            sign = 1.0 if name.endswith("ccw") else -1.0
            w = min(ROTATE_W_RAD_S * speed_scale, w_max) * sign
            plans.append(ProfileParams(name, "rotate", ((0.0, w),), duration_s))
        elif name in ("wheel-sweep-left", "wheel-sweep-right"):
            side = name.rsplit("-", 1)[1]
            if cal_table is None:
                raise ValueError(f"{name} needs a calibration table (arlo cal capture)")
            bounds = cal_side_cps_bounds(cal_table, side)
            if bounds is None:
                raise ValueError(
                    f"{name}: no calibrated cps range for the {side} wheel "
                    "(run 'arlo cal capture' first)"
                )
            lo, hi = bounds
            mpc = mps_per_cps(radius, cpr)
            # One-wheel kinematics: speed s commands CMD_VEL(s/2, ±s/track),
            # so honoring lim.v_max AND lim.w_max means |s| ≤ s_cap =
            # min(2·v_max, w_max·track). Clamp the one-wheel speed itself
            # (not v and w separately) so the wheel-isolation ratio
            # |w|/|v| = 2/track survives the clamp. The sign is kept:
            # calibration ranges can be negative.
            s_cap = min(2.0 * v_max, w_max * track)
            clamped_cps: list[float] = []
            seg_list: list[tuple[float, float]] = []
            for c in sweep_targets(lo, hi):
                s = c * mpc * speed_scale
                if abs(s) > s_cap:
                    # Clamp bites: report the cps equivalent of the clamped
                    # speed so sweep_cps always matches the segments planned.
                    s = math.copysign(s_cap, s)
                    c = s / (mpc * speed_scale)
                clamped_cps.append(c)
                seg_list.append(wheel_speed_to_cmd(s, side, track))
            cps_steps = tuple(clamped_cps)
            segs = tuple(seg_list)
            plans.append(
                ProfileParams(
                    name,
                    "sweep",
                    segs,
                    SWEEP_DWELL_S,
                    wheel=side,
                    sweep_cps=tuple(cps_steps),
                )
            )
        else:
            raise ValueError(f"unknown profile {name!r}")
    return plans
