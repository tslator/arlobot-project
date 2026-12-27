#!/usr/bin/env python3
"""measure_relay_latency.py — §9 D2: ``--via-bridge`` relay latency under
representative bridge load (host-link-cli-cal.md §9 D2, CLI responsiveness,
not safety). The relay stays session-blind [E110]; this tool only measures.

Approved measurement contract (owner-blessed, bead arlobot-7ms.3):

* **load**: sim link at the MCU telemetry caps — STATUS 50 Hz + ODOM
  100 Hz (ros-bridge-deployment.md flow-control row) — plus a continuous
  ``cmd_vel`` stream while LINK_UP, plus 2 concurrent relay console
  clients draining telemetry;
* **bar**: CLI request→reply round trip through the relay at
  p95 ≤ 100 ms and p99 ≤ 500 ms (anchored to the frozen §3.2 ACK
  budgets: 100 ms normal, 500 ms NVRAM-commit pair);
* **probe**: a representative interactive CLI command — a config read
  (``CFG_GET`` → ACK + CFG_SNAPSHOT, the same exchange the CLI and B6
  perform) — ≥ 100 samples, reported p50/p95/p99/max;
* **R9 check**: control/ACK outranks telemetry relay (supervisor loop
  order), verified at the tail via the bridge's own ``cmd_vel``
  control-response latencies (ACK or NACK — each must stay inside the
  100 ms §3.2 budget). The board is put in PID mode first (via the
  relay) so the cmd_vel stream passes the mode gate, as in production.

Two backends, both driving the real ``BridgeSupervisor`` + ``RelayServer``
(the same objects the ROS node wraps):

* ``py-sim`` (default) — a Python MCU twin (``--backend py-sim``) that
  speaks real COBS frames and emits STATUS/ODOM at the exact contract
  caps. Fidelity choice (documented per the contract): the committed
  ``arlobot_sim`` binary cannot reach the caps — its STATUS stream is a
  fixed 5 Hz divider and its 20 ms tick caps every telem stream at
  50 Hz (firmware/adapters/sim/main.c) — so the exact contract load
  requires the Python twin. Session semantics (HELLO, window-1 ACK,
  CFG_GET/CFG_SET, CMD_VEL) are implemented faithfully; the plant is
  not simulated (no motion model — irrelevant to relay latency).
* ``sim-binary`` (``--backend sim-binary --sim-binary build/arlobot_sim``)
  — the real bridge stack exactly as CI runs it (``test_bridge_sim.py``
  pattern): the committed C sim over TCP. Load is then the sim's own
  ceiling: STATUS 5 Hz (fixed) + ODOM 100 Hz requested via CFG_SET
  (emitted every tick = 50 Hz). This run corroborates the contract run
  on the production sim.

Usage (from anywhere; needs the repo venv, which has ``arlobot``):
    .venv/bin/python tools/measure_relay_latency.py                    # contract load
    .venv/bin/python tools/measure_relay_latency.py --backend sim-binary
    .venv/bin/python tools/measure_relay_latency.py --json out.json

Exit 0 = bar met; 1 = bar missed (an amendment proposal, not a silent
pass); 2 = harness failure.
"""

from __future__ import annotations

import argparse
import json
import math
import pathlib
import socket
import subprocess
import sys
import tempfile
import threading
import time
from dataclasses import dataclass, field

from arlobot.bridge import BridgeSupervisor, LinkState, RelayServer
from arlobot.gen import codec
from arlobot.link import FrameFramer, TcpTransport

REPO_ROOT = pathlib.Path(__file__).resolve().parents[1]
DEFAULT_SIM = REPO_ROOT / "build" / "arlobot_sim"

# Contract load profile (see module docstring).
STATUS_CAP_HZ = 50.0
ODOM_CAP_HZ = 100.0
CMD_VEL_HZ = 20.0
CONSOLE_CLIENTS = 2

# Adequacy bar (§3.2-anchored): p95 ≤ 100 ms, p99 ≤ 500 ms.
BAR_P95_MS = 100.0
BAR_P99_MS = 500.0
# R9 tail check: the bridge's own control ACKs stay inside the normal budget.
ACK_BUDGET_MS = 100.0

_STATUS_KEY = int(codec.ConfigKeyId.TELEM_STATUS_HZ)
_ODOM_KEY = int(codec.ConfigKeyId.TELEM_ODOM_HZ)


# -- percentile helper ---------------------------------------------------------


def percentile(sorted_ms: list[float], pct: float) -> float:
    """Nearest-rank percentile of an ascending list (pct in 0..100)."""
    if not sorted_ms:
        raise ValueError("no samples")
    rank = max(1, math.ceil(pct / 100.0 * len(sorted_ms)))
    return sorted_ms[rank - 1]


@dataclass
class LatencyStats:
    """p50/p95/p99/max summary of one latency population (ms)."""

    n: int
    p50: float
    p95: float
    p99: float
    max: float
    mean: float

    @classmethod
    def of(cls, samples_ms: list[float]) -> LatencyStats:
        s = sorted(samples_ms)
        return cls(
            n=len(s),
            p50=percentile(s, 50),
            p95=percentile(s, 95),
            p99=percentile(s, 99),
            max=s[-1],
            mean=sum(s) / len(s),
        )

    def as_dict(self) -> dict:
        return {
            "n": self.n,
            "p50_ms": round(self.p50, 3),
            "p95_ms": round(self.p95, 3),
            "p99_ms": round(self.p99, 3),
            "max_ms": round(self.max, 3),
            "mean_ms": round(self.mean, 3),
        }

    def __str__(self) -> str:
        return (
            f"n={self.n} p50={self.p50:.1f} p95={self.p95:.1f} "
            f"p99={self.p99:.1f} max={self.max:.1f} ms"
        )


# -- Python MCU twin (py-sim backend) ------------------------------------------


class _PySim:
    """Minimal Python MCU twin speaking real COBS frames over TCP.

    Implements exactly the session behavior the bridge and console
    clients exercise under this measurement (HELLO/HELLO_ACK, window-1
    ACK of ACKed commands per §3.4, CFG_GET → CFG_SNAPSHOT+ACK, live
    CFG_SET, CMD_VEL → ACK, PING → PONG per amended §3.4: PING is
    answered by PONG, never ACK) and streams STATUS/ODOM at
    the configured rates. No plant, faults, or NVRAM — none of them sit
    on the relay latency path. Replies use envelope seq 0 like the C
    sim's session_tx sink.
    """

    _TICK_S = 0.001  # 1 ms emit scheduler

    def __init__(self, status_hz: float, odom_hz: float) -> None:
        self._cfg = {_STATUS_KEY: status_hz, _ODOM_KEY: odom_hz}
        self._listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._listener.bind(("127.0.0.1", 0))
        self._listener.listen(1)
        self.port = int(self._listener.getsockname()[1])
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._serve, daemon=True)
        self._packets = 0
        self._mode = int(codec.Mode.IDLE)
        self._t0 = time.monotonic()

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        self._thread.join(timeout=3.0)
        self._listener.close()

    # -- internals --------------------------------------------------------

    def _serve(self) -> None:
        conn, _ = self._listener.accept()
        # B7 (protocol §1.3): TCP_NODELAY on every link socket — without
        # it, Nagle + delayed-ACK adds ~40 ms to small replies (ACKs)
        # while the telemetry stream keeps bytes in flight.
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        conn.settimeout(self._TICK_S)
        framer = FrameFramer()
        next_status = time.monotonic()
        next_odom = time.monotonic()
        try:
            while not self._stop.is_set():
                now = time.monotonic()
                hz = self._cfg[_STATUS_KEY]
                if hz > 0 and now >= next_status:
                    self._emit(conn, codec.MsgId.STATUS, self._status_body())
                    next_status += 1.0 / hz
                hz = self._cfg[_ODOM_KEY]
                if hz > 0 and now >= next_odom:
                    self._emit(conn, codec.MsgId.ODOM, self._odom_body())
                    next_odom += 1.0 / hz
                try:
                    data = conn.recv(4096)
                except TimeoutError:
                    continue
                except OSError:
                    return  # link closed by the bridge (normal teardown)
                if not data:
                    return
                for frame in framer.feed(data, time.monotonic()):
                    self._handle(conn, frame)
        finally:
            conn.close()

    def _status_body(self) -> bytes:
        self._packets += 1
        return codec.status_encode(
            codec.StatusFields(
                mode=self._mode,
                flags=0,
                cmd_age_ms=0xFFFF,
                v_cmd=0.0,
                w_cmd=0.0,
                v_meas=0.0,
                w_meas=0.0,
                uptime_ms=int((time.monotonic() - self._t0) * 1000) & 0xFFFFFFFF,
                packet_number=self._packets % 0xFFFF,
                resync_count=0,
            )
        )

    def _odom_body(self) -> bytes:
        return codec.odom_encode(
            codec.OdomFields(
                x=0.0,
                y=0.0,
                theta=0.0,
                v=0.0,
                w=0.0,
                enc_l=0,
                enc_r=0,
                t_ms=int((time.monotonic() - self._t0) * 1000) & 0xFFFFFFFF,
            )
        )

    def _emit(self, conn: socket.socket, msg_id: int, body: bytes = b"") -> None:
        conn.sendall(codec.frame_encode(int(msg_id), 0, body))

    def _ack(self, conn: socket.socket, ref_id: int, ref_seq: int) -> None:
        self._emit(
            conn,
            codec.MsgId.ACK,
            codec.ack_encode(codec.AckFields(ref_id=ref_id, ref_seq=ref_seq)),
        )

    def _handle(self, conn: socket.socket, frame) -> None:
        msg_id = int(frame.msg_id)
        if msg_id == int(codec.MsgId.HELLO):
            hello = codec.hello_decode(frame.body)
            self._emit(
                conn,
                codec.MsgId.HELLO_ACK,
                codec.hello_ack_encode(
                    codec.HelloAckFields(
                        major=hello.major,
                        minor=hello.minor,
                        fw_maj=0,
                        fw_min=0,
                        fw_patch=0,
                        board_id=0x51C7_0001,  # frozen sim identity constant
                        caps=0x0007,
                        max_sample_hz=100,
                        git_hash="pysim000",
                        build_date=20260101,
                    )
                ),
            )
        elif msg_id == int(codec.MsgId.PING):
            # Amended §3.4 (ADR-0041): PING is answered by PONG only,
            # never ACK — byte-identical to the C sim's session core.
            self._emit(
                conn,
                codec.MsgId.PONG,
                codec.pong_encode(
                    codec.PongFields(t_ms=codec.ping_decode(frame.body).t_ms)
                ),
            )
        elif msg_id == int(codec.MsgId.CFG_GET):
            key = codec.cfg_get_decode(frame.body).key
            value = self._cfg.get(key, 0.0)
            self._emit(
                conn,
                codec.MsgId.CFG_SNAPSHOT,
                codec.cfg_snapshot_encode(
                    codec.CfgSnapshotFields(key=key, value=value)
                ),
            )
            self._ack(conn, msg_id, frame.seq)
        elif msg_id == int(codec.MsgId.CFG_SET):
            fields = codec.cfg_set_decode(frame.body)
            self._cfg[int(fields.key)] = float(fields.value)
            self._ack(conn, msg_id, frame.seq)
        elif msg_id in (
            int(codec.MsgId.CMD_VEL),
            int(codec.MsgId.SET_MODE),
            int(codec.MsgId.CFG_SAVE),
        ):
            if msg_id == int(codec.MsgId.SET_MODE):
                self._mode = codec.set_mode_decode(frame.body).mode
            self._ack(conn, msg_id, frame.seq)
        # Anything else: telemetry-direction or unknown — ignored (the
        # measurement never sends it; the C sim NACKs unknown ids).


# -- real-stack backend (committed C sim, as CI runs it) -----------------------


class _SimBinary:
    """The committed ``arlobot_sim`` process (the MCU twin, S1)."""

    def __init__(self, binary: pathlib.Path) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="arlo-lat-")
        self._listener = socket.socket()
        self._listener.bind(("127.0.0.1", 0))
        self.port = int(self._listener.getsockname()[1])
        self._listener.close()
        self._proc = subprocess.Popen(
            [
                str(binary),
                "--tcp",
                f"127.0.0.1:{self.port}",
                "--nvm-file",
                str(pathlib.Path(self._tmp.name) / "nvm.bin"),
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        deadline = time.monotonic() + 5.0
        while True:
            try:
                probe = socket.create_connection(("127.0.0.1", self.port), timeout=0.2)
                probe.close()
                return
            except OSError:
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.02)

    def stop(self) -> None:
        self._proc.terminate()
        self._proc.wait(timeout=5)
        self._tmp.cleanup()


# -- instrumentation -----------------------------------------------------------


class _AckRecorder:
    """Transport wrapper timestamping control traffic on the link.

    Records every ``CMD_VEL`` write and its control response (ACK or
    NACK — either proves the control path was served) with monotonic
    timestamps, so the bridge's own control-response latencies can be
    paired afterwards — the R9 tail check (control/ACK outranks the
    telemetry relay, supervisor loop order control → telemetry → relay).
    """

    def __init__(self, inner: TcpTransport) -> None:
        self._inner = inner
        self._w_framer = FrameFramer()
        self._r_framer = FrameFramer()
        self.cmd_sent: dict[tuple[int, int], float] = {}
        self.cmd_resp_ms: list[float] = []
        self._responded: set[tuple[int, int]] = set()

    def read(self, timeout: float) -> bytes:
        data = self._inner.read(timeout)
        if data:
            for frame in self._r_framer.feed(data, time.monotonic()):
                ref: tuple[int, int] | None = None
                if frame.msg_id == int(codec.MsgId.ACK):
                    ack = codec.ack_decode(frame.body)
                    ref = (int(ack.ref_id), int(ack.ref_seq))
                elif frame.msg_id == int(codec.MsgId.NACK):
                    nack = codec.nack_decode(frame.body)
                    ref = (int(nack.ref_id), int(nack.ref_seq))
                if (
                    ref is not None
                    and ref in self.cmd_sent
                    and ref not in self._responded
                ):
                    self._responded.add(ref)
                    self.cmd_resp_ms.append(
                        (time.monotonic() - self.cmd_sent[ref]) * 1000.0
                    )
        return data

    def write(self, data: bytes) -> None:
        for frame in self._w_framer.feed(bytes(data), time.monotonic()):
            if frame.msg_id == int(codec.MsgId.CMD_VEL):
                self.cmd_sent[(int(frame.msg_id), int(frame.seq))] = time.monotonic()
        self._inner.write(data)

    def close(self) -> None:
        self._inner.close()


class _DrainClient:
    """A background relay console client that reads and discards the
    mirrored telemetry (one of the contract's concurrent consoles)."""

    def __init__(self, port: int) -> None:
        self._sock = socket.create_connection(("127.0.0.1", port), timeout=2.0)
        self._sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self._stop = threading.Event()
        self.bytes_read = 0
        self._thread = threading.Thread(target=self._drain, daemon=True)
        self._thread.start()

    def _drain(self) -> None:
        while not self._stop.is_set():
            try:
                data = self._sock.recv(65536)
            except OSError:
                return
            if not data:
                return
            self.bytes_read += len(data)

    def stop(self) -> None:
        self._stop.set()
        self._thread.join(timeout=2.0)
        self._sock.close()


class _Probe:
    """The measuring console client: a relay socket sending the probe
    command (``CFG_GET`` — a config read that gets an ACK, the same
    exchange the CLI performs through ``--via-bridge``) and timing the
    reply round trip. Session-blind like any console: its own seq space,
    matched ACKs by (ref_id, ref_seq)."""

    def __init__(self, relay_port: int) -> None:
        self.sock = socket.create_connection(("127.0.0.1", relay_port), timeout=2.0)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock.setblocking(False)
        self._framer = FrameFramer()
        self._seq = 0
        self.pending: tuple[int, float] | None = None
        self._expect_ref = int(codec.MsgId.CFG_GET)
        self.rtts_ms: list[float] = []
        self.misses = 0
        self.telem_frames = 0

    def _next_seq(self) -> int:
        self._seq = (self._seq + 1) & 0xFF
        return self._seq

    def send_cfg_get(self, key: int) -> None:
        assert self.pending is None
        seq = self._next_seq()
        frame = codec.frame_encode(
            int(codec.MsgId.CFG_GET),
            seq,
            codec.cfg_get_encode(codec.CfgGetFields(key=key)),
        )
        self.sock.sendall(frame)
        self.pending = (seq, time.monotonic())
        self._expect_ref = int(codec.MsgId.CFG_GET)

    def send_cfg_set(self, key: int, value: float) -> None:
        seq = self._next_seq()
        frame = codec.frame_encode(
            int(codec.MsgId.CFG_SET),
            seq,
            codec.cfg_set_encode(codec.CfgSetFields(key=key, value=value)),
        )
        self.sock.sendall(frame)
        self.pending = (seq, time.monotonic())
        self._expect_ref = int(codec.MsgId.CFG_SET)

    def send_set_mode(self, mode: int) -> None:
        seq = self._next_seq()
        frame = codec.frame_encode(
            int(codec.MsgId.SET_MODE),
            seq,
            codec.set_mode_encode(codec.SetModeFields(mode=int(mode))),
        )
        self.sock.sendall(frame)
        self.pending = (seq, time.monotonic())
        self._expect_ref = int(codec.MsgId.SET_MODE)

    def pump(self) -> None:
        """Drain the socket; complete any pending sample on its ACK."""
        try:
            data = self.sock.recv(65536)
        except BlockingIOError:
            return
        if not data:
            raise RuntimeError("relay closed the probe socket")
        for frame in self._framer.feed(data, time.monotonic()):
            if frame.msg_id in (int(codec.MsgId.STATUS), int(codec.MsgId.ODOM)):
                self.telem_frames += 1
            if self.pending is None or frame.msg_id != int(codec.MsgId.ACK):
                continue
            ref = codec.ack_decode(frame.body)
            seq, t0 = self.pending
            if int(ref.ref_id) == self._expect_ref and int(ref.ref_seq) == seq:
                self.rtts_ms.append((time.monotonic() - t0) * 1000.0)
                self.pending = None

    def await_ack(self, timeout: float, sup: BridgeSupervisor) -> None:
        """Blocking-ish wait for the pending ACK (bridge keeps stepping)."""
        deadline = time.monotonic() + timeout
        while self.pending is not None and time.monotonic() < deadline:
            sup.step()
            self.pump()
        if self.pending is not None:
            raise RuntimeError("probe command was not ACKed within its budget")

    def close(self) -> None:
        self.sock.close()


# -- measurement driver ---------------------------------------------------------


@dataclass
class RunResult:
    backend: str
    load: dict
    rtt: LatencyStats | None = None
    cmd_vel_ack: LatencyStats | None = None
    telemetry_hz: dict[str, float] = field(default_factory=dict)
    bar_met: bool = False
    r9_held: bool = False
    probe_misses: int = 0


def run(args: argparse.Namespace) -> RunResult:
    relay = RelayServer("127.0.0.1", 0)
    sim_backend: _PySim | _SimBinary | None = None
    recorder: _AckRecorder | None = None

    def link_factory() -> _AckRecorder:
        nonlocal recorder
        assert recorder is None, "link_factory re-entered (unexpected here)"
        assert sim_backend is not None
        inner = TcpTransport.connect("127.0.0.1", sim_backend.port)
        recorder = _AckRecorder(inner)
        return recorder

    try:
        if args.backend == "py-sim":
            sim_backend = _PySim(status_hz=5.0, odom_hz=0.0)
            sim_backend.start()
        else:
            sim_backend = _SimBinary(args.sim_binary)

        sup = BridgeSupervisor(link_factory, relay=relay, poll_timeout=0.02)
        sup.connect_once()
        assert sup.state is LinkState.LINK_UP

        # Register the concurrent consoles before the load starts.
        drains = [_DrainClient(relay.port) for _ in range(args.console_clients)]
        probe = _Probe(relay.port)
        # Let the relay accept the probe socket (accept happens in service()).
        deadline = time.monotonic() + 2.0
        while relay.client_count < args.console_clients + 1:
            if time.monotonic() > deadline:
                raise RuntimeError("relay did not accept all console clients")
            sup.step()
            time.sleep(0.005)

        # Drive the link to the contract rates via live CFG_SET through
        # the relay (session-blind path; never CFG_SAVE). The C sim
        # clamps ODOM to its 50 Hz tick and keeps STATUS at its fixed
        # 5 Hz divider — the documented fidelity ceiling of that backend.
        probe.send_cfg_set(_STATUS_KEY, args.status_hz)
        probe.await_ack(2.0, sup)
        probe.send_cfg_set(_ODOM_KEY, args.odom_hz)
        probe.await_ack(2.0, sup)
        # Put the board in PID mode so the cmd_vel stream is accepted
        # (the production ROS stack drives in PID; IDLE would NACK the
        # stream at the mode gate and measure the wrong path).
        probe.send_set_mode(int(codec.Mode.PID))
        probe.await_ack(2.0, sup)

        interval = 1.0 / args.sample_hz
        next_sample = time.monotonic() + interval
        cmd_period = 1.0 / args.cmd_vel_hz
        next_cmd = time.monotonic() + cmd_period
        t_load_start = time.monotonic()
        while len(probe.rtts_ms) < args.samples:
            now = time.monotonic()
            if now - t_load_start > args.max_duration:
                raise RuntimeError(
                    f"only {len(probe.rtts_ms)}/{args.samples} samples in "
                    f"{args.max_duration}s"
                )
            if now >= next_cmd:
                sup.submit_cmd_vel(0.1, 0.05)
                next_cmd += cmd_period
            if probe.pending is None and now >= next_sample:
                probe.send_cfg_get(_STATUS_KEY)
                next_sample = now + interval
            if probe.pending is not None and now - probe.pending[1] > 1.0:
                probe.misses += 1
                probe.pending = None
                next_sample = time.monotonic() + interval
            sup.step()
            probe.pump()
        load_seconds = time.monotonic() - t_load_start

        result = RunResult(
            backend=args.backend,
            load={
                "status_hz_requested": args.status_hz,
                "odom_hz_requested": args.odom_hz,
                "cmd_vel_hz": args.cmd_vel_hz,
                "console_clients": args.console_clients,
                "load_seconds": round(load_seconds, 2),
            },
            probe_misses=probe.misses,
        )
        result.rtt = LatencyStats.of(probe.rtts_ms)
        result.cmd_vel_ack = LatencyStats.of(recorder.cmd_resp_ms)
        result.telemetry_hz = {
            "observed_on_probe_socket": round(probe.telem_frames / load_seconds, 1)
        }
        result.bar_met = result.rtt.p95 <= BAR_P95_MS and result.rtt.p99 <= BAR_P99_MS
        result.r9_held = result.cmd_vel_ack.max <= ACK_BUDGET_MS
        for d in drains:
            d.stop()
        probe.close()
        sup.shutdown()
        return result
    finally:
        relay.close()
        if sim_backend is not None:
            sim_backend.stop()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="measure_relay_latency",
        description="Measure --via-bridge relay round-trip latency under "
        "representative bridge load (§9 D2 measurement contract).",
    )
    parser.add_argument(
        "--backend",
        choices=("py-sim", "sim-binary"),
        default="py-sim",
        help="py-sim: exact contract load (STATUS 50 Hz, ODOM 100 Hz); "
        "sim-binary: committed C sim (STATUS 5 Hz fixed, ODOM clamped to "
        "the 50 Hz tick) — the real stack as CI runs it",
    )
    parser.add_argument(
        "--sim-binary",
        type=pathlib.Path,
        default=DEFAULT_SIM,
        help=f"path to arlobot_sim (default {DEFAULT_SIM})",
    )
    parser.add_argument(
        "--samples", type=int, default=200, help="round-trip samples (≥100)"
    )
    parser.add_argument("--sample-hz", type=float, default=40.0, help="probe rate")
    parser.add_argument("--status-hz", type=float, default=STATUS_CAP_HZ)
    parser.add_argument("--odom-hz", type=float, default=ODOM_CAP_HZ)
    parser.add_argument("--cmd-vel-hz", type=float, default=CMD_VEL_HZ)
    parser.add_argument("--console-clients", type=int, default=CONSOLE_CLIENTS)
    parser.add_argument("--max-duration", type=float, default=60.0)
    parser.add_argument(
        "--json", type=pathlib.Path, help="also write results JSON here"
    )
    args = parser.parse_args(argv)

    if args.samples < 100:
        parser.error("--samples must be ≥ 100 (measurement contract)")
    if args.backend == "sim-binary" and not args.sim_binary.exists():
        parser.error(f"sim binary not found: {args.sim_binary} (build it first)")

    result = run(args)

    print(f"backend: {result.backend}")
    print(f"load: {json.dumps(result.load)}")
    print(f"telemetry: {json.dumps(result.telemetry_hz)}")
    print(f"CLI request→ACK round trip through relay: {result.rtt}")
    print(f"bridge cmd_vel control-response latency (R9): {result.cmd_vel_ack}")
    if result.probe_misses:
        print(f"probe misses (no ACK in 1 s): {result.probe_misses}")
    print(
        f"bar (p95 ≤ {BAR_P95_MS:.0f} ms, p99 ≤ {BAR_P99_MS:.0f} ms): "
        f"{'MET' if result.bar_met else 'MISSED'}"
    )
    print(
        f"R9 (control/ACK within {ACK_BUDGET_MS:.0f} ms at the tail): "
        f"{'HELD' if result.r9_held else 'VIOLATED'}"
    )
    if args.json:
        payload = {
            "backend": result.backend,
            "load": result.load,
            "rtt": result.rtt.as_dict(),
            "cmd_vel_resp_ms": result.cmd_vel_ack.as_dict(),
            "telemetry": result.telemetry_hz,
            "probe_misses": result.probe_misses,
            "bar_met": result.bar_met,
            "r9_held": result.r9_held,
        }
        args.json.write_text(json.dumps(payload, indent=2) + "\n")
        print(f"wrote {args.json}")
    return 0 if (result.bar_met and result.r9_held) else 1


if __name__ == "__main__":
    sys.exit(main())
