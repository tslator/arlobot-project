"""test_console_pose.py — PoseEstimator unit tests (fake clock, no sleeps).

Numeric checks for the frozen §4.1 midpoint rule (ADR-0019): straight
line, in-place rotation, a constant-curvature arc compared against the
analytic circle, reset semantics, yaw wrap to (−π, π], the
first-tick-zero baselining rule, and the always-``estimated`` flag.
"""

from __future__ import annotations

import math

import pytest
from arlobot.console.pose import Pose, PoseEstimator
from bridge_fakes import FakeClock

DT = 0.02  # nominal STATUS cadence period, s (50 Hz)


def feed(est: PoseEstimator, clock: FakeClock, v: float, w: float, ticks: int) -> Pose:
    """Advance the fake clock by ``DT`` and feed one STATUS sample per tick."""
    pose = est.pose
    for _ in range(ticks):
        clock.advance(DT)
        pose = est.update(v, w)
    return pose


def test_first_tick_contributes_zero() -> None:
    """The baselining tick integrates nothing, however large v/w are."""
    clock = FakeClock()
    est = PoseEstimator(clock)
    pose = est.update(1.5, 2.5)
    assert (pose.x, pose.y, pose.yaw) == (0.0, 0.0, 0.0)
    # The next tick integrates exactly one DT of motion.
    pose = feed(est, clock, 1.5, 0.0, 1)
    assert pose.x == pytest.approx(1.5 * DT)


def test_straight_line() -> None:
    """w = 0: exact straight advance along +x, yaw stays 0."""
    clock = FakeClock()
    est = PoseEstimator(clock)
    est.update(0.0, 0.0)  # baseline tick
    pose = feed(est, clock, 0.5, 0.0, 10)
    assert pose.x == pytest.approx(0.5 * 10 * DT)
    assert pose.y == pytest.approx(0.0)
    assert pose.yaw == pytest.approx(0.0)


def test_in_place_rotation() -> None:
    """v = 0: pure yaw accumulation, position pinned at the origin."""
    clock = FakeClock()
    est = PoseEstimator(clock)
    est.update(0.0, 0.0)  # baseline tick
    pose = feed(est, clock, 0.0, 0.5, 20)
    assert (pose.x, pose.y) == (0.0, 0.0)
    assert pose.yaw == pytest.approx(20 * 0.5 * DT)


def test_arc_matches_analytic_circle() -> None:
    """Constant v/w traces a circle of radius v/w; midpoint integration
    tracks the analytic chord to well within the §4.1 1e-3 m bound."""
    v, w = 0.2, 0.4  # radius = v / w = 0.5 m, CCW
    radius = v / w
    clock = FakeClock()
    est = PoseEstimator(clock)
    est.update(0.0, 0.0)  # baseline tick
    pose = feed(est, clock, v, w, 500)
    phi = w * 500 * DT  # total heading change, rad
    # Start at the origin facing +x, turning left: center at (0, radius).
    assert pose.x == pytest.approx(radius * math.sin(phi), abs=1e-5)
    assert pose.y == pytest.approx(radius * (1.0 - math.cos(phi)), abs=1e-5)
    assert pose.yaw == pytest.approx(_wrap(phi))


def test_yaw_wraps_past_pi() -> None:
    """A step past π wraps negative: π is kept (π ∈ (−π, π]), then a
    further +2.0 rad lands at 2 − π inside the half-open interval."""
    clock = FakeClock()
    est = PoseEstimator(clock)
    est.update(0.0, 0.0)  # baseline tick
    clock.advance(1.0)
    pose = est.update(0.0, math.pi)
    assert pose.yaw == pytest.approx(math.pi)  # π ∈ (−π, π]
    clock.advance(1.0)
    pose = est.update(0.0, 2.0)  # π + 2.0 is past π → wraps negative
    assert -math.pi < pose.yaw <= math.pi
    assert pose.yaw == pytest.approx(2.0 - math.pi)


def test_yaw_minus_pi_maps_to_plus_pi() -> None:
    """The half-open boundary from below: exactly −π normalizes to +π."""
    clock = FakeClock()
    est = PoseEstimator(clock)
    est.update(0.0, 0.0)  # baseline tick
    clock.advance(1.0)
    pose = est.update(0.0, -math.pi)
    assert pose.yaw == pytest.approx(math.pi)


def test_reset_zeros_pose_and_rebaselines_clock() -> None:
    """reset_pose() zeroes (x, y, yaw) and integrates from the reset
    instant on — the next sample sees dt from the reset, not from the
    pre-reset stream."""
    clock = FakeClock()
    est = PoseEstimator(clock)
    est.update(0.0, 0.0)  # baseline tick
    feed(est, clock, 0.5, 1.0, 10)
    pose = est.reset_pose()
    assert (pose.x, pose.y, pose.yaw) == (0.0, 0.0, 0.0)
    clock.advance(DT)
    pose = est.update(0.5, 0.0)
    assert pose.x == pytest.approx(0.5 * DT)
    assert pose.y == pytest.approx(0.0)


def test_stalled_clock_contributes_zero() -> None:
    """dt ≤ 0 (clock not advanced) integrates nothing, per §4.1's
    skipped-tick rule (never one giant dt, never negative motion)."""
    clock = FakeClock()
    est = PoseEstimator(clock)
    est.update(0.0, 0.0)  # baseline tick
    pose = est.update(1.0, 1.0)  # same instant: dt = 0
    assert (pose.x, pose.y, pose.yaw) == (0.0, 0.0, 0.0)


def test_every_output_is_marked_estimated() -> None:
    """No Pose can be mistaken for measured truth."""
    assert Pose(1.0, 2.0, 0.5).estimated is True
    clock = FakeClock()
    est = PoseEstimator(clock)
    for pose in (est.pose, est.update(0.1, 0.1), est.reset_pose()):
        assert pose.estimated is True


def _wrap(angle: float) -> float:
    """Independent (−π, π] reference for the arc test."""
    return (angle + math.pi) % (2.0 * math.pi) - math.pi
