"""smoke_compose.py — B3 compose smoke: ROS cmd_vel → sim odom moves.

Run inside the dev compose stack (docker/compose.dev.yaml, bead
arlobot-mb9.3; plan §7 B3)::

    docker compose -f docker/compose.dev.yaml run --rm smoke

This is the M3 vertical-slice proof across the two containers: the bridge
node owns the sim's link, a console session opened over the bridge relay
(raw COBS, end-to-end HELLO, protocol §2 [E110]) puts the sim in PID mode,
`cmd_vel` published on the ROS side is forwarded over the link, and the
sim's ODOM telemetry returns as a moving `odom` (frozen §7.1 contract).
Exits 0 on PASS; non-zero with a one-line diagnostic otherwise.

Needs the image environment (rclpy + arlobot_msgs on the ARLOBOT_SETUP
overlay, the `arlobot` dist installed); it is not meant to run on the
ROS-free host dist.
"""

from __future__ import annotations

import argparse
import sys
import time
from typing import Any

from arlobot.gen import codec
from arlobot.link import LinkClient, connect_relay

# Timeouts are generous multiples of the frozen link timers (500 ms loss
# detection, 2 s command timeout): the smoke proves the path exists, it is
# not a latency measurement.
LINK_UP_TIMEOUT_S = 30.0
MOTION_TIMEOUT_S = 15.0

CMD_VEL_M_S = 0.2
# The sim plant is a first-order lag, so require a clear fraction of the
# commanded speed — not noise-level motion.
MOVE_V_THRESHOLD = 0.05
PUBLISH_PERIOD_S = 0.1


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        prog="smoke_compose",
        description="Compose smoke: publish cmd_vel, watch sim odom move "
        "through the bridge (plan §7 B3).",
    )
    parser.add_argument(
        "--relay",
        default="bridge:7777",
        metavar="HOST:PORT",
        help="bridge relay socket for the console session " "(default bridge:7777)",
    )
    return parser.parse_args()


def split_host_port(spec: str) -> tuple[str, int]:
    host, sep, port = spec.rpartition(":")
    if not sep or not host:
        raise SystemExit(f"smoke: expected HOST:PORT for --relay, got {spec!r}")
    return host, int(port)


def set_mode(client: LinkClient, mode: codec.Mode) -> None:
    result = client.command(
        codec.MsgId.SET_MODE, codec.set_mode_encode(codec.SetModeFields(mode=int(mode)))
    )
    if not result.ok:
        raise SystemExit(f"smoke: SET_MODE({mode.name}) failed: {result}")


def main() -> int:
    args = parse_args()
    relay_host, relay_port = split_host_port(args.relay)

    # Image-only imports (the dist itself stays ROS-free, D5/D11).
    import rclpy
    from arlobot_msgs.msg import Status
    from geometry_msgs.msg import Twist
    from nav_msgs.msg import Odometry
    from rclpy.qos import HistoryPolicy, QoSProfile, ReliabilityPolicy

    # odom/status subscriber QoS mirrors the frozen publisher side
    # (reliable, keep-last(1), plan §7.1); cmd_vel uses the default
    # reliable profile, matching the frozen subscription side.
    qos_keep_last_1 = QoSProfile(
        reliability=ReliabilityPolicy.RELIABLE,
        history=HistoryPolicy.KEEP_LAST,
        depth=1,
    )

    rclpy.init(args=None)
    node = rclpy.create_node("arlobot_compose_smoke")
    latest: dict[str, Any] = {}
    node.create_subscription(
        Status, "/status", lambda m: latest.__setitem__("status", m), qos_keep_last_1
    )
    node.create_subscription(
        Odometry, "/odom", lambda m: latest.__setitem__("odom", m), qos_keep_last_1
    )
    cmd_pub = node.create_publisher(Twist, "/cmd_vel", 10)

    def publish_cmd(v_m_s: float) -> None:
        twist = Twist()
        twist.linear.x = v_m_s
        cmd_pub.publish(twist)

    def spin(seconds: float) -> None:
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            rclpy.spin_once(node, timeout_sec=0.05)

    def describe() -> str:
        status = latest.get("status")
        odom = latest.get("odom")
        status_s = (
            "status=<none>"
            if status is None
            else f"status(stale={status.stale}, flags={status.flags:#06x})"
        )
        odom_s = (
            "odom=<none>"
            if odom is None
            else f"odom(v={odom.twist.twist.linear.x:.3f}, "
            f"x={odom.pose.pose.position.x:.3f})"
        )
        return f"{status_s} {odom_s}"

    console: LinkClient | None = None
    try:
        # 1. The bridge is up and its link is live: a fresh STATUS with
        #    stale=false (the bridge keeps publishing status ≥ 1 Hz even
        #    when stale, so check the flag, not just arrival).
        deadline = time.monotonic() + LINK_UP_TIMEOUT_S
        while time.monotonic() < deadline:
            rclpy.spin_once(node, timeout_sec=0.05)
            status = latest.get("status")
            if status is not None and not status.stale:
                break
        else:
            print(
                f"smoke: FAIL — no non-stale /status within {LINK_UP_TIMEOUT_S}s: {describe()}",
                file=sys.stderr,
            )
            return 1

        # 2. Put the sim in PID mode through the bridge relay — the same
        #    session-blind console path the `arlo` CLI uses (§2 [E110]).
        console = LinkClient(connect_relay(relay_host, relay_port))
        console.hello()
        set_mode(console, codec.Mode.PID)

        # 3. Drive: forward cmd_vel on the ROS side until the sim's ODOM
        #    telemetry comes back as real motion.
        moved = False
        deadline = time.monotonic() + MOTION_TIMEOUT_S
        while time.monotonic() < deadline:
            publish_cmd(CMD_VEL_M_S)
            rclpy.spin_once(node, timeout_sec=PUBLISH_PERIOD_S)
            odom = latest.get("odom")
            if (
                odom is not None
                and odom.twist.twist.linear.x >= MOVE_V_THRESHOLD
                and odom.pose.pose.position.x > 0.0
            ):
                moved = True
                break
        if not moved:
            print(
                f"smoke: FAIL — odom did not move within {MOTION_TIMEOUT_S}s "
                f"at cmd_vel={CMD_VEL_M_S} m/s: {describe()}",
                file=sys.stderr,
            )
            return 1

        # 4. Settle: zero the command, hand the board back to IDLE.
        for _ in range(3):
            publish_cmd(0.0)
            spin(PUBLISH_PERIOD_S)
        set_mode(console, codec.Mode.IDLE)
        console.close()
        console = None

        odom = latest["odom"]
        print(
            f"PASS: compose smoke — cmd_vel {CMD_VEL_M_S} m/s → sim odom "
            f"v={odom.twist.twist.linear.x:.3f} m/s, "
            f"x={odom.pose.pose.position.x:.3f} m"
        )
        return 0
    finally:
        if console is not None:
            console.close()
        node.destroy_node()
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == "__main__":
    sys.exit(main())
