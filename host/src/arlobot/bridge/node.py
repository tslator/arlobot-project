"""node.py — the ROS 2 Humble bridge node (bead B2; plan §7.1 contract).

This is the **only** module in the ``arlobot`` dist that touches ``rclpy``,
and it imports it lazily inside functions, so ``import
arlobot.bridge.node`` — and the whole dist — stays ROS-free (D5/D11).
Run inside the bridge image::

    python -m arlobot.bridge.node --port /dev/serial/by-id/... [--relay H:P]
    python -m arlobot.bridge.node --tcp 127.0.0.1:5000

Composition (design ros-bridge-deployment §3): the B1
:class:`~arlobot.bridge.supervisor.BridgeSupervisor` core is reused
unmodified and drives the link; :class:`RosBridgeSink` implements
:class:`~arlobot.bridge.sink.BridgeSink` with real publishers per the
frozen §7.1 table; the node owns the ``cmd_vel`` infeed and the
``/emergency_stop`` rising-edge gate (safety §8), and services everything
in one loop with the C15 200 ms deadline check at each iteration start
(ADR-0021). All contract values live in :mod:`.contract` — this module
maps them, never restates them.
"""

from __future__ import annotations

import argparse
import sys
import time
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from typing import Any

from arlobot.gen import codec
from arlobot.link import (
    LinkError,
    LinkFaultError,
    LinkLost,
    PortBusyError,
    SerialTransport,
    TcpTransport,
    Transport,
    TransportError,
    VersionMismatchError,
)

from . import contract
from .__main__ import DEFAULT_RELAY, _split_host_port
from .relay import RelayServer
from .supervisor import BridgeSupervisor

NODE_NAME = "arlobot_bridge"

# ROS frames for odom (design choice — the frozen contract pins names,
# types, and QoS, not frame ids).
ODOM_FRAME_ID = "odom"
ODOM_CHILD_FRAME_ID = "base_link"

# Executor slice per loop iteration: bounded so one iteration stays well
# inside the 200 ms C15 budget even with a quiet graph.
SPIN_TIMEOUT_S = 0.02

EXIT_LINK_REFUSED = 1


# -- lazy rclpy import point ----------------------------------------------------


@dataclass(frozen=True)
class RosTypes:
    """The ROS message/QoS classes the node needs, loaded lazily."""

    rclpy: Any
    Twist: Any
    Odometry: Any
    Bool: Any
    Status: Any
    QoSProfile: Any
    ReliabilityPolicy: Any
    HistoryPolicy: Any


def load_ros_types() -> RosTypes:
    """Import rclpy and the message packages — the dist's single rclpy
    import point (lazy: plan D5/D11). Raises ImportError outside a ROS
    environment; nothing at module scope may call this at import time."""
    import rclpy
    from arlobot_msgs.msg import Status
    from geometry_msgs.msg import Twist
    from nav_msgs.msg import Odometry
    from rclpy.qos import HistoryPolicy, QoSProfile, ReliabilityPolicy
    from std_msgs.msg import Bool

    return RosTypes(
        rclpy=rclpy,
        Twist=Twist,
        Odometry=Odometry,
        Bool=Bool,
        Status=Status,
        QoSProfile=QoSProfile,
        ReliabilityPolicy=ReliabilityPolicy,
        HistoryPolicy=HistoryPolicy,
    )


def _qos(types: RosTypes, spec: contract.QosSpec) -> Any:
    """Translate a frozen §7.1 QosSpec into an rclpy QoSProfile."""
    return contract.build_qos_profile(
        spec,
        profile=types.QoSProfile,
        reliability=types.ReliabilityPolicy,
        history=types.HistoryPolicy,
    )


# -- supervisor extension: the ESTOP send path (safety §8) ---------------------


class RosBridgeSupervisor(BridgeSupervisor):
    """BridgeSupervisor plus the ``/emergency_stop`` → ``ESTOP`` send path.

    ESTOP is a control command and goes out immediately on the live
    session (control outranks telemetry, R9). While STALE there is no
    session to send on: the board's own watchdogs land it safe and the
    reconnect lands it IDLE (§2.2), so a rising edge during an outage is
    honestly dropped, never queued — the no-replay rule [E134] admits no
    command buffer anywhere.
    """

    def send_estop(self) -> bool:
        """Send ``ESTOP`` on the live session; True when it was ACKed."""
        client = self._client
        if client is None:
            self._log("estop: no live session — nothing to send on")
            return False
        body = codec.estop_encode(codec.EstopFields())
        try:
            result = client.command(int(codec.MsgId.ESTOP), body)
        except (LinkLost, LinkFaultError) as exc:
            self.enter_stale(f"link fault during ESTOP: {exc}")
            return False
        if not result.ok:
            self._log(f"estop: ESTOP NACKed (err {result.nack_code})")
        return result.ok


# -- BridgeSink implementation over real publishers ----------------------------


class RosBridgeSink:
    """The §7.1 output side: ``odom``/``status`` publishers plus the
    zero-once ``cmd_vel`` publisher (the bridge subscribes ``cmd_vel`` for
    the infeed and publishes it only to command a stop)."""

    def __init__(self, node: Any, types: RosTypes) -> None:
        self._node = node
        self._types = types
        self.stale = False
        self.cmd_pub = node.create_publisher(
            types.Twist, contract.TOPIC_CMD_VEL, _qos(types, contract.QOS_CMD_VEL)
        )
        self.odom_pub = node.create_publisher(
            types.Odometry, contract.TOPIC_ODOM, _qos(types, contract.QOS_ODOM)
        )
        self.status_pub = node.create_publisher(
            types.Status, contract.TOPIC_STATUS, _qos(types, contract.QOS_STATUS)
        )

    def publish_status(self, status: codec.StatusFields | None, *, stale: bool) -> None:
        msg = self._types.Status()
        payload = contract.status_payload(status, stale=stale)
        msg.flags = payload["flags"]
        msg.packet_number = payload["packet_number"]
        msg.t_ms = payload["t_ms"]
        msg.stale = payload["stale"]
        self.status_pub.publish(msg)

    def publish_odom(self, odom: codec.OdomFields) -> None:
        msg = self._types.Odometry()
        # Host receive time: the board clock (ODOM t_ms) is an uptime
        # counter, not a ROS-clock source; stamping it would fake
        # time-sync that nothing establishes.
        msg.header.stamp = self._node.get_clock().now().to_msg()
        msg.header.frame_id = ODOM_FRAME_ID
        msg.child_frame_id = ODOM_CHILD_FRAME_ID
        payload = contract.odom_payload(odom)
        msg.pose.pose.position.x = payload["position_x"]
        msg.pose.pose.position.y = payload["position_y"]
        msg.pose.pose.orientation.z = payload["orientation_z"]
        msg.pose.pose.orientation.w = payload["orientation_w"]
        msg.twist.twist.linear.x = payload["twist_linear_x"]
        msg.twist.twist.angular.z = payload["twist_angular_z"]
        self.odom_pub.publish(msg)

    def zero_cmd_vel(self) -> None:
        # Default-constructed Twist is all-zero; the core guarantees the
        # once-per-episode rule (plan §7.1).
        self.cmd_pub.publish(self._types.Twist())

    def set_stale(self, stale: bool) -> None:
        self.stale = bool(stale)


# -- subscriptions (cmd_vel infeed, /emergency_stop edge) ----------------------


@dataclass(frozen=True)
class BridgeCallbacks:
    """The wired subscription callbacks (kept for tests and introspection)."""

    edge: contract.EStopEdge
    on_cmd_vel: Callable[[Any], None]
    on_emergency_stop: Callable[[Any], None]


def wire_subscriptions(
    node: Any,
    types: RosTypes,
    supervisor: RosBridgeSupervisor,
    *,
    edge: contract.EStopEdge | None = None,
) -> BridgeCallbacks:
    """Create the two inbound subscriptions per the frozen table."""
    edge = edge if edge is not None else contract.EStopEdge()

    def on_cmd_vel(msg: Any) -> None:
        # Latest-value slot only; ignored while stale (supervisor gate) —
        # nothing is buffered anywhere, so nothing can replay [E134].
        supervisor.submit_cmd_vel(msg.linear.x, msg.angular.z)

    def on_emergency_stop(msg: Any) -> None:
        # safety §8: rising edge → ESTOP; held true sends nothing further;
        # false never auto-clears (release is ESTOP_CLEAR via the CLI).
        if edge.update(bool(msg.data)):
            supervisor.send_estop()

    node.create_subscription(
        types.Twist,
        contract.TOPIC_CMD_VEL,
        on_cmd_vel,
        _qos(types, contract.QOS_CMD_VEL),
    )
    node.create_subscription(
        types.Bool,
        contract.TOPIC_EMERGENCY_STOP,
        on_emergency_stop,
        _qos(types, contract.QOS_EMERGENCY_STOP),
    )
    return BridgeCallbacks(
        edge=edge, on_cmd_vel=on_cmd_vel, on_emergency_stop=on_emergency_stop
    )


# -- loop and startup policy (pure, testable without rclpy) --------------------


def run_bridge_loop(
    *,
    step: Callable[[], None],
    spin_once: Callable[[], None],
    ok: Callable[[], bool],
    on_deadline_missed: Callable[[float], None],
    clock: Callable[[], float] = time.monotonic,
) -> None:
    """The single bridge loop (design §5): deadline check → link step →
    ROS spin, one iteration at a time.

    C15 rule (ADR-0021): the 200 ms deadline is checked at the **start**
    of each iteration against the **previous** iteration's wall time — a
    stalled iteration cannot time itself, so detection rides the recovery
    path. A miss calls ``on_deadline_missed`` (wired to
    ``supervisor.enter_stale`` — the same fail-safe as link loss, one
    stale state) and forwarding resumes only via the reconnect path.
    """
    prev_duration = 0.0
    while ok():
        if contract.loop_deadline_missed(prev_duration):
            on_deadline_missed(prev_duration)
        start = clock()
        step()
        spin_once()
        prev_duration = clock() - start


def connect_or_exit(
    supervisor: BridgeSupervisor,
    log: Callable[[str], None] = lambda message: None,
) -> int | None:
    """Frozen startup policy (protocol §2, v0.6 / ADR-0020): None when the
    session is up, otherwise the terminal process exit code — flock
    contention and major-version mismatch never retry silently."""
    try:
        supervisor.connect_once()
    except PortBusyError as exc:
        # v0.6 §2: terminal — non-zero exit with the frozen diagnostic.
        log(str(exc))
        return exc.exit_code
    except VersionMismatchError as exc:
        log(f"protocol major mismatch — refusing to start: {exc}")
        return EXIT_LINK_REFUSED
    except (TransportError, LinkError) as exc:
        log(f"cannot open link: {exc}")
        return EXIT_LINK_REFUSED
    return None


# -- entry point ----------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="arlo-bridge-node",
        description="ArloBot ROS 2 bridge node: owns the link via the "
        "supervisor core and serves the frozen §7.1 topic contract.",
    )
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument(
        "--port",
        help="serial device path (CDC, flock-owned; /dev/serial/by-id preferred)",
    )
    target.add_argument(
        "--tcp",
        type=_split_host_port,
        metavar="HOST:PORT",
        help="TCP link peer (sim) instead of a serial device",
    )
    parser.add_argument(
        "--relay",
        type=_split_host_port,
        metavar="HOST:PORT",
        default=DEFAULT_RELAY,
        help=f"local relay socket for console clients (default {DEFAULT_RELAY})",
    )
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    args = build_parser().parse_args(argv)

    def log(message: str) -> None:
        print(f"arlo-bridge-node: {message}", file=sys.stderr)

    import rclpy  # lazy: the dist's only rclpy import (D5/D11)

    types = load_ros_types()
    rclpy.init(args=None)
    relay_host, relay_port = args.relay
    relay = RelayServer(relay_host, relay_port, log=log)
    link_factory: Callable[[], Transport]
    if args.port is not None:
        port = args.port
        link_factory = lambda: SerialTransport.open(port)
    else:
        host, tcp_port = args.tcp
        link_factory = lambda: TcpTransport.connect(host, tcp_port)

    node = rclpy.create_node(NODE_NAME)
    sink = RosBridgeSink(node, types)
    supervisor = RosBridgeSupervisor(link_factory, sink=sink, relay=relay, log=log)
    wire_subscriptions(node, types, supervisor)
    try:
        exit_code = connect_or_exit(supervisor, log)
        if exit_code is not None:
            return exit_code

        def on_deadline_missed(seconds: float) -> None:
            supervisor.enter_stale(
                f"loop deadline missed: previous iteration "
                f"{seconds * 1000.0:.0f} ms > {contract.LOOP_DEADLINE_S * 1000.0:.0f} ms"
            )

        run_bridge_loop(
            step=supervisor.step,
            spin_once=lambda: rclpy.spin_once(node, timeout_sec=SPIN_TIMEOUT_S),
            ok=rclpy.ok,
            on_deadline_missed=on_deadline_missed,
        )
        return 0
    except KeyboardInterrupt:
        return 0
    except (PortBusyError, VersionMismatchError) as exc:
        # Terminal failure observed mid-run (port stolen, major changed).
        log(f"terminal: {exc}")
        return getattr(exc, "exit_code", EXIT_LINK_REFUSED)
    finally:
        supervisor.shutdown()
        relay.close()
        node.destroy_node()
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == "__main__":
    sys.exit(main())
