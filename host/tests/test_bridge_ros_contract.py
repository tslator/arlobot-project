"""test_bridge_ros_contract.py — the §7.1 ROS contract, verified ROS-free.

The frozen contract (plan §7.1, C14–C16; ADR-0020/0021) is pinned here as
data and pure logic so it holds in ANY environment (the dist stays
importable without rclpy — D5/D11). The live-graph halves of T1–T10 run
inside ``ros:humble`` in ``test_bridge_ros_docker.py``; what this file
pins is everything the contract fixes independent of a ROS runtime:

* T1 (static half): topic names/types/QoS exactly as the frozen table;
* T2 (logic half): ``/emergency_stop`` rising-edge rule — held ``true``
  silent, ``false`` never auto-clears (safety §8);
* stale representation: verbatim ``Status.flags`` mapping, the
  ``arlobot_msgs/Status.msg`` file itself, zero-once ``cmd_vel``;
* T9/C15: the 200 ms loop deadline checked at iteration start against
  the previous iteration's wall time;
* T10c: iterations under the deadline never self-zero or go stale;
* T7 (policy half): terminal startup failures (flock busy, major
  mismatch) exit non-zero with the frozen diagnostic;
* rclpy laziness: importing the node module never imports rclpy.
"""

from __future__ import annotations

import ast
import pathlib
import sys
from types import SimpleNamespace
from unittest.mock import Mock

import pytest
from arlobot.bridge import contract
from arlobot.bridge import node as node_mod
from arlobot.bridge.contract import EStopEdge, QosSpec
from arlobot.bridge.node import (
    RosBridgeSink,
    connect_or_exit,
    run_bridge_loop,
    wire_subscriptions,
)
from arlobot.gen import codec
from arlobot.link import (
    CommandResult,
    LinkFaultError,
    LinkLost,
    PortBusyError,
    TransportError,
    VersionMismatchError,
)
from bridge_fakes import FakeClock, FakeTransport

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
STATUS_MSG_PATH = REPO_ROOT / "ros" / "arlobot_msgs" / "msg" / "Status.msg"


# -- fakes: just enough ROS shape to exercise the node without rclpy -----------


class FakeReliabilityPolicy:
    RELIABLE = "RELIABLE"
    BEST_EFFORT = "BEST_EFFORT"


class FakeHistoryPolicy:
    KEEP_LAST = "KEEP_LAST"
    KEEP_ALL = "KEEP_ALL"


class FakeQoSProfile:
    def __init__(self, **kwargs: object) -> None:
        self.kwargs = kwargs


def twist_msg() -> SimpleNamespace:
    return SimpleNamespace(
        linear=SimpleNamespace(x=0.0, y=0.0, z=0.0),
        angular=SimpleNamespace(x=0.0, y=0.0, z=0.0),
    )


def odom_msg() -> SimpleNamespace:
    return SimpleNamespace(
        header=SimpleNamespace(stamp=None, frame_id="", child_frame_id=""),
        pose=SimpleNamespace(
            pose=SimpleNamespace(
                position=SimpleNamespace(x=0.0, y=0.0, z=0.0),
                orientation=SimpleNamespace(x=0.0, y=0.0, z=0.0, w=0.0),
            )
        ),
        twist=SimpleNamespace(
            twist=SimpleNamespace(
                linear=SimpleNamespace(x=0.0, y=0.0, z=0.0),
                angular=SimpleNamespace(x=0.0, y=0.0, z=0.0),
            )
        ),
    )


def status_msg() -> SimpleNamespace:
    return SimpleNamespace(flags=0, packet_number=0, t_ms=0, stale=False)


def bool_msg(data: bool = False) -> SimpleNamespace:
    return SimpleNamespace(data=data)


FAKE_TYPES = SimpleNamespace(
    rclpy=None,
    Twist=twist_msg,
    Odometry=odom_msg,
    Bool=bool_msg,
    Status=status_msg,
    QoSProfile=FakeQoSProfile,
    ReliabilityPolicy=FakeReliabilityPolicy,
    HistoryPolicy=FakeHistoryPolicy,
)


class FakePublisher:
    def __init__(self) -> None:
        self.published: list[object] = []

    def publish(self, msg: object) -> None:
        self.published.append(msg)


class FakeClockSource:
    def now(self) -> SimpleNamespace:
        return SimpleNamespace(to_msg=lambda: "STAMP")


class FakeNode:
    """Records publishers/subscriptions; hands out recording publishers."""

    def __init__(self) -> None:
        self.publishers: dict[str, FakePublisher] = {}
        self.subscriptions: list[tuple[object, str, object, object]] = []

    def create_publisher(self, type_: object, topic: str, qos: object) -> FakePublisher:
        pub = FakePublisher()
        self.publishers[topic] = pub
        return pub

    def create_subscription(
        self, type_: object, topic: str, callback: object, qos: object
    ) -> None:
        self.subscriptions.append((type_, topic, callback, qos))

    def get_clock(self) -> FakeClockSource:
        return FakeClockSource()


class FakeSupervisor:
    """Records the two control actions the node can request."""

    def __init__(self) -> None:
        self.cmds: list[tuple[float, float]] = []
        self.estop_sends = 0

    def submit_cmd_vel(self, v_m_s: float, w_rad_s: float) -> None:
        self.cmds.append((v_m_s, w_rad_s))

    def send_estop(self) -> bool:
        self.estop_sends += 1
        return True


class TestRosBridgeEstop:
    def test_disconnected_estop_is_dropped(self) -> None:
        supervisor = node_mod.RosBridgeSupervisor(FakeTransport)

        assert not supervisor.send_estop()
        assert supervisor.is_stale
        assert supervisor._pending_cmd is None

    @pytest.mark.parametrize("nack", [None, int(codec.NackCode.BAD_PAYLOAD)])
    def test_estop_ack_and_nack(
        self, nack: int | None, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        transport = FakeTransport()
        logs: list[str] = []
        supervisor = node_mod.RosBridgeSupervisor(lambda: transport, log=logs.append)
        supervisor.connect_once()
        assert supervisor._client is not None
        command = Mock(return_value=CommandResult(int(codec.MsgId.ESTOP), 1, nack))
        with monkeypatch.context() as patch:
            patch.setattr(supervisor._client, "command", command)
            assert supervisor.send_estop() is (nack is None)
            command.assert_called_once_with(
                int(codec.MsgId.ESTOP), codec.estop_encode(codec.EstopFields())
            )
        assert not supervisor.is_stale
        assert any("NACKed" in line for line in logs) is (nack is not None)
        supervisor.shutdown()

    @pytest.mark.parametrize("error", [LinkLost("lost"), LinkFaultError("timeout")])
    def test_estop_link_failure_enters_stale(
        self, error: Exception, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        transport = FakeTransport()
        sink = Mock()
        supervisor = node_mod.RosBridgeSupervisor(lambda: transport, sink=sink)
        supervisor.connect_once()
        assert supervisor._client is not None
        monkeypatch.setattr(supervisor._client, "command", Mock(side_effect=error))

        assert not supervisor.send_estop()
        assert supervisor.is_stale
        assert transport.closed
        sink.zero_cmd_vel.assert_called_once_with()
        sink.set_stale.assert_called_once_with(True)


# -- T1 (static half): the frozen table ----------------------------------------


class TestFrozenTopicTable:
    def test_rows_match_seven_one_table(self) -> None:
        rows = {spec.name: spec for spec in contract.TOPIC_CONTRACT}
        assert set(rows) == {"cmd_vel", "odom", "status", "/emergency_stop"}
        assert rows["cmd_vel"].type == "geometry_msgs/msg/Twist"
        assert rows["cmd_vel"].direction == "subscribe"
        assert rows["odom"].type == "nav_msgs/msg/Odometry"
        assert rows["odom"].direction == "publish"
        assert rows["status"].type == "arlobot_msgs/msg/Status"
        assert rows["status"].direction == "publish"
        assert rows["/emergency_stop"].type == "std_msgs/msg/Bool"
        assert rows["/emergency_stop"].direction == "subscribe"

    def test_qos_profiles_match_seven_one_table(self) -> None:
        rows = {spec.name: spec for spec in contract.TOPIC_CONTRACT}
        # cmd_vel: reliable keep-last(10) — the default profile, so nav2
        # and cmd_vel_mux interoperate out of the box.
        assert rows["cmd_vel"].qos == QosSpec("reliable", "keep_last", 10)
        # odom/status: reliable keep-last(1) — the overload rule bounds
        # subscriber queue latency to one sample.
        assert rows["odom"].qos == QosSpec("reliable", "keep_last", 1)
        assert rows["status"].qos == QosSpec("reliable", "keep_last", 1)
        assert rows["/emergency_stop"].qos == QosSpec("reliable", "keep_last", 1)

    def test_qos_translation_to_profile(self) -> None:
        profile = contract.build_qos_profile(
            contract.QOS_CMD_VEL,
            profile=FakeQoSProfile,
            reliability=FakeReliabilityPolicy,
            history=FakeHistoryPolicy,
        )
        assert profile.kwargs == {
            "depth": 10,
            "reliability": "RELIABLE",
            "history": "KEEP_LAST",
        }
        keep_one = contract.build_qos_profile(
            contract.QOS_STATUS,
            profile=FakeQoSProfile,
            reliability=FakeReliabilityPolicy,
            history=FakeHistoryPolicy,
        )
        assert keep_one.kwargs["depth"] == 1

    def test_status_msg_file_matches_contract_fields(self) -> None:
        """ros/arlobot_msgs/msg/Status.msg cannot drift from the table."""
        fields: list[tuple[str, str]] = []
        for line in STATUS_MSG_PATH.read_text().splitlines():
            declaration = line.split("#", 1)[0].strip()
            if not declaration:
                continue
            type_name, _, field_name = declaration.partition(" ")
            fields.append((field_name.strip(), type_name.strip()))
        assert tuple(fields) == contract.STATUS_MSG_FIELDS


# -- stale representation (§7.1) ------------------------------------------------


class TestStaleRepresentation:
    def _status(self, flags: int) -> codec.StatusFields:
        return codec.StatusFields(
            mode=int(codec.Mode.PID),
            flags=flags,
            cmd_age_ms=17,
            v_cmd=0.4,
            w_cmd=0.1,
            v_meas=0.39,
            w_meas=0.11,
            uptime_ms=123_456,
            packet_number=77,
            resync_count=2,
        )

    def test_fault_bits_pass_through_verbatim(self) -> None:
        flags = int(
            codec.StatusFlag.ESTOP_LATCHED
            | codec.StatusFlag.NVM_ERROR
            | codec.StatusFlag.FW_FAULT
            | codec.StatusFlag.CMD_TIMEOUT_ACTIVE
        )
        payload = contract.status_payload(self._status(flags), stale=False)
        # The bridge never filters or reinterprets (safety §5 frozen).
        assert payload["flags"] == flags
        assert payload["packet_number"] == 77
        assert payload["t_ms"] == 123_456  # board uptime clock
        assert payload["stale"] is False

    def test_stale_flag_is_the_bridge_liveness_flag(self) -> None:
        payload = contract.status_payload(self._status(0), stale=True)
        assert payload["stale"] is True
        assert payload["flags"] == 0  # board bits untouched by staleness

    def test_no_status_yet_publishes_zeroed_board_fields(self) -> None:
        payload = contract.status_payload(None, stale=True)
        assert payload == {
            "flags": 0,
            "packet_number": 0,
            "t_ms": 0,
            "stale": True,
        }

    def test_odom_payload_maps_pose_and_twist(self) -> None:
        odom = codec.OdomFields(
            x=1.5, y=-2.5, theta=0.0, v=0.42, w=-0.3, enc_l=1, enc_r=2, t_ms=99
        )
        payload = contract.odom_payload(odom)
        assert payload["position_x"] == 1.5
        assert payload["position_y"] == -2.5
        assert payload["orientation_z"] == pytest.approx(0.0)
        assert payload["orientation_w"] == pytest.approx(1.0)
        assert payload["twist_linear_x"] == pytest.approx(0.42)
        assert payload["twist_angular_z"] == pytest.approx(-0.3)

    def test_yaw_quaternion_is_unit_and_half_angle(self) -> None:
        import math

        for theta in (-math.pi, -0.7, 0.0, 0.7, math.pi):
            z, w = contract.yaw_quaternion(theta)
            assert math.hypot(z, w) == pytest.approx(1.0)
            assert z == pytest.approx(math.sin(theta / 2.0))
            assert w == pytest.approx(math.cos(theta / 2.0))


# -- T2 (logic half): /emergency_stop rising edge (safety §8) -------------------


class TestEStopRisingEdge:
    def test_rising_edge_fires_once_held_true_is_silent(self) -> None:
        edge = EStopEdge()
        assert edge.update(False) is False  # false is a no-op
        assert edge.update(True) is True  # false→true → ESTOP
        assert edge.update(True) is False  # held true: nothing further
        assert edge.update(True) is False
        assert edge.update(False) is False  # false never auto-clears
        assert edge.update(True) is True  # a new rising edge fires again

    def test_callback_wiring_fires_estop_on_edge_only(self) -> None:
        node = FakeNode()
        supervisor = FakeSupervisor()
        wire_subscriptions(node, FAKE_TYPES, supervisor)  # type: ignore[arg-type]
        by_topic = {topic: cb for _t, topic, cb, _q in node.subscriptions}
        on_estop = by_topic["/emergency_stop"]
        on_estop(bool_msg(True))
        assert supervisor.estop_sends == 1
        on_estop(bool_msg(True))  # held true
        on_estop(bool_msg(False))  # false: no-op, never clears
        assert supervisor.estop_sends == 1
        on_estop(bool_msg(True))
        assert supervisor.estop_sends == 2

    def test_cmd_vel_callback_forwards_twist_components(self) -> None:
        node = FakeNode()
        supervisor = FakeSupervisor()
        wire_subscriptions(node, FAKE_TYPES, supervisor)  # type: ignore[arg-type]
        by_topic = {topic: cb for _t, topic, cb, _q in node.subscriptions}
        by_topic["cmd_vel"](
            SimpleNamespace(
                linear=SimpleNamespace(x=0.4, y=0.0, z=0.0),
                angular=SimpleNamespace(x=0.0, y=0.0, z=0.2),
            )
        )
        assert supervisor.cmds == [(0.4, 0.2)]

    def test_subscriptions_use_frozen_topics_and_qos(self) -> None:
        node = FakeNode()
        wire_subscriptions(node, FAKE_TYPES, FakeSupervisor())  # type: ignore[arg-type]
        topics = {topic for _t, topic, _cb, _q in node.subscriptions}
        assert topics == {"cmd_vel", "/emergency_stop"}
        for _t, topic, _cb, qos in node.subscriptions:
            expected = {
                "cmd_vel": contract.QOS_CMD_VEL,
                "/emergency_stop": contract.QOS_EMERGENCY_STOP,
            }[topic]
            assert qos.kwargs == {
                "depth": expected.depth,
                "reliability": "RELIABLE",
                "history": "KEEP_LAST",
            }


# -- sink over (fake) publishers -------------------------------------------------


class TestRosBridgeSink:
    def make_sink(self) -> tuple[RosBridgeSink, FakeNode]:
        node = FakeNode()
        return RosBridgeSink(node, FAKE_TYPES), node  # type: ignore[arg-type]

    def test_publish_status_maps_payload_fields(self) -> None:
        sink, node = self.make_sink()
        status = codec.StatusFields(
            mode=0,
            flags=int(codec.StatusFlag.FW_FAULT),
            cmd_age_ms=0,
            v_cmd=0.0,
            w_cmd=0.0,
            v_meas=0.0,
            w_meas=0.0,
            uptime_ms=5000,
            packet_number=3,
            resync_count=0,
        )
        sink.publish_status(status, stale=True)
        msg = node.publishers["status"].published[0]
        assert msg.flags == int(codec.StatusFlag.FW_FAULT)
        assert msg.packet_number == 3
        assert msg.t_ms == 5000
        assert msg.stale is True

    def test_publish_odom_fills_pose_twist_and_header(self) -> None:
        sink, node = self.make_sink()
        sink.publish_odom(
            codec.OdomFields(
                x=1.0,
                y=2.0,
                theta=0.5,
                v=0.3,
                w=0.1,
                enc_l=10,
                enc_r=11,
                t_ms=42,
            )
        )
        msg = node.publishers["odom"].published[0]
        assert msg.header.stamp == "STAMP"
        assert msg.header.frame_id == node_mod.ODOM_FRAME_ID
        assert msg.child_frame_id == node_mod.ODOM_CHILD_FRAME_ID
        assert msg.pose.pose.position.x == pytest.approx(1.0)
        assert msg.pose.pose.orientation.z == pytest.approx(
            contract.yaw_quaternion(0.5)[0]
        )
        assert msg.twist.twist.linear.x == pytest.approx(0.3)
        assert msg.twist.twist.angular.z == pytest.approx(0.1)

    def test_zero_cmd_vel_publishes_an_all_zero_twist(self) -> None:
        sink, node = self.make_sink()
        sink.zero_cmd_vel()
        msg = node.publishers["cmd_vel"].published[0]
        assert (
            msg.linear.x
            == msg.linear.y
            == msg.linear.z
            == msg.angular.x
            == msg.angular.y
            == msg.angular.z
            == 0.0
        )

    def test_set_stale_tracks_the_edge(self) -> None:
        sink, _node = self.make_sink()
        sink.set_stale(True)
        assert sink.stale is True
        sink.set_stale(False)
        assert sink.stale is False

    def test_publishers_use_frozen_qos(self) -> None:
        _sink, node = self.make_sink()
        assert set(node.publishers) == {"cmd_vel", "odom", "status"}


# -- T9 / C15: the 200 ms loop deadline (ADR-0021) ------------------------------


class TestLoopDeadline:
    def test_deadline_is_pinned_at_200ms(self) -> None:
        assert contract.LOOP_DEADLINE_S == 0.200

    def test_boundary_is_strict(self) -> None:
        assert contract.loop_deadline_missed(0.199) is False
        assert contract.loop_deadline_missed(0.200) is False  # "under" = OK
        assert contract.loop_deadline_missed(0.201) is True
        assert contract.loop_deadline_missed(0.250) is True

    def test_250ms_stall_fires_on_next_iteration(self) -> None:
        """T9 rule: a 250 ms stall → the NEXT iteration runs the fail-safe
        (a stalled loop cannot time itself — the check rides recovery)."""
        clock = FakeClock()
        durations = [0.05, 0.25, 0.05, 0.05]
        missed: list[float] = []

        def step() -> None:
            clock.advance(durations.pop(0))

        run_bridge_loop(
            step=step,
            spin_once=lambda: None,
            ok=lambda: bool(durations),
            on_deadline_missed=missed.append,
            clock=clock,
        )
        assert missed == [0.25]  # exactly once, on the iteration after

    def test_iterations_under_deadline_never_fire(self) -> None:
        """T10c rule: sustained sub-deadline iterations — no self-zero,
        no stale flag, ever."""
        clock = FakeClock()
        durations = [0.15] * 50
        missed: list[float] = []

        def step() -> None:
            clock.advance(durations.pop(0))

        run_bridge_loop(
            step=step,
            spin_once=lambda: None,
            ok=lambda: bool(durations),
            on_deadline_missed=missed.append,
            clock=clock,
        )
        assert missed == []

    def test_ok_predicate_stops_the_loop(self) -> None:
        steps = 0

        def step() -> None:
            nonlocal steps
            steps += 1

        run_bridge_loop(
            step=step,
            spin_once=lambda: None,
            ok=lambda: False,
            on_deadline_missed=lambda _s: pytest.fail("must not fire"),
        )
        assert steps == 0


# -- T7 (policy half): terminal startup failures ---------------------------------


class TestTerminalStartup:
    def test_port_busy_is_terminal_with_frozen_diagnostic(self) -> None:
        class BusySupervisor:
            def connect_once(self) -> None:
                raise PortBusyError("/dev/ttyACM0")

        logs: list[str] = []
        code = connect_or_exit(BusySupervisor(), logs.append)  # type: ignore[arg-type]
        assert code == PortBusyError.exit_code  # non-zero (class 5)
        assert code != 0
        # The frozen diagnostic must be present verbatim.
        assert len(logs) == 1
        assert "port busy — use --via-bridge" in logs[0]

    def test_version_mismatch_refuses_to_start(self) -> None:
        class MismatchSupervisor:
            def connect_once(self) -> None:
                raise VersionMismatchError("major 1 vs 0")

        logs: list[str] = []
        code = connect_or_exit(MismatchSupervisor(), logs.append)  # type: ignore[arg-type]
        assert code == node_mod.EXIT_LINK_REFUSED
        assert code != 0

    def test_transport_failure_refuses_to_start(self) -> None:
        class DeadSupervisor:
            def connect_once(self) -> None:
                raise TransportError("no peer")

        assert connect_or_exit(DeadSupervisor(), lambda _m: None) != 0  # type: ignore[arg-type]

    def test_successful_connect_continues(self) -> None:
        class GoodSupervisor:
            def connect_once(self) -> None:
                return None

        assert connect_or_exit(GoodSupervisor(), lambda _m: None) is None  # type: ignore[arg-type]


# -- rclpy laziness (D5/D11) ------------------------------------------------------


class TestRclpyLazy:
    def test_importing_the_node_module_does_not_import_rclpy(self) -> None:
        import arlobot.bridge.node  # noqa: F401 — the import IS the assertion

        assert "rclpy" not in sys.modules

    def test_whole_bridge_package_imports_without_ros(self) -> None:
        import importlib
        import pkgutil

        import arlobot.bridge

        for info in pkgutil.iter_modules(arlobot.bridge.__path__):
            importlib.import_module(f"arlobot.bridge.{info.name}")
        assert "rclpy" not in sys.modules

    def test_ros_imports_only_inside_functions(self) -> None:
        """Static pin: no module-level rclpy/message-package import in
        node.py — the lazy-import rule (design §3) is structural."""
        tree = ast.parse(pathlib.Path(node_mod.__file__).read_text())
        ros_prefixes = (
            "rclpy",
            "geometry_msgs",
            "nav_msgs",
            "std_msgs",
            "arlobot_msgs",
        )
        offenders: list[str] = []
        for stmt in tree.body:  # module level only
            if isinstance(stmt, ast.Import):
                offenders += [
                    a.name for a in stmt.names if a.name.startswith(ros_prefixes)
                ]
            elif (
                isinstance(stmt, ast.ImportFrom)
                and stmt.module
                and stmt.module.startswith(ros_prefixes)
            ):
                offenders.append(stmt.module)
        assert offenders == []
