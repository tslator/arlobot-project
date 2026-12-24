"""pose.py — host-side dead-reckoning pose estimator (framework-agnostic).

:class:`PoseEstimator` integrates the measured chassis velocities carried
by every STATUS frame (``v_meas`` m/s forward, ``w_meas`` rad/s CCW) into
a host-side estimate of ``(x, y, yaw)`` in the frozen §4.1 frame (``x``
forward, ``y`` left, ``yaw`` CCW-positive). It uses the frozen **midpoint
integration rule** from protocol §4.1 (amendment v0.5, ADR-0019) so the
host DR matches the frozen firmware odometry convention:

::

    dd     = v * dt
    dtheta = w * dt
    x     += dd * cos(theta + dtheta / 2)
    y     += dd * sin(theta + dtheta / 2)
    theta  = wrap(theta + dtheta)   # normalized to (-pi, pi]

``dt`` comes from an injected monotonic clock (the link/console
testability convention — no wall clock inside), so tests drive a fake
clock and the estimator is fully deterministic. The first tick after
construction only baselines the clock and contributes zero motion.

**Drift.** This is pure dead reckoning: any error in ``v_meas``/``w_meas``
(encoder noise, slip, calibration error) integrates without bound, so
position error grows roughly linearly with distance driven and any
heading error rotates everything that follows. The estimate is a
short-horizon smoothing of the STATUS stream, never ground truth — the
firmware ``ODOM`` frame (§4.1) remains the authoritative pose. Every
:class:`Pose` therefore carries ``estimated=True`` unconditionally, so no
widget can render a DR sample as measured truth.

Like the telemetry store, the estimator is fed from the console reader
thread only and holds no lock; UI code reads the pose it was handed on
that thread (or marshals it onto its own loop).
"""

from __future__ import annotations

import math
from collections.abc import Callable
from dataclasses import dataclass


def _wrap_pi(angle: float) -> float:
    """Normalize ``angle`` to (−π, π] (protocol §4.1 heading rule)."""
    wrapped = math.fmod(angle, 2.0 * math.pi)
    if wrapped <= -math.pi:
        wrapped += 2.0 * math.pi
    elif wrapped > math.pi:
        wrapped -= 2.0 * math.pi
    return wrapped


@dataclass(frozen=True)
class Pose:
    """Immutable dead-reckoned pose.

    ``estimated`` is always ``True`` — a :class:`Pose` is a DR estimate,
    never measured truth, and consumers must not render it as such.
    """

    x: float
    y: float
    yaw: float
    estimated: bool = True


class PoseEstimator:
    """Integrates ``v_meas``/``w_meas`` samples at STATUS rate (§4.1).

    ``clock`` is an injected monotonic-seconds source (same convention as
    :class:`~arlobot.console.session.ConsoleSession`); each
    :meth:`update` measures ``dt`` against the previous call, so the
    estimator follows the real STATUS cadence rather than a fixed tick.
    """

    def __init__(self, clock: Callable[[], float]) -> None:
        self._clock = clock
        self._x = 0.0
        self._y = 0.0
        self._yaw = 0.0
        self._last_t: float | None = None

    @property
    def pose(self) -> Pose:
        """Current estimate, without integrating a new sample."""
        return Pose(x=self._x, y=self._y, yaw=self._yaw)

    def update(self, v_meas: float, w_meas: float) -> Pose:
        """Integrate one STATUS sample; returns the new pose.

        The first call only baselines the clock and returns the
        unchanged (zero) pose. A non-positive ``dt`` (stalled or rewound
        clock) contributes zero motion, mirroring §4.1's skipped-tick
        rule (never one giant ``dt``).
        """
        now = self._clock()
        if self._last_t is None:
            self._last_t = now
            return self.pose
        dt = now - self._last_t
        self._last_t = now
        if dt <= 0.0:
            return self.pose
        dd = v_meas * dt
        dtheta = w_meas * dt
        mid = self._yaw + dtheta / 2.0
        self._x += dd * math.cos(mid)
        self._y += dd * math.sin(mid)
        self._yaw = _wrap_pi(self._yaw + dtheta)
        return self.pose

    def reset_pose(self) -> Pose:
        """Zero the pose and re-baseline the clock (the analog of
        ``ODOM_CLEAR``: motion is integrated from the reset instant on,
        no sample is dropped); returns the zeroed pose."""
        self._x = 0.0
        self._y = 0.0
        self._yaw = 0.0
        self._last_t = self._clock()
        return self.pose
