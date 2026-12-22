"""test_bridge_sim.py — end-to-end against the sim (the MCU twin, S1).

The committed ``arlobot_sim`` binary speaks the real protocol over TCP
(no hardware evidence fabricated). Covers the acceptance behaviors on a
live peer:

* the relay passes **real** MCU frames (HELLO_ACK, STATUS) byte-for-byte
  to a console client, and console frames (PING) reach the MCU and its
  reply (PONG) comes back — session-blind in both directions;
* killing the sim (transport loss) → zero ``cmd_vel`` once + stale;
* restarting it → §3.2 reconnect (backoff, fresh HELLO, board IDLE) with
  **no replay** of the cmd_vel submitted while stale.
"""

from __future__ import annotations

import pathlib
import socket
import subprocess
import time

import pytest
from arlobot.bridge import BridgeSupervisor, LinkState, RecordingSink, RelayServer
from arlobot.gen import codec
from arlobot.link import FrameFramer, TcpTransport

SIM = pathlib.Path(__file__).resolve().parents[2] / "build" / "arlobot_sim"

pytestmark = pytest.mark.skipif(not SIM.exists(), reason="arlobot_sim not built")


class RecordingTcp:
    """TcpTransport wrapper recording host→MCU frames (replay witness)."""

    def __init__(self, inner: TcpTransport) -> None:
        self.inner = inner
        self.writes: list[bytes] = []

    def read(self, timeout: float) -> bytes:
        return self.inner.read(timeout)

    def write(self, data: bytes) -> None:
        self.writes.append(bytes(data))
        self.inner.write(data)

    def close(self) -> None:
        self.inner.close()

    def msg_ids(self) -> list[int]:
        return [codec.frame_decode(w).msg_id for w in self.writes]


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Sim:
    """One arlobot_sim process on a fixed loopback port."""

    def __init__(self, port: int, nvm_file: pathlib.Path) -> None:
        self.port = port
        self.proc = subprocess.Popen(
            [
                str(SIM),
                "--tcp",
                f"127.0.0.1:{port}",
                "--nvm-file",
                str(nvm_file),
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        deadline = time.monotonic() + 5.0
        while True:
            try:
                probe = socket.create_connection(("127.0.0.1", port), timeout=0.2)
                probe.close()
                return
            except OSError:
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.02)

    def kill(self) -> None:
        self.proc.terminate()
        self.proc.wait(timeout=5)


def pump(sup: BridgeSupervisor, seconds: float) -> None:
    """Drive the bridge loop for a wall-clock window (healthy-link wait)."""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        sup.step()
        time.sleep(0.005)


def collect_frames(
    sup: BridgeSupervisor, sock: socket.socket, framer: FrameFramer, seconds: float
):
    """Step the bridge and read the console socket for ``seconds``.

    The bridge must keep stepping: relay flushes happen in its loop.
    """
    got = []
    deadline = time.monotonic() + seconds
    sock.settimeout(0.02)
    while time.monotonic() < deadline:
        sup.step()
        try:
            data = sock.recv(65536)
        except TimeoutError:
            continue
        if not data:
            break
        got.extend(framer.feed(data, time.monotonic()))
    return got


def step_until(sup: BridgeSupervisor, state: LinkState, seconds: float) -> bool:
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        sup.step()
        if sup.state is state:
            return True
        time.sleep(0.005)
    return sup.state is state


@pytest.fixture
def sim_port() -> int:
    return free_port()


def make_bridge(port: int, relay: RelayServer, sink: RecordingSink):
    sessions: list[RecordingTcp] = []

    def link_factory() -> RecordingTcp:
        rec = RecordingTcp(TcpTransport.connect("127.0.0.1", port))
        sessions.append(rec)
        return rec

    sup = BridgeSupervisor(link_factory, sink=sink, relay=relay, poll_timeout=0.02)
    return sup, sessions


class TestSimRelay:
    def test_console_sees_real_frames_and_round_trips(
        self, sim_port: int, tmp_path: pathlib.Path
    ) -> None:
        sim = Sim(sim_port, tmp_path / "nvm.bin")
        relay = RelayServer("127.0.0.1", 0)
        sink = RecordingSink()
        try:
            console = socket.create_connection(("127.0.0.1", relay.port), timeout=2)
            # Register the console with the relay BEFORE the bridge
            # handshakes, so the mirrored HELLO_ACK has a recipient.
            deadline = time.monotonic() + 2.0
            while relay.client_count != 1 and time.monotonic() < deadline:
                relay.service()
                time.sleep(0.005)
            assert relay.client_count == 1
            sup, _ = make_bridge(sim_port, relay, sink)
            sup.connect_once()
            assert sup.state is LinkState.LINK_UP
            # Pump so the tee's queued bytes flush to the console.
            frames = collect_frames(sup, console, FrameFramer(), 1.5)
            ids = [f.msg_id for f in frames]
            # Real HELLO_ACK (the bridge's own handshake, mirrored raw)…
            assert int(codec.MsgId.HELLO_ACK) in ids
            hello = next(
                codec.hello_ack_decode(f.body)
                for f in frames
                if f.msg_id == int(codec.MsgId.HELLO_ACK)
            )
            assert hello.board_id == 0x51C7_0001  # frozen sim constant
            # …plus the live 5 Hz STATUS stream.
            assert ids.count(int(codec.MsgId.STATUS)) >= 3
            # Console → MCU: a PING from the console reaches the sim and
            # its PONG comes back through the relay (session-blind).
            ping = codec.frame_encode(
                int(codec.MsgId.PING),
                77,
                codec.ping_encode(codec.PingFields(t_ms=1234)),
            )
            console.sendall(ping)
            t0 = time.monotonic()
            pong = None
            framer = FrameFramer()
            while time.monotonic() - t0 < 2.0 and pong is None:
                sup.step()  # relay.service() forwards console bytes
                try:
                    console.settimeout(0.05)
                    data = console.recv(65536)
                except TimeoutError:
                    continue
                for f in framer.feed(data or b"", time.monotonic()):
                    if f.msg_id == int(codec.MsgId.PONG):
                        pong = codec.ping_decode(f.body)
            assert pong is not None and pong.t_ms == 1234
            sup.shutdown()
            console.close()
        finally:
            relay.close()
            sim.kill()


class TestSimFailsafeAndReconnect:
    def test_kill_zeroes_stales_then_reconnects_without_replay(
        self, sim_port: int, tmp_path: pathlib.Path
    ) -> None:
        nvm = tmp_path / "nvm.bin"
        sim = Sim(sim_port, nvm)
        relay = RelayServer("127.0.0.1", 0)
        sink = RecordingSink()
        try:
            sup, sessions = make_bridge(sim_port, relay, sink)
            sup.connect_once()
            assert sup.state is LinkState.LINK_UP
            # Let a few STATUS frames flow so the loss detector is armed.
            pump(sup, 0.4)
            assert len(sink.statuses) >= 1

            # Transport loss: kill the sim mid-session.
            sim.kill()
            assert step_until(sup, LinkState.STALE, 2.0)
            assert sink.zero_cmd_vel_calls == 1  # zeroed exactly once
            assert sink.stale_edges == [True]
            # A command submitted while stale must never be replayed.
            sup.submit_cmd_vel(0.6, 0.2)

            # Restart: §3.2 reconnect — backoff, fresh HELLO, board IDLE.
            sim2 = Sim(sim_port, nvm)
            assert step_until(sup, LinkState.LINK_UP, 3.0)
            assert sink.stale_edges == [True, False]
            assert sink.zero_cmd_vel_calls == 1  # no spurious second zero
            pump(sup, 0.5)  # let STATUS flow again
            new_session_cmds = sessions[-1].msg_ids()
            assert int(codec.MsgId.CMD_VEL) not in new_session_cmds  # no replay
            assert int(codec.MsgId.HELLO) in new_session_cmds  # fresh session
            # The repeated HELLO lands the board IDLE (§2.2): motion never
            # auto-resumes — the fresh session's STATUS says so.
            modes = [s.mode for s, stale in sink.statuses if s and not stale]
            assert modes and set(modes[-5:]) == {int(codec.Mode.IDLE)}
            sup.shutdown()
            sim2.kill()
        finally:
            relay.close()
