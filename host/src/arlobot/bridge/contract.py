"""contract.py — the frozen ROS topic contract as data (plan §7.1, C14–C16).

This module is deliberately **ROS-free**: it pins the §7.1 table (names,
types, QoS per direction), the stale-representation payload mapping, the
``/emergency_stop`` rising-edge rule (safety §8), and the C15 loop-deadline
rule (ADR-0021) as plain constants and pure functions, so the whole
contract is testable without ``rclpy``. :mod:`arlobot.bridge.node` is the
only module that imports ``rclpy`` (lazily), and it maps *through* these
values — it must not restate them.

Overload/liveness discipline (R9, §7.1): MCU telemetry caps (STATUS ≤ 50 Hz,
ODOM ≤ 100 Hz) are the serial flow control — the bridge never requests
more; control/ACK outranks telemetry relay; ``odom``/``status``
keep-last(1) bounds the ROS-side queue latency to one sample.
"""

from __future__ import annotations

import math
from collections.abc import Callable
from dataclasses import dataclass
from typing import Any

from arlobot.gen.codec import OdomFields, StatusFields

# -- §7.1 frozen topic table --------------------------------------------------
# Direction is from the bridge's point of view, exactly as the table reads.

TOPIC_CMD_VEL = "cmd_vel"
TOPIC_ODOM = "odom"
TOPIC_STATUS = "status"
TOPIC_EMERGENCY_STOP = "/emergency_stop"

TYPE_TWIST = "geometry_msgs/msg/Twist"
TYPE_ODOMETRY = "nav_msgs/msg/Odometry"
TYPE_STATUS = "arlobot_msgs/msg/Status"
TYPE_BOOL = "std_msgs/msg/Bool"

RELIABLE = "reliable"
KEEP_LAST = "keep_last"

SUBSCRIBE = "subscribe"
PUBLISH = "publish"


@dataclass(frozen=True)
class QosSpec:
    """One frozen QoS profile, expressed tool-agnostically (§7.1 table)."""

    reliability: str
    history: str
    depth: int


# cmd_vel keeps the default profile so nav2 / cmd_vel_mux interoperate
# out of the box; odom/status keep-last(1) is the overload rule (§7.1).
QOS_CMD_VEL = QosSpec(RELIABLE, KEEP_LAST, 10)
QOS_ODOM = QosSpec(RELIABLE, KEEP_LAST, 1)
QOS_STATUS = QosSpec(RELIABLE, KEEP_LAST, 1)
QOS_EMERGENCY_STOP = QosSpec(RELIABLE, KEEP_LAST, 1)


@dataclass(frozen=True)
class TopicSpec:
    """One row of the frozen §7.1 table."""

    name: str
    type: str
    direction: str
    qos: QosSpec


TOPIC_CONTRACT: tuple[TopicSpec, ...] = (
    TopicSpec(TOPIC_CMD_VEL, TYPE_TWIST, SUBSCRIBE, QOS_CMD_VEL),
    TopicSpec(TOPIC_ODOM, TYPE_ODOMETRY, PUBLISH, QOS_ODOM),
    TopicSpec(TOPIC_STATUS, TYPE_STATUS, PUBLISH, QOS_STATUS),
    TopicSpec(TOPIC_EMERGENCY_STOP, TYPE_BOOL, SUBSCRIBE, QOS_EMERGENCY_STOP),
)

# arlobot_msgs/Status field order and types, frozen by §7.1 and mirrored by
# ros/arlobot_msgs/msg/Status.msg (a contract test pins the file against
# this tuple so the two can never drift).
STATUS_MSG_FIELDS: tuple[tuple[str, str], ...] = (
    ("flags", "uint16"),
    ("packet_number", "uint16"),
    ("t_ms", "uint32"),
    ("stale", "bool"),
)

# -- C15 loop deadline (ADR-0021) ---------------------------------------------

# 200 ms, non-configurable: same design value as the frozen RAW watchdog,
# inside the [50, 500] ms safe-stop envelope. Checked at the START of each
# loop iteration against the previous iteration's wall time — a stalled
# loop cannot run its own timer, so the check rides the recovery path.
LOOP_DEADLINE_S = 0.200


def loop_deadline_missed(prev_iteration_s: float) -> bool:
    """True when the previous loop iteration overran the C15 deadline.

    Exactly ``LOOP_DEADLINE_S`` is not a miss ("stays under the deadline",
    T10c); only a strict overrun fires the fail-safe.
    """
    return prev_iteration_s > LOOP_DEADLINE_S


# -- /emergency_stop rising-edge rule (safety §8, §7.1 T2) ---------------------


class EStopEdge:
    """Rising-edge gate for ``/emergency_stop`` (``std_msgs/Bool``).

    safety §8: ``false→true`` fires exactly one ESTOP; a held ``true``
    sends nothing further; ``false`` is a no-op and never auto-clears
    (release is ``ESTOP_CLEAR`` via the CLI only). The gate starts armed,
    so a first observed ``true`` counts as the rising edge — the fail-safe
    reading of an unknown initial line state.
    """

    def __init__(self) -> None:
        self._last = False

    def update(self, value: bool) -> bool:
        """Feed one received Bool; True only on a ``false→true`` edge."""
        rising = bool(value) and not self._last
        self._last = bool(value)
        return rising


# -- payload mapping (stale representation, §7.1) ------------------------------


def status_payload(status: StatusFields | None, *, stale: bool) -> dict[str, Any]:
    """Map a decoded STATUS plus the bridge liveness flag onto the frozen
    ``arlobot_msgs/Status`` fields.

    ``flags`` passes through **verbatim** — the bridge never filters or
    reinterprets the fault bits (``estop_latched``, ``nvm_error``,
    ``fw_fault``, ``cmd_timeout_active``): a subscriber sees exactly what
    the board believes. ``t_ms`` is the board uptime clock
    (STATUS ``uptime_ms``). ``status=None`` (no STATUS frame received yet,
    e.g. the first stale heartbeat of a session that never got one)
    publishes zeroed board fields with the honest ``stale`` flag — bridge
    liveness stays observable (§7.1).
    """
    if status is None:
        return {"flags": 0, "packet_number": 0, "t_ms": 0, "stale": stale}
    return {
        "flags": status.flags,
        "packet_number": status.packet_number,
        "t_ms": status.uptime_ms,
        "stale": stale,
    }


def yaw_quaternion(theta: float) -> tuple[float, float]:
    """Return ``(z, w)`` of the planar quaternion for yaw ``theta``.

    Planar motion keeps ``x = y = 0``; the pair is the standard half-angle
    form. Pure math so the mapping is testable without ROS.
    """
    return math.sin(theta / 2.0), math.cos(theta / 2.0)


def odom_payload(odom: OdomFields) -> dict[str, Any]:
    """Map a decoded ODOM onto the ``nav_msgs/Odometry`` field values.

    Pose position is ``(x, y)`` with the yaw-only orientation from
    ``theta``; the twist carries the measured ``v`` (linear.x) and ``w``
    (angular.z). Covariances stay zero — the frozen contract pins no
    covariance semantics, and inventing them would be reinterpretation.
    """
    qz, qw = yaw_quaternion(odom.theta)
    return {
        "position_x": odom.x,
        "position_y": odom.y,
        "orientation_z": qz,
        "orientation_w": qw,
        "twist_linear_x": odom.v,
        "twist_angular_z": odom.w,
    }


# -- QoS translation (tool-injected, so this module stays ROS-free) ------------


def build_qos_profile(
    spec: QosSpec,
    *,
    profile: Callable[..., Any],
    reliability: Any,
    history: Any,
) -> Any:
    """Translate a :class:`QosSpec` into the ROS tool's QoSProfile.

    ``profile`` / ``reliability`` / ``history`` are injected (rclpy passes
    ``QoSProfile`` / ``ReliabilityPolicy`` / ``HistoryPolicy``) so the
    mapping table is testable with fakes and this module never imports
    rclpy. An unknown spec string is a contract bug, not a runtime option:
    it raises KeyError rather than silently defaulting.
    """
    reliability_value = {RELIABLE: reliability.RELIABLE}[spec.reliability]
    history_value = {KEEP_LAST: history.KEEP_LAST}[spec.history]
    return profile(
        depth=spec.depth, reliability=reliability_value, history=history_value
    )
