"""test_bridge_ros_docker.py — live T1–T10 contract tests inside ``ros:humble``.

Every test here needs a real ROS graph (plan D11), so the whole module
skips when ``rclpy``/``arlobot_msgs`` are not importable or the sim is not
built. Run inside the bridge image (exact command in the bead DONE note)::

    docker run --rm -v $PWD:/ws -w /ws ros:humble bash -lc \\
      "pip install -e host && colcon build --packages-select arlobot_msgs --paths ros \\
       && . install/setup.bash && pytest host/tests/test_bridge_ros_docker.py"

The MCU is the committed ``arlobot_sim`` binary over TCP (no fabricated
hardware evidence). The bridge node runs as a real subprocess
(``python -m arlobot.bridge.node``) for the topic/teardown tests; T9/T10
drive the loop in-process because the test must instrument every
iteration. The static/logic halves of these rules are pinned ROS-free in
``test_bridge_ros_contract.py``.

Test-to-T mapping (plan §7.1 table): T1 topics/types/QoS · T2 estop edge ·
T3 kill-sim fail-safe · T4 B6 floor + teardown restore · T5 SIGKILL
persistence · T6 concurrent-client guard · T7 flock terminal · T8 drop +
reconnect no-replay · T9 loop-stall fail-safe · T10 telemetry flood.
"""

from __future__ import annotations

import fcntl
import os
import subprocess
import sys
import threading
import time
from collections import defaultdict
from collections.abc import Callable
from typing import Any

import pytest
from arlobot.bridge.node import (
    RosBridgeSink,
    RosBridgeSupervisor,
    load_ros_types,
    run_bridge_loop,
    wire_subscriptions,
)
from arlobot.gen import codec
from arlobot.link import LinkClient, TcpTransport, connect_relay
from test_bridge_sim import SIM, Sim, free_port

try:
    import rclpy
    from arlobot_msgs.msg import Status
    from geometry_msgs.msg import Twist
    from nav_msgs.msg import Odometry
    from rclpy.executors import SingleThreadedExecutor
    from rclpy.qos import ReliabilityPolicy
    from std_msgs.msg import Bool

    ROS_IMPORT_ERROR: str | None = None
except ImportError as exc:  # pragma: no cover — exercised only outside ROS
    ROS_IMPORT_ERROR = str(exc)

pytestmark = [
    pytest.mark.skipif(
        ROS_IMPORT_ERROR is not None, reason=f"no ROS runtime: {ROS_IMPORT_ERROR}"
    ),
    pytest.mark.skipif(not SIM.exists(), reason="arlobot_sim not built"),
]

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))

ESTOP_LATCHED = int(codec.StatusFlag.ESTOP_LATCHED)
TELEM_KEYS = (0x0500, 0x0501, 0x0502, 0x0503)


def tcp_transport(port: int) -> TcpTransport:
    return TcpTransport.connect("127.0.0.1", port)


def wait_until(
    predicate: Callable[[], bool],
    timeout: float,
    what: str,
    poll: Callable[[], None] | None = None,
) -> None:
    """Poll ``predicate`` until true or fail with a readable message."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if poll is not None:
            poll()
        if predicate():
            return
        time.sleep(0.01)
    pytest.fail(f"condition not met within {timeout:.1f}s: {what}")


class Probe:
    """A second ROS node that records everything the bridge publishes."""

    def __init__(self) -> None:
        self.node = rclpy.create_node("contract_probe")
        self.records: dict[str, list[tuple[float, Any]]] = defaultdict(list)

    def subscribe(self, topic: str, type_: type) -> None:
        self.node.create_subscription(
            type_,
            topic,
            lambda msg: self.records[topic].append((time.monotonic(), msg)),
            10,
        )

    def spin(self) -> None:
        rclpy.spin_once(self.node, timeout_sec=0.01)

    def seen(self, topic: str) -> list[Any]:
        return [msg for _t, msg in self.records[topic]]

    def last(self, topic: str) -> Any:
        return self.records[topic][-1][1]

    def fresh(self, topic: str, since: float) -> list[Any]:
        return [msg for t, msg in self.records[topic] if t >= since]

    def destroy(self) -> None:
        self.node.destroy_node()


@pytest.fixture()
def ros():
    rclpy.init()
    try:
        yield
    finally:
        if rclpy.ok():
            rclpy.shutdown()


@pytest.fixture()
def probe(ros):
    p = Probe()
    p.subscribe("/status", Status)
    p.subscribe("/odom", Odometry)
    p.subscribe("/cmd_vel", Twist)
    yield p
    p.destroy()


@pytest.fixture()
def sim(tmp_path):
    sim_proc = Sim(free_port(), tmp_path / "nvm.bin")
    yield sim_proc
    if sim_proc.proc.poll() is None:
        sim_proc.kill()


@pytest.fixture()
def bridge(ros):
    """Factory launching ``python -m arlobot.bridge.node`` against a sim port."""
    procs: list[subprocess.Popen] = []

    def start(sim_port: int, relay_port: int | None = None):
        relay_port = relay_port if relay_port is not None else free_port()
        proc = subprocess.Popen(
            [
                sys.executable,
                "-m",
                "arlobot.bridge.node",
                "--tcp",
                f"127.0.0.1:{sim_port}",
                "--relay",
                f"127.0.0.1:{relay_port}",
            ],
            cwd=REPO_ROOT,
            stderr=subprocess.PIPE,
            text=True,
        )
        procs.append(proc)
        return proc, relay_port

    yield start
    for proc in procs:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=10)


def wait_bridge_up(probe: Probe) -> None:
    """Block until the bridge's four contract topics are visible."""

    def check() -> bool:
        # rclpy Humble returns a list of (name, types) pairs; dict() keeps
        # the membership test correct across rclpy versions.
        names = dict(probe.node.get_topic_names_and_types())
        return all(
            topic in names
            for topic in ("/cmd_vel", "/odom", "/status", "/emergency_stop")
        )

    wait_until(check, 10.0, "bridge topics visible", poll=probe.spin)


def open_console(relay_port: int) -> LinkClient:
    """Console client over the bridge relay (raw COBS, end-to-end HELLO)."""
    client = LinkClient(connect_relay("127.0.0.1", relay_port))
    client.hello()
    return client


def cfg_get(client: LinkClient, key: int) -> float:
    result = client.command(
        codec.MsgId.CFG_GET, codec.cfg_get_encode(codec.CfgGetFields(key=key))
    )
    assert result.ok
    deadline = time.monotonic() + 2.0
    while time.monotonic() < deadline:
        for frame in client.poll(0.01):
            if frame.msg_id == int(codec.MsgId.CFG_SNAPSHOT) and frame.body:
                snap = codec.cfg_snapshot_decode(frame.body)
                if snap.key == key:
                    return float(snap.value)
    pytest.fail(f"no CFG_SNAPSHOT for key {key:#06x}")


def cfg_set(client: LinkClient, key: int, value: float) -> None:
    result = client.command(
        codec.MsgId.CFG_SET,
        codec.cfg_set_encode(codec.CfgSetFields(key=key, value=value)),
    )
    assert result.ok


def estop_clear_via_relay(relay_port: int) -> None:
    """Release the latch the frozen way: ESTOP_CLEAR through the relay."""
    client = open_console(relay_port)
    try:
        result = client.command(
            codec.MsgId.ESTOP_CLEAR,
            codec.estop_clear_encode(
                codec.EstopClearFields(magic=codec.ESTOP_CLEAR_MAGIC)
            ),
        )
        assert result.ok
    finally:
        client.close()


# -- T1: subscriber-observed names/types/QoS ------------------------------------


def test_T1_topics_types_qos(probe, sim, bridge):
    _proc, _relay = bridge(sim.port)
    wait_bridge_up(probe)
    names = dict(probe.node.get_topic_names_and_types())
    assert names["/cmd_vel"] == ["geometry_msgs/msg/Twist"]
    assert names["/odom"] == ["nav_msgs/msg/Odometry"]
    assert names["/status"] == ["arlobot_msgs/msg/Status"]
    assert names["/emergency_stop"] == ["std_msgs/msg/Bool"]

    # Topic visibility (wait_bridge_up) lands before per-endpoint DDS
    # discovery under full-suite load: the bridge's publisher/subscription
    # can still be missing from get_*_info_by_topic once the topic name is
    # already known, so a single sample races the daemon (flaky "no endpoint
    # info" failures). Poll for the complete expected endpoint set per topic
    # under one bounded deadline instead of sampling once.
    endpoint_deadline_s = 15.0

    def endpoint_qos(get_info, topic: str, expected_nodes: set[str]):
        # rclpy Humble exposes endpoint QoS only per-topic; filter to the
        # bridge node (other publishers on the topic must not confuse it).
        deadline = time.monotonic() + endpoint_deadline_s
        while True:
            infos = get_info(topic)
            present = {i.node_name for i in infos}
            bridge_infos = [
                i
                for i in infos
                if i.node_name == "arlobot_bridge" and i.node_namespace == "/"
            ]
            if bridge_infos and expected_nodes <= present:
                return bridge_infos[0].qos_profile
            if time.monotonic() >= deadline:
                missing = sorted(expected_nodes - present)
                pytest.fail(
                    f"no endpoint info from arlobot_bridge on {topic} within "
                    f"{endpoint_deadline_s:.0f}s (missing endpoints: "
                    f"{missing or 'none named'})"
                )
            probe.spin()
            time.sleep(0.05)

    # Reliability is the only QoS policy DDS discovery propagates on this
    # stack (history/depth arrive as UNKNOWN); the exact keep-last(1)/(10)
    # depths are pinned by the offline contract tests (test_bridge_ros_
    # contract.py). Live, we prove every contract endpoint is RELIABLE.
    for topic in ("/odom", "/status"):
        qos = endpoint_qos(
            probe.node.get_publishers_info_by_topic, topic, {"arlobot_bridge"}
        )
        assert qos.reliability == ReliabilityPolicy.RELIABLE
    for topic in ("/cmd_vel", "/emergency_stop"):
        # The probe subscribes to /cmd_vel in the fixture, so its own
        # endpoint is part of that topic's expected set; /emergency_stop
        # is bridge-only here.
        expected = {"arlobot_bridge", "contract_probe"}
        if topic == "/emergency_stop":
            expected = {"arlobot_bridge"}
        qos = endpoint_qos(
            probe.node.get_subscriptions_info_by_topic, topic, expected
        )
        assert qos.reliability == ReliabilityPolicy.RELIABLE


# -- T2: /emergency_stop rising edge → ESTOP (safety §8) -------------------------


def test_T2_estop_rising_edge_latches_and_clears(probe, sim, bridge):
    _proc, relay = bridge(sim.port)
    wait_bridge_up(probe)
    wait_until(lambda: probe.seen("/status"), 5.0, "first status", poll=probe.spin)

    pub = probe.node.create_publisher(Bool, "/emergency_stop", 1)
    # false is a no-op: nothing latches.
    pub.publish(Bool(data=False))
    time.sleep(0.3)
    probe.spin()
    assert not probe.last("/status").flags & ESTOP_LATCHED

    # rising edge → ESTOP → sim latch visible in STATUS flags.
    pub.publish(Bool(data=True))
    wait_until(
        lambda: bool(probe.last("/status").flags & ESTOP_LATCHED),
        2.0,
        "ESTOP latch after rising edge",
        poll=probe.spin,
    )
    # A held true sends nothing further (the edge gate is pinned offline in
    # test_bridge_ros_contract.py — not externally observable here); false
    # never auto-clears the latch.
    pub.publish(Bool(data=True))
    pub.publish(Bool(data=False))
    time.sleep(0.5)
    probe.spin()
    assert probe.last("/status").flags & ESTOP_LATCHED

    # release only via ESTOP_CLEAR (here: through the relay — the CLI path).
    estop_clear_via_relay(relay)
    wait_until(
        lambda: not probe.last("/status").flags & ESTOP_LATCHED,
        3.0,
        "latch cleared by ESTOP_CLEAR",
        poll=probe.spin,
    )


# -- T3: kill sim mid-session → zero + stale + odom stop --------------------------

# §7.1 T3 frozen threshold: ``cmd_vel`` zeroed within 500 ms of the loss.
# The value is read from the same frozen codec constant the supervisor's
# loss detector enforces, so the test asserts the contract itself and
# cannot silently drift from it. This is the bound the MEASURED latency
# must fit inside — never a relaxed poll timeout (gap G1, arlobot-ourl.3).
SAFE_STOP_DEADLINE_S = codec.TIMING_HOST_LINK_LOSS_MS / 1000.0

# Polling may continue briefly past the deadline so a late zero is still
# recorded for the failure diagnostics; the assertion below always
# measures the raw elapsed time against SAFE_STOP_DEADLINE_S, never
# against this collection window.
OBSERVATION_TAIL_S = 0.5


def first_zero_cmd_vel_after(probe: Probe, start: float) -> float | None:
    """End observation event: monotonic timestamp of the first zero-valued
    ``cmd_vel`` the probe received at or after ``start`` (None if none)."""
    return next(
        (
            t
            for t, m in probe.records["/cmd_vel"]
            if t >= start and m.linear.x == 0.0 and m.angular.z == 0.0
        ),
        None,
    )


def assert_zero_within_safe_stop(
    t_start: float,
    t_zero: float | None,
    *,
    deadline: float = SAFE_STOP_DEADLINE_S,
) -> float:
    """Assert the measured kill→zero latency fits the frozen §7.1 T3 bound.

    Pure timing arithmetic (so the threshold is itself testable — see the
    negative control): a missing observation, or any elapsed time over the
    deadline, raises AssertionError. Exactly the deadline passes ("within
    500 ms" is inclusive)."""
    if t_zero is None:
        raise AssertionError(
            f"§7.1 T3 violated: no zero cmd_vel observed at all "
            f"(bound {deadline * 1000:.0f} ms after the start event)"
        )
    elapsed = t_zero - t_start
    if elapsed > deadline:
        raise AssertionError(
            f"§7.1 T3 violated: cmd_vel zeroed {elapsed * 1000:.0f} ms after "
            f"the start event — over the frozen {deadline * 1000:.0f} ms bound"
        )
    return elapsed


def t3_diagnostics(probe: Probe, killed: float, t_zero: float | None) -> str:
    """Failure timeline for a T3 threshold miss: every ``cmd_vel``/``status``
    the probe saw around the kill, relative to the start event, so a late
    or missing zero is diagnosable from the report alone."""
    lines = [f"T3 timeline (t=0 at sim kill {killed:.6f}):"]
    for t, m in probe.records["/cmd_vel"]:
        if t >= killed - 0.001:
            lines.append(
                f"  cmd_vel +{(t - killed) * 1000:7.1f} ms  "
                f"v={m.linear.x:.3f} w={m.angular.z:.3f}"
            )
    for t, m in probe.records["/status"]:
        if t >= killed - 0.001:
            lines.append(f"  status  +{(t - killed) * 1000:7.1f} ms  stale={m.stale}")
    last_odom = max((t for t, _m in probe.records["/odom"]), default=None)
    lines.append(
        "  last odom "
        + (f"+{(last_odom - killed) * 1000:.1f} ms" if last_odom else "never")
    )
    lines.append(f"  first zero cmd_vel: {t_zero if t_zero is not None else 'never'}")
    return "\n".join(lines)


def test_T3_kill_sim_zeroes_cmd_vel_and_goes_stale(probe, sim, bridge):
    _proc, _relay = bridge(sim.port)
    wait_bridge_up(probe)
    wait_until(
        lambda: probe.seen("/odom"), 5.0, "odom flowing before kill", poll=probe.spin
    )

    # Observation events (§7.1 T3): start = monotonic timestamp of the sim
    # kill; end = monotonic timestamp of the first zero cmd_vel received on
    # the ROS topic (the probe stamps every message at callback time, one
    # monotonic clock with the kill event).
    killed = time.monotonic()
    sim.proc.kill()
    sim.proc.wait(timeout=5)

    # Poll only to collect the end event; the bound is asserted on the
    # measured elapsed time below, not on this window.
    while time.monotonic() < killed + SAFE_STOP_DEADLINE_S + OBSERVATION_TAIL_S:
        probe.spin()
        if first_zero_cmd_vel_after(probe, killed) is not None:
            break

    t_zero = first_zero_cmd_vel_after(probe, killed)
    try:
        elapsed = assert_zero_within_safe_stop(killed, t_zero)
    except AssertionError as exc:
        pytest.fail(f"{exc}\n{t3_diagnostics(probe, killed, t_zero)}")
    print(f"T3: cmd_vel zeroed {elapsed * 1000:.0f} ms after sim kill")

    # Negative control: the same assertion must reject a deliberately
    # delayed observation — the real end event shifted a full deadline
    # past the start, proving the bound is enforced, not tautological.
    with pytest.raises(AssertionError):
        assert_zero_within_safe_stop(killed, t_zero + SAFE_STOP_DEADLINE_S)

    # Separately bounded checks — neither is part of the 500 ms cmd_vel
    # bound: staleness lands via the fail-safe path (stale STATUS keeps
    # flowing ≥ 1 Hz, §7.1) and odom stops.
    wait_until(
        lambda: bool(probe.seen("/status")) and probe.last("/status").stale,
        2.0,
        "status.stale=true",
        poll=probe.spin,
    )
    # odom stops: no new odom for a full second after staleness.
    probe.spin()
    last_odom = max((t for t, _m in probe.records["/odom"]), default=0.0)
    time.sleep(1.0)
    probe.spin()
    assert not probe.fresh("/odom", last_odom + 0.001), "odom must stop while stale"


def test_T3_negative_control_threshold_rejects_delayed_observation():
    """The T3 threshold check must be a real bound, not a tautology: the
    pure timing assertion accepts an observation exactly at the bound and
    rejects every controlled over-threshold one (and a missing one)."""
    assert assert_zero_within_safe_stop(0.0, SAFE_STOP_DEADLINE_S) == pytest.approx(
        SAFE_STOP_DEADLINE_S
    )
    for late in (SAFE_STOP_DEADLINE_S + 0.001, 0.650, 5.0):
        with pytest.raises(AssertionError):
            assert_zero_within_safe_stop(0.0, late)
    with pytest.raises(AssertionError):
        assert_zero_within_safe_stop(0.0, None)


# -- T4: B6 floor via live CFG_SET, never CFG_SAVE, restore on teardown -----------


def test_T4_b6_floor_and_teardown_restore(probe, sim, bridge, tmp_path):
    # Zero every telem.* key live BEFORE the bridge session starts.
    client = LinkClient(tcp_transport(sim.port))
    client.hello()
    for key in TELEM_KEYS:
        cfg_set(client, key, 0.0)
    assert cfg_get(client, 0x0500) == 0.0
    client.close()

    proc, _relay = bridge(sim.port)
    # The floor is observable without stealing control: STATUS flow exists
    # at >= 4 Hz only because the bridge raised telem.status_hz from 0.
    wait_until(
        lambda: probe.seen("/status"),
        5.0,
        "status flowing (floor raised)",
        poll=probe.spin,
    )

    proc.terminate()
    proc.wait(timeout=10)
    # Normal teardown restores the previous value (0).
    after = LinkClient(tcp_transport(sim.port))
    after.hello()
    assert cfg_get(after, 0x0500) == 0.0
    after.close()

    # "never CFG_SAVE": restart the sim on the same NVM file. Neither the
    # test's zeroing nor the bridge's raise was persisted (CFG_SET applies
    # live, does not persist — protocol §4), so the store comes back at the
    # ROM default, not 0.0 or the floor value.
    sim.proc.kill()
    sim.proc.wait(timeout=5)
    Sim(sim.port, tmp_path / "nvm.bin")
    client = LinkClient(tcp_transport(sim.port))
    client.hello()
    assert cfg_get(client, 0x0500) == 10.0
    client.close()


# -- T5: SIGKILL the bridge → raised value persists; next session re-applies ------


def test_T5_sigkill_persists_and_next_session_reapplies(ros, sim):
    client = LinkClient(tcp_transport(sim.port))
    client.hello()
    cfg_set(client, 0x0500, 0.0)
    client.close()

    proc = subprocess.Popen(
        [sys.executable, "-m", "arlobot.bridge.node", "--tcp", f"127.0.0.1:{sim.port}"],
        cwd=REPO_ROOT,
        stderr=subprocess.PIPE,
        text=True,
    )
    probe = Probe()
    probe.subscribe("/status", Status)
    try:
        wait_until(
            lambda: probe.seen("/status"),
            5.0,
            "first session raised floor",
            poll=probe.spin,
        )
        proc.kill()
        proc.wait(timeout=5)

        # Abnormal teardown: the raised value persists live (v0.6 §3.2).
        client = LinkClient(tcp_transport(sim.port))
        client.hello()
        assert cfg_get(client, 0x0500) >= 1.0
        client.close()

        # A second session re-reads and re-applies without complaint.
        proc2 = subprocess.Popen(
            [
                sys.executable,
                "-m",
                "arlobot.bridge.node",
                "--tcp",
                f"127.0.0.1:{sim.port}",
            ],
            cwd=REPO_ROOT,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            wait_until(
                lambda: probe.seen("/status"), 5.0, "second session up", poll=probe.spin
            )
        finally:
            proc2.terminate()
            proc2.wait(timeout=10)
    finally:
        probe.destroy()


# -- T6: concurrent client changes the key → teardown must not clobber ------------


def test_T6_concurrent_client_value_survives_teardown(probe, sim, bridge):
    proc, relay = bridge(sim.port)
    wait_until(lambda: probe.seen("/status"), 5.0, "bridge session up", poll=probe.spin)

    client = open_console(relay)
    cfg_set(client, 0x0500, 5.0)  # third-party value mid-session
    client.close()
    time.sleep(0.5)

    # Graceful teardown: the guarded restore must leave 5 untouched.
    proc.terminate()
    proc.wait(timeout=10)

    after = LinkClient(tcp_transport(sim.port))
    after.hello()
    assert cfg_get(after, 0x0500) == 5.0
    after.close()


# -- T7: second bridge instance is terminal "port busy"; flock releases -----------


def test_T7_second_instance_port_busy():
    # A pty stands in for a CDC device node (same technique as
    # test_bridge_flock.py — no fabricated hardware).
    master, slave = os.openpty()
    slave_path = os.ttyname(slave)
    try:
        # Stand in for a bridge already holding the port.
        fcntl.flock(slave, fcntl.LOCK_EX | fcntl.LOCK_NB)
        proc = subprocess.run(
            [sys.executable, "-m", "arlobot.bridge.node", "--port", slave_path],
            check=False,
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            timeout=30,
        )
        assert proc.returncode != 0
        assert "port busy — use --via-bridge" in proc.stderr

        # Clean release: with the port free again, flock is acquirable
        # (the busy-exited node never kept a lock behind).
        fcntl.flock(slave, fcntl.LOCK_UN)
        probe_fd = os.open(slave_path, os.O_RDWR)
        try:
            fcntl.flock(probe_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)  # must not raise
            fcntl.flock(probe_fd, fcntl.LOCK_UN)
        finally:
            os.close(probe_fd)
    finally:
        os.close(master)
        os.close(slave)


# -- T8: drop + return → reconnect, IDLE, no stale cmd_vel replay -----------------


def test_T8_reconnect_no_replay(probe, sim, bridge, tmp_path):
    _proc, relay = bridge(sim.port)
    wait_bridge_up(probe)
    wait_until(lambda: probe.seen("/status"), 5.0, "session up", poll=probe.spin)

    sim.proc.kill()
    sim.proc.wait(timeout=5)
    wait_until(
        lambda: probe.last("/status").stale, 1.5, "stale after drop", poll=probe.spin
    )

    # cmd_vel submitted while stale must be ignored and never replayed.
    cmd_pub = probe.node.create_publisher(Twist, "/cmd_vel", 10)
    twist = Twist()
    twist.linear.x = 0.5
    cmd_pub.publish(twist)
    time.sleep(0.3)

    Sim(sim.port, tmp_path / "nvm.bin")  # same port, same NVM file
    wait_until(
        lambda: not probe.last("/status").stale,
        10.0,
        "reconnected (stale cleared)",
        poll=probe.spin,
    )
    # The board is IDLE and the stale cmd_vel did not replay: read the raw
    # STATUS the relay passes to a console client (v_cmd stays 0, mode IDLE).
    time.sleep(0.5)
    client = open_console(relay)
    try:
        deadline = time.monotonic() + 3.0
        statuses = []
        while time.monotonic() < deadline and not statuses:
            for frame in client.poll(0.05):
                if frame.msg_id == int(codec.MsgId.STATUS) and frame.body:
                    statuses.append(codec.status_decode(frame.body))
        assert statuses, "no relayed STATUS for the console client"
        assert all(s.v_cmd == 0.0 for s in statuses), "stale cmd_vel must not replay"
        assert all(s.mode == int(codec.Mode.IDLE) for s in statuses)
    finally:
        client.close()


# -- T9: 250 ms loop stall → next iteration zeroes + goes stale (C15) --------------


def test_T9_loop_stall_fail_safe(probe, sim):
    node = rclpy.create_node("t9_bridge")
    sink = RosBridgeSink(node, load_ros_types())
    supervisor = RosBridgeSupervisor(
        lambda: tcp_transport(sim.port), sink=sink, log=lambda _m: None
    )
    supervisor.connect_once()

    # rclpy.spin_once() shares one process-global default executor; the
    # probe's main thread and this loop spin *different* nodes concurrently,
    # so each needs its own executor (sharing one corrupts the wait set —
    # Humble raises IndexError "wait set index too big").
    loop_executor = SingleThreadedExecutor()
    loop_executor.add_node(node)

    stall = {"pending": True}
    stop = {"run": True}

    def step() -> None:
        if stall["pending"]:
            stall["pending"] = False
            time.sleep(0.25)  # the injected 250 ms stall (under the 500 ms
            # link-loss window, so any staleness here is the C15 path)
        supervisor.step()

    def loop() -> None:
        run_bridge_loop(
            step=step,
            spin_once=lambda: loop_executor.spin_once(timeout_sec=0.005),
            ok=lambda: stop["run"],
            on_deadline_missed=lambda s: supervisor.enter_stale(f"stall {s:.3f}s"),
        )

    thread = threading.Thread(target=loop, daemon=True)
    thread.start()
    try:

        def zeroed() -> bool:
            probe.spin()
            return any(
                m.linear.x == 0.0 and m.angular.z == 0.0 for m in probe.seen("/cmd_vel")
            )

        # (a) The C15 miss lands the same fail-safe as link loss: zero
        # cmd_vel once (enter_stale closes the session before publishing).
        wait_until(zeroed, 2.0, "stall → zero cmd_vel")

        # (b) On a healthy link the bridge would self-heal via reconnect
        # (0.5 s first backoff) before the 1 s stale heartbeat can fire.
        # Occupy the sim's single TCP slot so the STALE episode persists
        # and the stale=true STATUS flow (≥ 1 Hz, §7.1) is observable.
        hold = LinkClient(tcp_transport(sim.port))
        hold.hello()
        try:
            wait_until(
                lambda: bool(probe.seen("/status")) and probe.last("/status").stale,
                2.5,
                "stale=true STATUS while reconnect blocked",
                poll=probe.spin,
            )
        finally:
            hold.close()

        # (c) Release: forwarding resumes only via the reconnect path —
        # a fresh session lands LINK_UP and stale=false telemetry again.
        wait_until(
            lambda: bool(probe.seen("/status")) and not probe.last("/status").stale,
            4.5,
            "reconnect restores stale=false STATUS",
            poll=probe.spin,
        )
        zeroes = sum(
            1
            for m in probe.seen("/cmd_vel")
            if m.linear.x == 0.0 and m.angular.z == 0.0
        )
        assert zeroes == 1, f"zero cmd_vel must fire once per episode, saw {zeroes}"
    finally:
        stop["run"] = False
        thread.join(timeout=2.0)
        supervisor.shutdown()
        loop_executor.remove_node(node)
        node.destroy_node()


# -- T10: telemetry flood at ROM caps (C16) ---------------------------------------


def test_T10_flood_deadline_and_estop_responsiveness(probe, sim):
    # Push every telem.* key to its ROM cap BEFORE the bridge session
    # (STATUS 50 Hz, ODOM/ENC/SAMPLE 100 Hz — protocol §7 bounds).
    client = LinkClient(tcp_transport(sim.port))
    client.hello()
    for key, cap in ((0x0500, 50.0), (0x0501, 100.0), (0x0502, 100.0), (0x0503, 100.0)):
        cfg_set(client, key, cap)
    client.close()

    node = rclpy.create_node("t10_bridge")
    types = load_ros_types()
    sink = RosBridgeSink(node, types)
    supervisor = RosBridgeSupervisor(
        lambda: tcp_transport(sim.port), sink=sink, log=lambda _m: None
    )
    # The /emergency_stop → ESTOP path lives in the subscription wiring the
    # real node installs (node.py main path); without it a published ESTOP
    # has no subscriber to send it on.
    wire_subscriptions(node, types, supervisor)
    supervisor.connect_once()

    misses: list[float] = []
    stop = {"run": True}

    loop_executor = SingleThreadedExecutor()
    loop_executor.add_node(node)

    def loop() -> None:
        run_bridge_loop(
            step=supervisor.step,
            spin_once=lambda: loop_executor.spin_once(timeout_sec=0.005),
            ok=lambda: stop["run"],
            on_deadline_missed=misses.append,
        )

    thread = threading.Thread(target=loop, daemon=True)
    thread.start()
    try:
        # (b)+(c): sustained flood ~3 s — the loop's own C15 check never
        # fired (every iteration under 200 ms), no self-zero, no stale flag,
        # and telemetry keeps flowing (keep-last(1) drops are permitted,
        # flow collapse is not). The probe must spin continuously: a single
        # spin_once drains one callback, so a bare sleep would under-count
        # the flood rather than prove the flow held.
        flood_end = time.monotonic() + 3.0
        while time.monotonic() < flood_end:
            probe.spin()
        assert misses == [], f"loop deadline missed under flood: {misses}"
        assert all(
            not m.stale for m in probe.seen("/status")
        ), "flood must not set stale"
        # The sim emits STATUS on a fixed 5 Hz divider (main.c tick_div),
        # independent of telem.status_hz — the flood pressure rides ODOM /
        # ENCODERS. So expect the sim's ~15 STATUS in 3 s (with margin),
        # not the 50 Hz a real MCU would produce.
        assert len(probe.seen("/status")) >= 10, "STATUS flow collapsed under flood"
        assert len(probe.seen("/odom")) >= 100, "ODOM flow collapsed under flood"

        # (a): control path unaffected — ESTOP accepted immediately under load.
        # The observable bound rides the sim's fixed 5 Hz STATUS divider
        # (≤ 200 ms to the flag-carrying frame) plus loop slack, so the
        # honest budget is 0.5 s, not the sub-100 ms a real MCU would show.
        pub = probe.node.create_publisher(Bool, "/emergency_stop", 1)
        estop_at = time.monotonic()
        pub.publish(Bool(data=True))

        def latched() -> bool:
            probe.spin()
            return bool(probe.seen("/status")) and bool(
                probe.last("/status").flags & ESTOP_LATCHED
            )

        wait_until(latched, 0.5, "ESTOP latched under flood")
        assert time.monotonic() - estop_at < 0.5
    finally:
        stop["run"] = False
        thread.join(timeout=2.0)
        supervisor.shutdown()
        loop_executor.remove_node(node)
        node.destroy_node()
