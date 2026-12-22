#!/usr/bin/env python3
"""sim_smoke.py — arlobot_sim loopback smoke test (bead arlobot-v71.1.1, S1-i).

CTest-registered smoke test: launches the built arlobot_sim on a loopback
port, sends framed HELLO and PING over a raw socket, and asserts the
replies are well-formed HELLO_ACK / PONG frames (CRC valid — frame_decode
verifies it). Also asserts the CLI contract: missing --tcp / --nvm-file,
unparseable port/host, and unknown args exit nonzero with a clear message,
plus the nvram §9 file policy at the binary level (T15: missing file ->
created 0x00-filled; wrong size -> refuse start, file untouched). Also
drives the S1-iii tick driver over the wire: 5 Hz STATUS stream, the S2
RAW watchdog, the CMD_VEL timeout ramp through the real limiter, and the
S5 WDT expiry (injected hang -> FAULT(wdt_reset) -> boot-state reconnect).

Usage: python sim_smoke.py /path/to/arlobot_sim
Exit 0 on success, 1 on any failure (each failure prints a line).

Reuses the generated Python codec (host/src/arlobot/gen/codec.py) for
COBS + CRC-16 framing — no hand-rolled framing here.
"""

import os
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from arlobot.gen import codec

PROTOCOL_MAJOR = 0  # v0.x line: the sim's firmware major is 0 (§2)
SIM_BOARD_ID = 0x51C70001  # frozen sim constant (protocol §2, C1)
CONNECT_TIMEOUT_S = 10.0
RECV_TIMEOUT_S = 5.0

failures: list[str] = []


def fail(msg: str) -> None:
    failures.append(msg)


def check_cli(binary: str, args: list[str], expect_substrings: list[str]) -> None:
    """Run the binary with bad args; require nonzero exit + clear message."""
    label = " ".join(args) if args else "(no args)"
    proc = subprocess.run(
        [binary, *args], capture_output=True, text=True, timeout=10, check=False
    )
    if proc.returncode == 0:
        fail(f"CLI case [{label}]: expected nonzero exit, got 0")
        return
    blob = (proc.stderr + proc.stdout).lower()
    for needle in expect_substrings:
        if needle.lower() not in blob:
            fail(f"CLI case [{label}]: stderr lacks {needle!r}: {proc.stderr.strip()!r}")


def read_frame(sock: socket.socket, buf: bytearray) -> codec.Frame:
    """Read one 0x00-delimited frame from the socket and decode it."""
    while True:
        idx = buf.find(codec.FRAME_DELIMITER)
        if idx >= 0:
            segment = bytes(buf[: idx + 1])
            del buf[: idx + 1]
            return codec.frame_decode(segment)
        chunk = sock.recv(4096)
        if not chunk:
            raise RuntimeError("sim closed the connection before a full frame arrived")
        buf.extend(chunk)


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def check_nvm_policy(binary: str, tmp: str) -> None:
    """nvram §9 file policy at the binary level (T15, bead arlobot-v71.1.2)."""
    # Wrong-size file -> refuse start, nonzero exit, file untouched.
    bad = str(Path(tmp) / "bad.bin")
    Path(bad).write_bytes(b"\xA5" * 1000)
    proc = subprocess.run(
        [binary, "--tcp", f"127.0.0.1:{free_port()}", "--nvm-file", bad],
        capture_output=True, text=True, timeout=10,
    )
    if proc.returncode == 0:
        fail("nvm wrong-size: sim started despite a 1000 B backing file")
    if "2048" not in proc.stderr:
        fail(f"nvm wrong-size: stderr lacks size error: {proc.stderr.strip()!r}")
    if Path(bad).read_bytes() != b"\xA5" * 1000:
        fail("nvm wrong-size: backing file was modified (must never truncate/recreate)")

    # Missing file -> created 0x00-filled 2048 B before the loop starts.
    fresh = str(Path(tmp) / "fresh.bin")
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{free_port()}", "--nvm-file", fresh],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    try:
        deadline = time.monotonic() + 5.0
        while not Path(fresh).exists() and time.monotonic() < deadline:
            if proc.poll() is not None:
                fail(f"nvm create: sim exited early with code {proc.returncode}")
            time.sleep(0.05)
        if not Path(fresh).exists():
            fail("nvm create: backing file was not created")
    finally:
        proc.terminate()
        proc.wait(timeout=5)
    data = Path(fresh).read_bytes()
    if len(data) != 2048 or any(data):
        fail(f"nvm create: file is {len(data)} B, "
             f"{'nonzero' if any(data) else 'ok'} (expected 2048 B of 0x00)")


def smoke_session(binary: str, nvm_path: str) -> None:
    """Launch the sim, run the HELLO -> HELLO_ACK and PING -> PONG round trip."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        deadline = time.monotonic() + CONNECT_TIMEOUT_S
        sock: socket.socket | None = None
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                raise RuntimeError(f"sim exited early with code {proc.returncode}")
            try:
                sock = socket.create_connection(("127.0.0.1", port), timeout=RECV_TIMEOUT_S)
                break
            except OSError:
                time.sleep(0.05)
        if sock is None:
            raise RuntimeError("timed out connecting to the sim listener")
        sock.settimeout(RECV_TIMEOUT_S)
        try:
            buf = bytearray()

            # HELLO -> HELLO_ACK (§2/§4).
            hello = codec.hello_encode(
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-test!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            ack = read_frame(sock, buf)
            if ack.msg_id != int(codec.MsgId.HELLO_ACK):
                fail(f"expected HELLO_ACK (0x02), got msg_id 0x{ack.msg_id:02x}")
            else:
                f = codec.hello_ack_decode(ack.body)
                if f.major != PROTOCOL_MAJOR or f.minor != 0:
                    fail(f"HELLO_ACK did not echo host version: {f.major}.{f.minor}")
                if f.board_id != SIM_BOARD_ID:
                    fail(f"HELLO_ACK board_id 0x{f.board_id:08X}, expected 0x{SIM_BOARD_ID:08X}")
                if not f.caps & int(codec.CapBit.SIM):
                    fail(f"HELLO_ACK caps lacks SIM: 0x{f.caps:04x}")

            # PING -> PONG with t_ms echo (§4; PONG is never ACKed, §3.4).
            t_ms = 0xDEADBEEF
            sock.sendall(
                codec.frame_encode(
                    int(codec.MsgId.PING), 2, codec.ping_encode(codec.PingFields(t_ms=t_ms))
                )
            )
            pong = read_frame(sock, buf)
            if pong.msg_id != int(codec.MsgId.PONG):
                fail(f"expected PONG (0x04), got msg_id 0x{pong.msg_id:02x}")
            elif codec.pong_decode(pong.body).t_ms != t_ms:
                fail(f"PONG did not echo t_ms: 0x{codec.pong_decode(pong.body).t_ms:08X}")
        finally:
            sock.close()
    finally:
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)


def next_status(sock: socket.socket, buf: bytearray, deadline_s: float) -> "codec.StatusFields | None":
    """Read frames until STATUS arrives (skipping ACKs etc.) or the deadline."""
    end = time.monotonic() + deadline_s
    while time.monotonic() < end:
        sock.settimeout(max(0.05, end - time.monotonic()))
        try:
            fr = read_frame(sock, buf)
        except (TimeoutError, OSError):
            return None
        if fr.msg_id == int(codec.MsgId.STATUS):
            return codec.status_decode(fr.body)
    return None


def smoke_control(binary: str, nvm_path: str) -> None:
    """Tick-driver observability (bead arlobot-v71.1.3, S1-iii): 5 Hz STATUS
    stream, S2 RAW watchdog over the wire, and the CMD_VEL timeout ramping
    through the real accel limiter to IDLE."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    seq = 10

    def send(msg_id: int, body: bytes) -> None:
        nonlocal seq
        sock.sendall(codec.frame_encode(msg_id, seq, body))
        seq += 1

    try:
        deadline = time.monotonic() + CONNECT_TIMEOUT_S
        sock: socket.socket | None = None
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                raise RuntimeError(f"sim exited early with code {proc.returncode}")
            try:
                sock = socket.create_connection(("127.0.0.1", port), timeout=RECV_TIMEOUT_S)
                break
            except OSError:
                time.sleep(0.05)
        if sock is None:
            raise RuntimeError("timed out connecting to the sim listener")
        sock.settimeout(RECV_TIMEOUT_S)
        try:
            buf = bytearray()
            hello = codec.hello_encode(
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-ctrl!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("ctrl: expected HELLO_ACK")
                return

            # 1. STATUS telemetry at ~5 Hz while READY (5 frames < 2 s).
            t0 = time.monotonic()
            pkt: int | None = None
            for i in range(5):
                st = next_status(sock, buf, 2.0)
                if st is None:
                    fail(f"ctrl: STATUS frame {i + 1} did not arrive")
                    break
                if pkt is not None and st.packet_number != pkt + 1:
                    fail(f"ctrl: STATUS packet_number {st.packet_number} after {pkt}")
                pkt = st.packet_number
            if time.monotonic() - t0 > 2.5:
                fail("ctrl: STATUS stream slower than ~2.5 Hz")

            # 2. S2 — RAW watchdog: enter RAW (relay on) while keeping the
            # 200 ms watchdog fed (its window equals the 200 ms STATUS
            # period, so a single-shot entry can expire before the first
            # STATUS is emitted), then go silent; the watchdog must zero
            # motors + drop to IDLE.
            send(int(codec.MsgId.SET_MODE), codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.RAW))))
            raw = None
            end = time.monotonic() + 1.0
            last_feed = 0.0
            while time.monotonic() < end and raw is None:
                now = time.monotonic()
                if now - last_feed > 0.05:
                    send(int(codec.MsgId.RAW_MOTOR),
                         codec.raw_motor_encode(codec.RawMotorFields(pwm_l_us=100, pwm_r_us=100)))
                    last_feed = now
                st = next_status(sock, buf, 0.1)
                if st is not None and st.mode == int(codec.Mode.RAW) and st.flags & 0x0010:
                    raw = st
            if raw is None:
                fail("ctrl: RAW entry not observed (mode/relay)")
            idle = None
            end = time.monotonic() + 1.5
            while time.monotonic() < end:
                st = next_status(sock, buf, 0.5)
                if st is not None and st.mode == int(codec.Mode.IDLE) and not st.flags & 0x0010:
                    idle = st
                    break
            if idle is None:
                fail("ctrl: S2 RAW watchdog did not drop to IDLE with relay off")

            # 3. CMD_VEL timeout ramps through the real limiter (E3c/E4
            # seam): PID entry, one CMD_VEL, then silence for > 2 s.
            send(int(codec.MsgId.SET_MODE), codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            st = next_status(sock, buf, 2.0)
            if st is None or st.mode != int(codec.Mode.PID) or not st.flags & 0x0020:
                fail(f"ctrl: PID entry not observed (mode/pid_enabled): {st}")
            send(int(codec.MsgId.CMD_VEL), codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=0.3, w_rad_s=0.0)))
            ramped = None
            end = time.monotonic() + 1.0
            while time.monotonic() < end and ramped is None:
                st = next_status(sock, buf, 0.5)
                if st is not None and st.v_cmd > 0.2:
                    ramped = st
            if ramped is None:
                fail("ctrl: v_cmd never ramped up after CMD_VEL")
            saw_timeout = False
            done = None
            end = time.monotonic() + 4.0
            while time.monotonic() < end:
                st = next_status(sock, buf, 1.0)
                if st is None:
                    break
                if st.flags & 0x0002:
                    saw_timeout = True
                if st.mode == int(codec.Mode.IDLE) and st.v_cmd == 0.0 and saw_timeout:
                    done = st
                    break
            if not saw_timeout:
                fail("ctrl: cmd_timeout STATUS bit never set during ramp")
            if done is None:
                fail("ctrl: timeout ramp did not end in IDLE with v_cmd == 0")
        finally:
            sock.close()
    finally:
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)


def smoke_wdt_reset(binary: str, nvm_path: str) -> None:
    """S5 — WDT expiry over the wire (bead arlobot-v71.1.3, safety-v0 §9):
    the ARLO_SIM_STALL_AFTER_MS hook hangs the superloop for 3x the WDT
    window; the sim must report FAULT(wdt_reset), sever the link, and keep
    running in the boot-table state (IDLE, session UNSYNC) for a fresh
    HELLO — the "rebooted" sim, not a dead process."""
    port = free_port()
    env = dict(os.environ, ARLO_SIM_STALL_AFTER_MS="400")
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env,
    )
    try:
        deadline = time.monotonic() + CONNECT_TIMEOUT_S
        sock: socket.socket | None = None
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                raise RuntimeError(f"sim exited early with code {proc.returncode}")
            try:
                sock = socket.create_connection(("127.0.0.1", port), timeout=RECV_TIMEOUT_S)
                break
            except OSError:
                time.sleep(0.05)
        if sock is None:
            raise RuntimeError("timed out connecting to the sim listener")
        sock.settimeout(RECV_TIMEOUT_S)
        try:
            buf = bytearray()
            hello = codec.hello_encode(
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-s5!!!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("wdt: expected HELLO_ACK")
                return

            # The hang fires ~400 ms after connect: expect a FAULT frame
            # with wdt_reset (taxonomy code 2 -> mask 0x0004) active+latched.
            fault = None
            end = time.monotonic() + 5.0
            while time.monotonic() < end and fault is None:
                fr = read_frame(sock, buf)
                if fr.msg_id == int(codec.MsgId.FAULT):
                    fault = codec.fault_decode(fr.body)
            if fault is None:
                fail("wdt: no FAULT frame after the injected superloop hang")
            elif not (fault.active_mask & 0x0004 and fault.latched_mask & 0x0004):
                fail(f"wdt: FAULT masks {fault.active_mask:#06x}/{fault.latched_mask:#06x} "
                     "lack wdt_reset (0x0004)")

            # A reset severs the link: the sim must close the socket...
            try:
                if sock.recv(4096):
                    fail("wdt: sim kept the link open after the reset")
            except OSError:
                pass  # a reset RST counts as severing the link too

            # ...and stay up as the "rebooted" sim (boot table, safety §3).
            if proc.poll() is not None:
                fail(f"wdt: sim exited after the reset (code {proc.returncode}) — "
                     "the rebooted sim must keep listening")
                return

            # Reconnect: boot state means UNSYNC (HELLO required), IDLE mode.
            sock.close()
            sock = socket.create_connection(("127.0.0.1", port), timeout=RECV_TIMEOUT_S)
            sock.settimeout(RECV_TIMEOUT_S)
            buf = bytearray()
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 2, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("wdt: no HELLO_ACK after reconnect (boot-state session)")
                return
            st = next_status(sock, buf, 2.0)
            if st is None or st.mode != int(codec.Mode.IDLE):
                fail(f"wdt: post-reset boot state is not IDLE: {st}")
        finally:
            sock.close()
    finally:
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} /path/to/arlobot_sim", file=sys.stderr)
        return 2
    binary = str(Path(sys.argv[1]).resolve())

    # CLI contract: every bad invocation exits nonzero with a clear message.
    check_cli(binary, [], ["--tcp"])
    check_cli(binary, ["--tcp", "127.0.0.1:12345"], ["--nvm-file"])
    check_cli(binary, ["--nvm-file", "/tmp/x.bin"], ["--tcp"])
    check_cli(binary, ["--tcp", "127.0.0.1:notaport", "--nvm-file", "/tmp/x.bin"], ["port"])
    check_cli(binary, ["--tcp", "127.0.0.1:0", "--nvm-file", "/tmp/x.bin"], ["port"])
    check_cli(binary, ["--tcp", "127.0.0.1:65536", "--nvm-file", "/tmp/x.bin"], ["port"])
    check_cli(binary, ["--tcp", "999.1.1.1:1234", "--nvm-file", "/tmp/x.bin"], ["--tcp"])
    check_cli(binary, ["--tcp", "127.0.0.1", "--nvm-file", "/tmp/x.bin"], ["port"])
    check_cli(binary, ["--bogus"], ["unknown"])
    check_cli(binary, ["--tcp", "127.0.0.1:12345", "--tcp", "127.0.0.1:12346"], ["--tcp"])

    with tempfile.TemporaryDirectory() as tmp:
        check_nvm_policy(binary, tmp)
        smoke_session(binary, str(Path(tmp) / "nvm.bin"))
        smoke_control(binary, str(Path(tmp) / "nvm2.bin"))
        smoke_wdt_reset(binary, str(Path(tmp) / "nvm3.bin"))

    if failures:
        for line in failures:
            print(f"FAIL: {line}", file=sys.stderr)
        return 1
    print("sim_smoke: PASS (CLI contract + HELLO/PING round trip over loopback)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
