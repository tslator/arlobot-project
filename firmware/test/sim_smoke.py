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
RAW watchdog (RAW_MOTOR half in smoke_control, PING half in
smoke_ping_watchdog: PING-only liveness holds RAW, PING absence trips,
malformed PING never feeds; the RAW_MOTOR clamp liveness in
smoke_raw_clamp_liveness: out-of-range RAW_MOTOR frames feed the
watchdog end-to-end, cessation trips, malformed RAW_MOTOR never feeds;
smoke_ping_liveness_e2e: the client-blind PING liveness policy
(bead arlobot-hyy.6, ADR-0041) — expiry window after the last valid
PING, malformed-PING flood never refreshes, post-expiry PINGs never
revive, repeated-HELLO handover forces IDLE regardless),
the CMD_VEL timeout ramp through the real
limiter, and the
S5 WDT expiry (injected hang -> FAULT(wdt_reset) -> boot-state reconnect).
Also drives the S14 config surface (bead arlobot-x85.6.2, E5-ii): CFG_SET
ACK/NACK (bounds, unknown key, telem rate cap), CFG_GET echo + full
snapshot, and CFG_CLEAR defaults. Also drives the N2 config-persistence
surface (bead arlobot-dvz.2): the CFG_SAVE/CFG_LOAD magic gate, CFG_SET +
CFG_SAVE persisting across a sim restart on the same nvm file, and the
T12 CFG_LOAD matrix (VALID reload / FACTORY defaults / INVALID
NACK(NVM_ERROR) untouched-RAM). Also drives the S1-iv-a plant end-to-end
(bead arlobot-v71.1.4.1): CMD_VEL in PID mode moves the ENCODERS/ODOM
counts in the commanded direction at a plausible rate over loopback. Also
drives the E6-ii FAULT surface (bead arlobot-x85.7.2): the FAULT_GET round
trip (answered by a FAULT frame, never ACKed) and the S5 boot latch's
STATUS bit9 + NACK(FW_FAULT) mode-entry block. Also drives the E6-iii
loop-timing injections (bead arlobot-x85.7.3.1) against the arlobot_sim_fi
twin: S3 a near-miss-band loop block (counter up, no fault, no push) and
S4 sustained loop starvation (loop_overrun latch -> forced IDLE +
NACK(FW_FAULT) + exactly one active FAULT push), S17 worst-case commit
timing (injected 20 ms/row write latency -> CAL_WRITE_TABLE ACKs within
500 ms with no loop_overrun, near-miss only; the RESET-mid-commit
clause is deferred to arlobot-5l1 under the safety-v0 C21 deferral
contract). Also drives the E6-iii-b
encoder/boot/wire safety cases (bead arlobot-x85.7.3.2): S9 a substituted
encoder spike (counter up, motion unaffected, no fault), S10 a sustained
implausible encoder run (encoder_implausible latch -> forced IDLE +
NACK(FW_FAULT) + exactly one active FAULT push), S6 the boot hard_fault
marker (connect-pushed FAULT frame + STATUS bit9 + mode-entry block), and
S11 the CMD_VEL NaN/inf guard (NACK(BAD_PAYLOAD) each, cmd_age_ms keeps
growing, the 2 s command watchdog still fires). Also pins the Z1 M1
vertical slice (bead arlobot-jk6.1) twice: smoke_estop_slice runs the
frozen acceptance sequence over the raw wire (HELLO -> STATUS stream ->
SET_MODE(PID) -> CMD_VEL -> ESTOP -> ESTOP_CLEAR, incl. the latch's
NACK(ESTOP_ACTIVE) mode-entry block and the wrong-magic reject), and
smoke_cli_slice drives the committed `arlo` CLI as a subprocess through
the same sequence (hello -> status -> mode pid -> cmd -> estop ->
estop-clear), proving codec + core + sim + CLI end-to-end.

Usage: python sim_smoke.py /path/to/arlobot_sim
Exit 0 on success, 1 on any failure (each failure prints a line).

Reuses the generated Python codec (host/src/arlobot/gen/codec.py) for
COBS + CRC-16 framing — no hand-rolled framing here.
"""

import os
import shutil
import socket
import struct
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


def read_frame(sock: socket.socket, buf: bytearray, resync: bool = False) -> codec.Frame:
    """Read one 0x00-delimited frame from the socket and decode it.

    With resync=True, segments that fail to decode are discarded instead
    of raising — the protocol §1.3 framer resync rule, exercised after a
    sanctioned TX drop can leave a partial frame on the wire."""
    while True:
        idx = buf.find(codec.FRAME_DELIMITER)
        if idx >= 0:
            segment = bytes(buf[: idx + 1])
            del buf[: idx + 1]
            try:
                return codec.frame_decode(segment)
            except codec.CodecError:
                if not resync:
                    raise
                continue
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


def next_status(sock: socket.socket, buf: bytearray, deadline_s: float, resync: bool = False) -> "codec.StatusFields | None":
    """Read frames until STATUS arrives (skipping ACKs etc.) or the deadline."""
    end = time.monotonic() + deadline_s
    while time.monotonic() < end:
        sock.settimeout(max(0.05, end - time.monotonic()))
        try:
            fr = read_frame(sock, buf, resync=resync)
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


def smoke_ping_watchdog(binary: str, nvm_path: str) -> None:
    """S2 RAW watchdog, PING half (protocol §3.2): the session answers PING
    with PONG (HANDLED), so the sim dispatcher must still forward it to
    modectl's RAW watchdog end-to-end. Three legs: PING-only liveness (no
    RAW_MOTOR at all) keeps RAW + relay alive across ~1 s of STATUS frames
    — far past the 200 ms window; PING absence then trips the watchdog
    (forced IDLE + relay off); and a malformed-PING flood does NOT feed
    (modectl re-validates the PING body, §3.2): the watchdog trips while
    the flood runs, proving only the validated PING path feeds it."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    seq = 10
    RELAY_FLAG = int(codec.StatusFlag.MOTOR_RELAY_ON)
    ACK_ID = int(codec.MsgId.ACK)
    NACK_ID = int(codec.MsgId.NACK)
    REPLY_IDS = {ACK_ID, NACK_ID}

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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-pingwd")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("ping-wd: expected HELLO_ACK")
                return

            # Leg 1 — RAW entry, then PING-only liveness. Every frame
            # after the SET_MODE ACK was emitted post-entry (the stream is
            # ordered), so any non-RAW STATUS here is a watchdog trip.
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.RAW))))
            fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != ACK_ID:
                fail(f"ping-wd: SET_MODE(RAW) not ACKed: {fr}")
                return
            statuses = []
            end = time.monotonic() + 1.0
            next_ping = 0.0
            while time.monotonic() < end:
                now = time.monotonic()
                if now >= next_ping:
                    send(int(codec.MsgId.PING),
                         codec.ping_encode(codec.PingFields(t_ms=int(now * 1000) & 0xFFFFFFFF)))
                    next_ping = now + 0.06
                st = next_status(sock, buf, 0.05)
                if st is not None:
                    statuses.append(st)
                    if st.mode != int(codec.Mode.RAW) or not st.flags & RELAY_FLAG:
                        fail(f"ping-wd: RAW dropped while PING-fed: mode={st.mode} "
                             f"flags={st.flags:#06x} at uptime {st.uptime_ms}")
                        break
            if not statuses:
                fail("ping-wd: no STATUS frames while PING-fed")
            elif len(statuses) < 3:
                fail(f"ping-wd: only {len(statuses)} STATUS frames while PING-fed")
            elif statuses[-1].uptime_ms - statuses[0].uptime_ms < 600:
                fail(f"ping-wd: PING-fed window {statuses[0].uptime_ms}.."
                     f"{statuses[-1].uptime_ms} ms too short to clear the 200 ms watchdog")

            # Leg 2 — PING absence trips the watchdog: go silent, the mode
            # must fall to IDLE with the relay cut.
            idle = None
            end = time.monotonic() + 1.5
            while time.monotonic() < end:
                st = next_status(sock, buf, 0.5)
                if st is not None and st.mode == int(codec.Mode.IDLE):
                    idle = st
                    break
            if idle is None:
                fail("ping-wd: PING absence did not trip the RAW watchdog")
            elif idle.flags & RELAY_FLAG:
                fail(f"ping-wd: relay still energized after the PING-absence trip: "
                     f"{idle.flags:#06x}")

            # Leg 3 — malformed PING must not feed: re-enter RAW and flood
            # wrong-length PING bodies (the session NACKs each; modectl's
            # §3.2 decode gate must reject them too). The watchdog still
            # trips ~200 ms after entry while the flood runs.
            send(int(codec.MsgId.PING), b"\x01\x02")
            fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != NACK_ID:
                fail(f"ping-wd: malformed PING in IDLE not NACKed: {fr}")
                return
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.RAW))))
            fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != ACK_ID:
                fail(f"ping-wd: SET_MODE(RAW) re-entry not ACKed: {fr}")
                return
            tripped = None
            end = time.monotonic() + 1.5
            next_ping = time.monotonic()
            while time.monotonic() < end and tripped is None:
                now = time.monotonic()
                if now >= next_ping:
                    send(int(codec.MsgId.PING), b"\x01\x02")
                    next_ping = now + 0.06
                st = next_status(sock, buf, 0.05)
                if st is not None and st.mode == int(codec.Mode.IDLE):
                    tripped = st
            if tripped is None:
                fail("ping-wd: malformed-PING flood kept RAW alive "
                     "(only a decodable PING may feed the watchdog)")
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


def smoke_raw_clamp_liveness(binary: str, nvm_path: str) -> None:
    """RAW_MOTOR clamp + liveness end-to-end through the sim dispatcher
    (protocol §3.2 + CLAMP policy): an out-of-range RAW_MOTOR saturates
    to ±500 at modectl ingest and is then treated exactly like a valid
    frame — it feeds the 200 ms RAW watchdog. Legs: an out-of-range
    RAW_MOTOR flood (±32767/-32768, no in-range frame at all) holds
    RAW + relay across ~1 s of STATUS; liveness cessation then trips
    the watchdog (IDLE + relay off); and a malformed-RAW_MOTOR flood
    (wrong body length — dropped by both the session's and modectl's
    decode gates) does NOT feed, so the watchdog trips while the flood
    runs. STATUS carries no PWM field, so the clamped output VALUES are
    pinned by the test_modectl.c unit suite; this test pins the
    dispatcher path + liveness semantics over the wire."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    seq = 10
    RELAY_FLAG = int(codec.StatusFlag.MOTOR_RELAY_ON)
    ACK_ID = int(codec.MsgId.ACK)
    REPLY_IDS = {ACK_ID, int(codec.MsgId.NACK)}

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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-rawclp")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("raw-clamp: expected HELLO_ACK")
                return

            # Leg 1 — out-of-range RAW_MOTOR-only liveness: every frame
            # after the SET_MODE ACK was emitted post-entry (the stream
            # is ordered), so any non-RAW STATUS here is a watchdog trip
            # despite the flood — clamped frames must feed the watchdog.
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.RAW))))
            fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != ACK_ID:
                fail(f"raw-clamp: SET_MODE(RAW) not ACKed: {fr}")
                return
            statuses = []
            end = time.monotonic() + 1.0
            next_feed = 0.0
            while time.monotonic() < end:
                now = time.monotonic()
                if now >= next_feed:
                    send(int(codec.MsgId.RAW_MOTOR),
                         codec.raw_motor_encode(codec.RawMotorFields(
                             pwm_l_us=32767, pwm_r_us=-32768)))
                    next_feed = now + 0.06
                st = next_status(sock, buf, 0.05)
                if st is not None:
                    statuses.append(st)
                    if st.mode != int(codec.Mode.RAW) or not st.flags & RELAY_FLAG:
                        fail(f"raw-clamp: RAW dropped while clamped-frame-fed: mode={st.mode} "
                             f"flags={st.flags:#06x} at uptime {st.uptime_ms}")
                        break
            if not statuses:
                fail("raw-clamp: no STATUS frames while clamped-frame-fed")
            elif len(statuses) < 3:
                fail(f"raw-clamp: only {len(statuses)} STATUS frames while clamped-frame-fed")
            elif statuses[-1].uptime_ms - statuses[0].uptime_ms < 600:
                fail(f"raw-clamp: clamped-fed window {statuses[0].uptime_ms}.."
                     f"{statuses[-1].uptime_ms} ms too short to clear the 200 ms watchdog")

            # Leg 2 — liveness cessation trips the watchdog: go silent,
            # the mode must fall to IDLE with the relay cut.
            idle = None
            end = time.monotonic() + 1.5
            while time.monotonic() < end:
                st = next_status(sock, buf, 0.5)
                if st is not None and st.mode == int(codec.Mode.IDLE):
                    idle = st
                    break
            if idle is None:
                fail("raw-clamp: liveness cessation did not trip the RAW watchdog")
            elif idle.flags & RELAY_FLAG:
                fail(f"raw-clamp: relay still energized after the trip: {idle.flags:#06x}")

            # Leg 3 — malformed RAW_MOTOR must not feed: re-enter RAW and
            # flood wrong-length bodies (RAW_MOTOR is exempt from ACK
            # scope, so the flood is silent; both the session's and
            # modectl's decode gates drop it). The watchdog still trips
            # ~200 ms after entry while the flood runs.
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.RAW))))
            fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != ACK_ID:
                fail(f"raw-clamp: SET_MODE(RAW) re-entry not ACKed: {fr}")
                return
            tripped = None
            end = time.monotonic() + 1.5
            next_feed = time.monotonic()
            while time.monotonic() < end and tripped is None:
                now = time.monotonic()
                if now >= next_feed:
                    send(int(codec.MsgId.RAW_MOTOR), b"\x01\x02")
                    next_feed = now + 0.06
                st = next_status(sock, buf, 0.05)
                if st is not None and st.mode == int(codec.Mode.IDLE):
                    tripped = st
            if tripped is None:
                fail("raw-clamp: malformed-RAW_MOTOR flood kept RAW alive "
                     "(only a decodable RAW_MOTOR may feed the watchdog)")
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


def smoke_ping_liveness_e2e(binary: str, nvm_path: str) -> None:
    """PING liveness policy end-to-end through the real dispatch path
    (bead arlobot-hyy.6, protocol §3.2 + ADR-0041). Four legs:
      A (case 1) — RAW held by ~100 ms PINGs through the settle hold and
        past 600 ms; after the final PING the watchdog trip is observed
        as the first zero-PWM SAMPLE within [170, 260] ms (window
        rationale below), then STATUS confirms IDLE + relay off.
      B (case 2) — a malformed-PING flood NACKs(BAD_PAYLOAD) each frame
        and never refreshes: the trip stays anchored to the last VALID
        PING, not the flood.
      C (case 3) — after the trip, a valid-PING flood is PONGed but
        never revives or re-arms IDLE; only SET_MODE(RAW) re-enters,
        after which PING-only liveness holds again.
      D (case 5) — ordering: a valid PING immediately followed by a
        repeated HELLO — the §2.2 handover forces IDLE long before the
        refreshed watchdog could expire, and the pre-handover PING
        revives nothing afterwards.

    Observation channel: STATUS is a fixed 5 Hz stream (too coarse for
    a 20 ms-granular window), so the test switches SAMPLE telemetry on
    (CFG_SET telem.sample_hz = 50 — one SAMPLE per 20 ms tick). SAMPLE
    carries the applied PWM offsets directly, so the trip is visible on
    the tick it happens, with no plant lag in the way. The settle hold
    (ARLO_SETTLE_HOLD_MS = 500 ms after relay energize) keeps PWM
    centered first — every leg keeps PINGing through that wait and
    starts its expiry clock only once PWM is off-center.

    Expiry window [170, 260] ms after the last valid PING (the bead
    states [200, 220]; the observable window shifts by tick
    quantization on BOTH sides): SIM_TICK_MS = 20 and modectl stamps
    raw_last_alive_ms = last_tick_ms — the LAST COMPLETED tick, which
    precedes the PING's drain by up to one tick (the poll loop may
    sleep to the next tick deadline) — so expiry = stamp + 200 lands up
    to one tick EARLY, and tick-grid jitter under load shaves a little
    more (observed 179.x in the full suite), hence the 170 floor.
    Detection then waits for the tick at/after stamp + 200, and tick-
    loop stalls plus host send/observation latency push the other way,
    so the ceiling takes three ticks of slack (260). The window is
    still tight enough to pin the anchoring: a flood that wrongly fed
    the watchdog would delay the trip by ~100 ms (the PING period),
    and a PING that never reached modectl at all would trip during the
    hold phase instead (caught by the held-RAW check). No exact-200
    assertion anywhere."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    seq = 10
    RELAY_FLAG = int(codec.StatusFlag.MOTOR_RELAY_ON)
    ACK_ID = int(codec.MsgId.ACK)
    NACK_ID = int(codec.MsgId.NACK)
    PONG_ID = int(codec.MsgId.PONG)
    PING_ID = int(codec.MsgId.PING)
    SAMPLE_ID = int(codec.MsgId.SAMPLE)
    STATUS_ID = int(codec.MsgId.STATUS)
    HELLO_ACK_ID = int(codec.MsgId.HELLO_ACK)
    BAD_PAYLOAD = int(codec.NackCode.BAD_PAYLOAD)
    TELEM_SAMPLE_HZ = 0x0503  # codec CfgKey id; bounds [0, 100]
    PWM = 300  # off-center RAW offset used as the energized marker
    REPLY_IDS = {ACK_ID, NACK_ID}
    IDLE_MODE = int(codec.Mode.IDLE)
    RAW_MODE = int(codec.Mode.RAW)

    def send(msg_id: int, body: bytes) -> int:
        nonlocal seq
        sock.sendall(codec.frame_encode(msg_id, seq, body))
        used = seq
        seq += 1
        return used

    def ping() -> float:
        """Send a valid PING; return the host clock just after sendall."""
        now = time.monotonic()
        send(PING_ID, codec.ping_encode(codec.PingFields(t_ms=int(now * 1000) & 0xFFFFFFFF)))
        return now

    def pump(end: float) -> "codec.Frame | None":
        """Next frame of any id, or None once the absolute deadline passes."""
        while True:
            left = end - time.monotonic()
            if left <= 0:
                return None
            sock.settimeout(min(left, RECV_TIMEOUT_S))
            try:
                return read_frame(sock, buf)
            except (TimeoutError, OSError):
                return None

    def wait_zero_pwm(window_s: float) -> "float | None":
        """Host time of the first SAMPLE with both PWM offsets centered."""
        end = time.monotonic() + window_s
        while True:
            fr = pump(end)
            if fr is None:
                return None
            if fr.msg_id == SAMPLE_ID:
                s = codec.sample_decode(fr.body)
                if s.pwm_l_us == 0 and s.pwm_r_us == 0:
                    return time.monotonic()

    def raw_entry_energized(deadline_s: float):
        """SET_MODE(RAW) + RAW_MOTOR(PWM, PWM), PING-fed through the
        500 ms settle hold; returns (host time PWM first applied, host
        time of the last PING sent during the wait) or None on a
        protocol surprise/deadline (already failed)."""
        send(int(codec.MsgId.SET_MODE),
             codec.set_mode_encode(codec.SetModeFields(mode=RAW_MODE)))
        fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
        if fr is None or fr.msg_id != ACK_ID:
            fail(f"ping-live: SET_MODE(RAW) not ACKed: {fr}")
            return None
        send(int(codec.MsgId.RAW_MOTOR),
             codec.raw_motor_encode(codec.RawMotorFields(pwm_l_us=PWM, pwm_r_us=PWM)))
        end = time.monotonic() + deadline_s
        next_ping = 0.0
        last_ping = 0.0
        while time.monotonic() < end:
            now = time.monotonic()
            if now >= next_ping:
                last_ping = ping()
                next_ping = now + 0.1
            fr = pump(min(end, time.monotonic() + 0.05))
            if fr is not None and fr.msg_id == SAMPLE_ID:
                s = codec.sample_decode(fr.body)
                if s.pwm_l_us == PWM and s.pwm_r_us == PWM:
                    return time.monotonic(), last_ping
        fail("ping-live: RAW never applied the PWM request (settle/energize path broken?)")
        return None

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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-pinglv")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != HELLO_ACK_ID:
                fail("ping-live: expected HELLO_ACK")
                return
            send(int(codec.MsgId.CFG_SET), codec.cfg_set_encode(
                codec.CfgSetFields(key=TELEM_SAMPLE_HZ, value=50.0)))
            fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != ACK_ID:
                fail(f"ping-live: CFG_SET telem.sample_hz not ACKed: {fr}")
                return

            # Leg A (case 1) — ~100 ms PINGs hold RAW; the trip lands
            # [170, 260] ms after the final PING (window rationale in
            # the docstring). This leg is also the my8.4 regression
            # guard: if PING stopped reaching modectl, the watchdog
            # would trip ~200 ms after the single RAW_MOTOR and the
            # zero-PWM check below would fire.
            entry = raw_entry_energized(1.5)
            if entry is None:
                return
            end = time.monotonic() + 0.6
            next_ping = 0.0
            n_ping = 0
            while time.monotonic() < end:
                now = time.monotonic()
                if now >= next_ping:
                    ping()
                    n_ping += 1
                    next_ping = now + 0.1
                fr = pump(min(end, time.monotonic() + 0.05))
                if fr is not None and fr.msg_id == SAMPLE_ID:
                    s = codec.sample_decode(fr.body)
                    if s.pwm_l_us == 0 and s.pwm_r_us == 0:
                        fail("ping-live: RAW tripped while PING-held "
                             "(PING no longer reaching modectl?)")
                        return
            if n_ping < 4:
                fail(f"ping-live: only {n_ping} hold PINGs in the 600 ms window")
                return
            t_last = ping()
            t_zero = wait_zero_pwm(1.5)
            if t_zero is None:
                fail("ping-live: watchdog never tripped after PINGs stopped")
                return
            dt = (t_zero - t_last) * 1000.0
            if not 170.0 <= dt <= 260.0:
                fail(f"ping-live: expiry {dt:.0f} ms after the last PING, outside [170, 260]")
                return
            idle = None
            end = time.monotonic() + 1.0
            while end - time.monotonic() > 0:
                st = next_status(sock, buf, end - time.monotonic())
                if st is None:
                    break
                if st.mode == IDLE_MODE:
                    idle = st
                    break
            if idle is None:
                fail("ping-live: no IDLE STATUS after the PING-absence trip")
            elif idle.flags & RELAY_FLAG:
                fail(f"ping-live: relay still energized after the trip: {idle.flags:#06x}")

            # Leg B (case 2) — malformed PING never refreshes: re-enter
            # RAW, take the last settle-loop PING as the last VALID
            # liveness, then flood wrong-length PING bodies (each must
            # NACK(BAD_PAYLOAD), ref-paired). The trip must stay
            # anchored to that last valid PING — if the flood fed, no
            # zero-PWM SAMPLE would appear until after the flood ends.
            entry = raw_entry_energized(1.5)
            if entry is None:
                return
            t_valid = entry[1]
            bad_seqs: set[int] = set()
            nacks = 0
            t_zero = None
            end = time.monotonic() + 0.45
            next_bad = 0.0
            while time.monotonic() < end:
                now = time.monotonic()
                if now >= next_bad:
                    bad_seqs.add(send(PING_ID, b"\x01\x02"))
                    next_bad = now + 0.06
                fr = pump(min(end, time.monotonic() + 0.05))
                if fr is None:
                    continue
                if fr.msg_id == NACK_ID:
                    nk = codec.nack_decode(fr.body)
                    if nk.ref_id != PING_ID or nk.err_code != BAD_PAYLOAD:
                        fail(f"ping-live: malformed-PING NACK has wrong shape: {nk}")
                        return
                    if nk.ref_seq not in bad_seqs:
                        fail(f"ping-live: unexpected NACK ref_seq {nk.ref_seq}")
                        return
                    nacks += 1
                elif fr.msg_id == SAMPLE_ID and t_zero is None:
                    s = codec.sample_decode(fr.body)
                    if s.pwm_l_us == 0 and s.pwm_r_us == 0:
                        t_zero = time.monotonic()
            if t_zero is None:
                fail("ping-live: malformed-PING flood held RAW "
                     "(only a decodable PING may feed the watchdog)")
                return
            if nacks < 3:
                fail(f"ping-live: only {nacks} malformed-PING NACKs during the flood")
                return
            dt = (t_zero - t_valid) * 1000.0
            if not 170.0 <= dt <= 260.0:
                fail(f"ping-live: flood moved the trip to {dt:.0f} ms after the last "
                     f"valid PING (want [170, 260])")
                return

            # Leg C (case 3) — post-expiry PINGs never revive or
            # re-arm: a valid-PING flood in IDLE is PONGed (the session
            # stays READY) but every STATUS stays IDLE with the relay
            # cut. Re-entry then works only through SET_MODE(RAW),
            # after which PING-only liveness holds RAW again.
            pong_n = 0
            status_n = 0
            end = time.monotonic() + 0.5
            next_ping = 0.0
            while time.monotonic() < end:
                now = time.monotonic()
                if now >= next_ping:
                    ping()
                    next_ping = now + 0.06
                fr = pump(min(end, time.monotonic() + 0.05))
                if fr is None:
                    continue
                if fr.msg_id == PONG_ID:
                    pong_n += 1
                elif fr.msg_id == STATUS_ID:
                    st = codec.status_decode(fr.body)
                    status_n += 1
                    if st.mode != IDLE_MODE or st.flags & RELAY_FLAG:
                        fail(f"ping-live: post-expiry PING revived the mode: "
                             f"mode={st.mode} flags={st.flags:#06x}")
                        return
            if pong_n < 4 or status_n < 1:
                fail(f"ping-live: post-expiry flood got {pong_n} PONGs / {status_n} STATUS")
                return
            entry = raw_entry_energized(1.5)
            if entry is None:
                return
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=IDLE_MODE)))
            fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != ACK_ID:
                fail(f"ping-live: SET_MODE(IDLE) not ACKed: {fr}")
                return

            # Leg D (case 5) — ordering: a valid PING refreshes the
            # watchdog, then a repeated HELLO forces IDLE regardless
            # (§2.2 handover). The zero-PWM SAMPLE must arrive well
            # before the refreshed watchdog's earliest trip (>= 170 ms
            # after the PING), proving the handover — not the watchdog
            # — dropped the mode; then nothing revives afterwards.
            entry = raw_entry_energized(1.5)
            if entry is None:
                return
            t_ping = ping()
            send(int(codec.MsgId.HELLO), codec.hello_encode(
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-pinglv")))
            fr = next_frame_of(sock, buf, {HELLO_ACK_ID}, RECV_TIMEOUT_S)
            if fr is None:
                fail("ping-live: repeated HELLO not ACKed")
                return
            t_zero = wait_zero_pwm(1.0)
            if t_zero is None:
                fail("ping-live: repeated HELLO did not force IDLE (PWM never centered)")
                return
            dt = (t_zero - t_ping) * 1000.0
            if dt >= 150.0:
                fail(f"ping-live: IDLE came {dt:.0f} ms after the refreshing PING — "
                     f"watchdog trip, not the §2.2 handover")
                return
            end = time.monotonic() + 0.4
            saw_idle = False
            while time.monotonic() < end:
                fr = pump(end)
                if fr is None:
                    continue
                if fr.msg_id == SAMPLE_ID:
                    s = codec.sample_decode(fr.body)
                    if s.pwm_l_us != 0 or s.pwm_r_us != 0:
                        fail("ping-live: pre-handover PING revived PWM after the handover")
                        return
                elif fr.msg_id == STATUS_ID:
                    st = codec.status_decode(fr.body)
                    if st.mode == IDLE_MODE and not st.flags & RELAY_FLAG:
                        saw_idle = True
            if not saw_idle:
                fail("ping-live: no IDLE/relay-off STATUS after the handover")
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


def next_frame_of(
    sock: socket.socket,
    buf: bytearray,
    want: set[int],
    deadline_s: float,
    resync: bool = False,
) -> "codec.Frame | None":
    """Read frames until one has msg_id in `want` (skipping interleaved
    STATUS telemetry and other unsolicited traffic), or None at the deadline."""
    end = time.monotonic() + deadline_s
    while time.monotonic() < end:
        sock.settimeout(max(0.05, end - time.monotonic()))
        try:
            fr = read_frame(sock, buf, resync=resync)
        except (TimeoutError, OSError):
            return None
        if fr.msg_id in want:
            return fr
    return None


def smoke_tx_backpressure(binary: str, nvm_path: str) -> None:
    """TX backpressure is a sanctioned drop, not a teardown (bead
    arlobot-y531.2, protocol §1 "drop-oldest telemetry, never block
    control replies"): a synced host stops reading and floods the link
    with PINGs until the sim's socket send path returns EAGAIN. The sim
    must keep the session (EAGAIN maps to DROPPED, not DEAD), and when
    the host resumes reading, replies flow again with no new HELLO.

    The client shrinks its own SO_RCVBUF to 64 KB before connecting: that
    keeps the unread-TX backlog small enough to digest quickly while
    staying large enough that the sim's RX drain never loses a segment
    (a tiny rcvbuf makes the host's push outrun the sim and leaves TCP
    retransmit limbo behind). The flood then reliably exceeds the sim's
    send-buffer capacity, and the PONG shortfall after the drain proves
    the DROPPED path actually ran (a link that merely buffered everything
    would deliver every PONG). The flood keeps sending PINGs throughout,
    so the PING-liveness watchdog never trips while the host is not
    reading (gap G5: resume well inside the liveness window)."""
    proc, port = sim_spawn(binary, nvm_path)
    try:
        sock: socket.socket | None = None
        deadline = time.monotonic() + CONNECT_TIMEOUT_S
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                raise RuntimeError(f"sim exited early with code {proc.returncode}")
            try:
                sock = socket.socket()
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536)
                sock.connect(("127.0.0.1", port))
                break
            except OSError:
                if sock is not None:
                    sock.close()
                sock = None
                time.sleep(0.05)
        if sock is None:
            raise RuntimeError("timed out connecting to the sim listener")
        sock.settimeout(RECV_TIMEOUT_S)
        buf = bytearray()
        do_hello(sock, buf, "sim-smoke-bp!!!!")

        # Flood: PINGs with no reads. The sim keeps draining RX (so host
        # sends keep flowing), but its outbound buffer fills after a few
        # MB of unread PONGs -> EAGAIN -> DROPPED, and the sim gates
        # further writes until POLLOUT. The recovery probe below uses a
        # t_ms no flood PING carries, so its PONG is provably fresh.
        marker = 0x5EEDBEEF
        n_sent = 0
        flood_end = time.monotonic() + 4.0
        try:
            while time.monotonic() < flood_end:
                sock.sendall(
                    codec.frame_encode(
                        int(codec.MsgId.PING), 3, codec.ping_encode(codec.PingFields(t_ms=n_sent))
                    )
                )
                n_sent += 1
        except TimeoutError:
            pass  # host-side flow control stalled the push; n_sent stands.
            # A sim that stopped draining RX is caught by the probe below.
        if n_sent < 1000:
            fail(f"tx backpressure: flood too small to fill the socket buffer ({n_sent} PINGs)")
        if proc.poll() is not None:
            fail("tx backpressure: sim exited while the host was not reading")

        # Resume reading and let the sim digest the RX backlog: PONGs
        # stream out (the POLLOUT gate reopened as soon as reads resumed)
        # until the last queued PING is answered, then only 10 Hz STATUS
        # remains. Counting PONGs measures the shortfall that proves the
        # DROPPED path ran — frames dropped while gated never arrive.
        sock.settimeout(0.5)
        n_pong = 0
        status_seen = False
        last_pong = time.monotonic()
        digest_end = time.monotonic() + 8.0
        severed = False
        try:
            while time.monotonic() < digest_end:
                fr = read_frame(sock, buf, resync=True)
                if fr.msg_id == int(codec.MsgId.PONG):
                    n_pong += 1
                    last_pong = time.monotonic()
                elif fr.msg_id == int(codec.MsgId.STATUS):
                    status_seen = True
                    if time.monotonic() - last_pong > 0.5:
                        break  # PONG stream ended: backlog digested
                elif time.monotonic() - last_pong > 0.5:
                    break
        except (TimeoutError, OSError):
            pass
        except RuntimeError:  # read_frame raises on a clean close
            severed = True
        if severed:
            fail("tx backpressure: link severed after the flood (teardown, not drop)")
        if n_sent - n_pong <= 0:
            fail(
                f"tx backpressure: no PONG was dropped ({n_sent} sent, {n_pong} received): "
                "the DROPPED path was not exercised"
            )
        if not status_seen:
            fail("tx backpressure: no STATUS after resuming reads (telemetry not resumed)")

        # Recovery probe: the host's send buffer has drained with the
        # sim's ACKs, so this PING enqueues immediately; its PONG is
        # provably fresh (no flood PING carries the marker t_ms) and
        # proves the session is still SYNC (PING is answered only
        # post-HELLO) with the write path working.
        sock.settimeout(RECV_TIMEOUT_S)
        try:
            sock.sendall(
                codec.frame_encode(
                    int(codec.MsgId.PING), 4, codec.ping_encode(codec.PingFields(t_ms=marker))
                )
            )
        except TimeoutError:
            fail("tx backpressure: recovery probe could not be enqueued (host TX stuck)")
        marker_pong = False
        try:
            probe_end = time.monotonic() + 3.0
            while time.monotonic() < probe_end:
                fr = read_frame(sock, buf, resync=True)
                if fr.msg_id == int(codec.MsgId.PONG) and codec.pong_decode(fr.body).t_ms == marker:
                    marker_pong = True
                    break
        except (TimeoutError, OSError, RuntimeError):
            pass
        if not marker_pong:
            fail("tx backpressure: no PONG for the recovery probe (write path not recovered)")
        if proc.poll() is not None:
            fail("tx backpressure: sim exited after the host resumed reading")
        sock.close()
    finally:
        sim_kill(proc)


def smoke_config(binary: str, nvm_path: str) -> None:
    """S14 — CFG_SET wiring over the wire (bead arlobot-x85.6.2, E5-ii):
    in-range CFG_SET applies + ACK and is reflected by CFG_GET; bound-edge-out
    and unknown-key sets NACK(BAD_PAYLOAD) with the live value untouched;
    telem over-cap NACK(RATE_LIMIT); the full CFG_GET snapshot enumerates all
    19 keys terminated by key=0xFFFF; CFG_CLEAR restores the ROM defaults."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    seq = 10
    ACK_ID = int(codec.MsgId.ACK)
    NACK_ID = int(codec.MsgId.NACK)
    SNAP_ID = int(codec.MsgId.CFG_SNAPSHOT)
    REPLY_IDS = {ACK_ID, NACK_ID}

    def send(msg_id: int, body: bytes) -> int:
        nonlocal seq
        sock.sendall(codec.frame_encode(msg_id, seq, body))
        used = seq
        seq += 1
        return used

    def check_ack(label: str, ref_id: int, ref_seq: int) -> None:
        fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
        if fr is None:
            fail(f"cfg: {label}: no ACK/NACK arrived")
        elif fr.msg_id == NACK_ID:
            n = codec.nack_decode(fr.body)
            fail(f"cfg: {label}: expected ACK, got NACK err={n.err_code}")
        else:
            a = codec.ack_decode(fr.body)
            if a.ref_id != ref_id or a.ref_seq != ref_seq:
                fail(f"cfg: {label}: ACK ref {a.ref_id:#04x}/{a.ref_seq} "
                     f"!= {ref_id:#04x}/{ref_seq}")

    def check_nack(label: str, ref_id: int, ref_seq: int, err: int) -> None:
        fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
        if fr is None:
            fail(f"cfg: {label}: no ACK/NACK arrived")
        elif fr.msg_id == ACK_ID:
            fail(f"cfg: {label}: expected NACK({err}), got ACK")
        else:
            n = codec.nack_decode(fr.body)
            if n.ref_id != ref_id or n.ref_seq != ref_seq or n.err_code != err:
                fail(f"cfg: {label}: got NACK ref {n.ref_id:#04x}/{n.ref_seq} "
                     f"err={n.err_code}, expected ref {ref_id:#04x}/{ref_seq} err={err}")

    def cfg_get(key: int) -> "codec.CfgSnapshotFields | None":
        """CFG_GET -> first CFG_SNAPSHOT frame + matching ACK (or None on a
        protocol violation, which check_ack/check_nack already recorded)."""
        ref = send(int(codec.MsgId.CFG_GET), codec.cfg_get_encode(codec.CfgGetFields(key=key)))
        fr = next_frame_of(sock, buf, {SNAP_ID} | REPLY_IDS, RECV_TIMEOUT_S)
        if fr is None or fr.msg_id != SNAP_ID:
            got = "timeout" if fr is None else f"0x{fr.msg_id:02x}"
            fail(f"cfg: CFG_GET key=0x{key:04x}: expected CFG_SNAPSHOT first, got {got}")
            return None
        f = codec.cfg_snapshot_decode(fr.body)
        if f.key != key:
            fail(f"cfg: CFG_GET key=0x{key:04x}: snapshot echoed key 0x{f.key:04x}")
        check_ack(f"CFG_GET 0x{key:04x}", int(codec.MsgId.CFG_GET), ref)
        return f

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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-cfg!!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("cfg: expected HELLO_ACK")
                return

            kp = int(codec.ConfigKeyId.PID_KP_L)
            kp_spec = codec.CONFIG_BY_KEY[kp]
            odom = int(codec.ConfigKeyId.TELEM_ODOM_HZ)
            odom_spec = codec.CONFIG_BY_KEY[odom]
            SET_ID = int(codec.MsgId.CFG_SET)

            def cfg_set(key: int, value: float) -> int:
                return send(SET_ID, codec.cfg_set_encode(codec.CfgSetFields(key=key, value=value)))

            # 1. Boot state: CFG_GET echoes the frozen ROM default (§7).
            f = cfg_get(kp)
            if f is not None and abs(f.value - kp_spec.default) > 1e-6:
                fail(f"cfg: boot pid.kp_l {f.value} != ROM default {kp_spec.default}")

            # 2. In-range CFG_SET -> ACK, and CFG_GET reflects the new value.
            ref = cfg_set(kp, 5.0)
            check_ack("CFG_SET pid.kp_l=5.0", SET_ID, ref)
            f = cfg_get(kp)
            if f is not None and abs(f.value - 5.0) > 1e-6:
                fail(f"cfg: accepted set not reflected: CFG_GET -> {f.value}")

            # 3. Bound-edge-out CFG_SET -> NACK(BAD_PAYLOAD), live value
            #    untouched (atomic reject, proven via the follow-up CFG_GET).
            ref = cfg_set(kp, kp_spec.max_value + 0.1)
            check_nack("CFG_SET pid.kp_l=over-max", SET_ID, ref, int(codec.NackCode.BAD_PAYLOAD))
            f = cfg_get(kp)
            if f is not None and abs(f.value - 5.0) > 1e-6:
                fail(f"cfg: rejected set changed the live value to {f.value}")

            # 3b. Unknown key -> NACK(BAD_PAYLOAD).
            ref = cfg_set(0x7FFF, 1.0)
            check_nack("CFG_SET unknown key", SET_ID, ref, int(codec.NackCode.BAD_PAYLOAD))

            # 4. telem.* over-cap -> NACK(RATE_LIMIT) (§7 action column).
            ref = cfg_set(odom, odom_spec.max_value + 1.0)
            check_nack("CFG_SET telem.odom_hz=over-cap", SET_ID, ref, int(codec.NackCode.RATE_LIMIT))

            # 5. Full snapshot (CFG_GET key=0xFFFF): one CFG_SNAPSHOT per key
            #    in spec order, terminated by a frame with key=0xFFFF, then ACK.
            ref = send(int(codec.MsgId.CFG_GET),
                       codec.cfg_get_encode(codec.CfgGetFields(key=int(codec.CFG_SNAPSHOT_KEY))))
            seen: list[int] = []
            terminated = False
            end = time.monotonic() + RECV_TIMEOUT_S
            while time.monotonic() < end and not terminated:
                fr = next_frame_of(sock, buf, {SNAP_ID} | REPLY_IDS, 1.0)
                if fr is None:
                    break
                if fr.msg_id != SNAP_ID:
                    fail(f"cfg: snapshot: unexpected reply 0x{fr.msg_id:02x} mid-snapshot")
                    break
                s = codec.cfg_snapshot_decode(fr.body)
                if s.key == int(codec.CFG_SNAPSHOT_KEY):
                    terminated = True
                else:
                    seen.append(s.key)
            if not terminated:
                fail(f"cfg: full snapshot not terminated by key=0xFFFF (saw {len(seen)} keys)")
            expected_keys = [c.key for c in codec.CONFIG_KEYS]
            if seen != expected_keys:
                fail(f"cfg: snapshot keys {seen} != the 19 §7 keys in spec order")
            check_ack("CFG_GET full snapshot", int(codec.MsgId.CFG_GET), ref)

            # 6. CFG_CLEAR with the wrong magic -> NACK(BAD_PAYLOAD).
            ref = send(int(codec.MsgId.CFG_CLEAR),
                       codec.cfg_clear_encode(codec.CfgClearFields(magic=0x00000000)))
            check_nack("CFG_CLEAR bad magic", int(codec.MsgId.CFG_CLEAR), ref,
                       int(codec.NackCode.BAD_PAYLOAD))

            # 7. CFG_CLEAR -> ACK, live config back to the ROM defaults.
            ref = send(int(codec.MsgId.CFG_CLEAR),
                       codec.cfg_clear_encode(codec.CfgClearFields(magic=0x43464743)))
            check_ack("CFG_CLEAR", int(codec.MsgId.CFG_CLEAR), ref)
            f = cfg_get(kp)
            if f is not None and abs(f.value - kp_spec.default) > 1e-6:
                fail(f"cfg: CFG_CLEAR did not restore defaults: pid.kp_l={f.value}")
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


class CfgPersistSession:
    """One launched sim + HELLO-gated socket with CFG_* command helpers
    (bead arlobot-dvz.2). Each instance owns a subprocess, so a restart on
    the same --nvm-file models a power cycle for persistence checks."""

    ACK_ID = int(codec.MsgId.ACK)
    NACK_ID = int(codec.MsgId.NACK)
    SNAP_ID = int(codec.MsgId.CFG_SNAPSHOT)
    REPLY_IDS = {ACK_ID, NACK_ID}

    def __init__(self, binary: str, nvm_path: str, tag: str) -> None:
        self.tag = tag
        self.seq = 10
        port = free_port()
        self.proc = subprocess.Popen(
            [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        deadline = time.monotonic() + CONNECT_TIMEOUT_S
        sock: socket.socket | None = None
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                raise RuntimeError(f"sim exited early with code {self.proc.returncode}")
            try:
                sock = socket.create_connection(("127.0.0.1", port), timeout=RECV_TIMEOUT_S)
                break
            except OSError:
                time.sleep(0.05)
        if sock is None:
            raise RuntimeError("timed out connecting to the sim listener")
        sock.settimeout(RECV_TIMEOUT_S)
        self.sock = sock
        self.buf = bytearray()
        hello = codec.hello_encode(
            codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-cfgp!!")
        )
        sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
        if read_frame(sock, self.buf).msg_id != int(codec.MsgId.HELLO_ACK):
            fail(f"{self.tag}: expected HELLO_ACK")

    def close(self) -> None:
        self.sock.close()
        if self.proc.poll() is None:
            self.proc.terminate()
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=5)

    def send(self, msg_id: int, body: bytes) -> int:
        self.sock.sendall(codec.frame_encode(msg_id, self.seq, body))
        used = self.seq
        self.seq += 1
        return used

    def check_ack(self, label: str, ref_id: int, ref_seq: int) -> None:
        fr = next_frame_of(self.sock, self.buf, self.REPLY_IDS, RECV_TIMEOUT_S)
        if fr is None:
            fail(f"{self.tag}: {label}: no ACK/NACK arrived")
        elif fr.msg_id == self.NACK_ID:
            n = codec.nack_decode(fr.body)
            fail(f"{self.tag}: {label}: expected ACK, got NACK err={n.err_code}")
        else:
            a = codec.ack_decode(fr.body)
            if a.ref_id != ref_id or a.ref_seq != ref_seq:
                fail(f"{self.tag}: {label}: ACK ref {a.ref_id:#04x}/{a.ref_seq} "
                     f"!= {ref_id:#04x}/{ref_seq}")

    def check_nack(self, label: str, ref_id: int, ref_seq: int, err: int) -> None:
        fr = next_frame_of(self.sock, self.buf, self.REPLY_IDS, RECV_TIMEOUT_S)
        if fr is None:
            fail(f"{self.tag}: {label}: no ACK/NACK arrived")
        elif fr.msg_id == self.ACK_ID:
            fail(f"{self.tag}: {label}: expected NACK({err}), got ACK")
        else:
            n = codec.nack_decode(fr.body)
            if n.ref_id != ref_id or n.ref_seq != ref_seq or n.err_code != err:
                fail(f"{self.tag}: {label}: got NACK ref {n.ref_id:#04x}/{n.ref_seq} "
                     f"err={n.err_code}, expected ref {ref_id:#04x}/{ref_seq} err={err}")

    def cfg_set(self, key: int, value: float) -> int:
        return self.send(
            int(codec.MsgId.CFG_SET), codec.cfg_set_encode(codec.CfgSetFields(key=key, value=value))
        )

    def cfg_get(self, key: int) -> "codec.CfgSnapshotFields | None":
        ref = self.send(int(codec.MsgId.CFG_GET), codec.cfg_get_encode(codec.CfgGetFields(key=key)))
        fr = next_frame_of(self.sock, self.buf, {self.SNAP_ID} | self.REPLY_IDS, RECV_TIMEOUT_S)
        if fr is None or fr.msg_id != self.SNAP_ID:
            got = "timeout" if fr is None else f"0x{fr.msg_id:02x}"
            fail(f"{self.tag}: CFG_GET key=0x{key:04x}: expected CFG_SNAPSHOT first, got {got}")
            return None
        f = codec.cfg_snapshot_decode(fr.body)
        if f.key != key:
            fail(f"{self.tag}: CFG_GET key=0x{key:04x}: snapshot echoed key 0x{f.key:04x}")
        self.check_ack(f"CFG_GET 0x{key:04x}", int(codec.MsgId.CFG_GET), ref)
        return f


def smoke_cfg_persist(binary: str, tmp: str) -> None:
    """N2 — CFG_SAVE/CFG_LOAD over the wire (bead arlobot-dvz.2, nvram §10,
    T12 matrix): wrong-magic CFG_SAVE/CFG_LOAD NACK(BAD_PAYLOAD); CFG_SET +
    CFG_SAVE persists across a sim restart on the same --nvm-file; CFG_LOAD
    VALID reloads the saved image + ACK; FACTORY (erased medium) loads the
    ROM defaults + ACK; INVALID (garbage in both config slot headers)
    NACKs(NVM_ERROR) with the live config untouched. The T10 mid-save
    NACK(BUSY) mapping is pinned in test_nvram.c (the sim commits
    synchronously, so it can never appear on this wire)."""
    kp = int(codec.ConfigKeyId.PID_KP_L)
    kp_spec = codec.CONFIG_BY_KEY[kp]
    SAVE_ID = int(codec.MsgId.CFG_SAVE)
    LOAD_ID = int(codec.MsgId.CFG_LOAD)
    BAD = int(codec.NackCode.BAD_PAYLOAD)
    NVM_ERR = int(codec.NackCode.NVM_ERROR)
    save_body = codec.cfg_save_encode(codec.CfgSaveFields(magic=int(codec.CFG_SAVE_MAGIC)))
    load_body = codec.cfg_load_encode(codec.CfgLoadFields(magic=int(codec.CFG_LOAD_MAGIC)))

    # 1. Magic gate, then CFG_SET + CFG_SAVE -> ACK (durably persisted).
    nvm = str(Path(tmp) / "nvm13.bin")
    s = CfgPersistSession(binary, nvm, "cfg-save")
    try:
        ref = s.send(SAVE_ID, codec.cfg_save_encode(codec.CfgSaveFields(magic=0x00000000)))
        s.check_nack("CFG_SAVE bad magic", SAVE_ID, ref, BAD)
        ref = s.send(LOAD_ID, codec.cfg_load_encode(codec.CfgLoadFields(magic=0x00000000)))
        s.check_nack("CFG_LOAD bad magic", LOAD_ID, ref, BAD)
        ref = s.cfg_set(kp, 5.0)
        s.check_ack("CFG_SET pid.kp_l=5.0", int(codec.MsgId.CFG_SET), ref)
        ref = s.send(SAVE_ID, save_body)
        s.check_ack("CFG_SAVE", SAVE_ID, ref)
    finally:
        s.close()

    # 2. Restart on the same file: the saved value is live at boot, and
    #    CFG_LOAD (VALID) reloads it over a later live change.
    s = CfgPersistSession(binary, nvm, "cfg-valid")
    try:
        f = s.cfg_get(kp)
        if f is not None and abs(f.value - 5.0) > 1e-6:
            fail(f"cfg-valid: value after restart is {f.value}, expected saved 5.0")
        ref = s.cfg_set(kp, 1.0)
        s.check_ack("CFG_SET pid.kp_l=1.0", int(codec.MsgId.CFG_SET), ref)
        ref = s.send(LOAD_ID, load_body)
        s.check_ack("CFG_LOAD VALID", LOAD_ID, ref)
        f = s.cfg_get(kp)
        if f is not None and abs(f.value - 5.0) > 1e-6:
            fail(f"cfg-valid: VALID reload gave {f.value}, expected saved 5.0")
    finally:
        s.close()

    # 3. FACTORY (fresh erased medium): CFG_LOAD loads the ROM defaults + ACK.
    s = CfgPersistSession(binary, str(Path(tmp) / "nvm14.bin"), "cfg-factory")
    try:
        ref = s.cfg_set(kp, 7.0)
        s.check_ack("CFG_SET pid.kp_l=7.0", int(codec.MsgId.CFG_SET), ref)
        ref = s.send(LOAD_ID, load_body)
        s.check_ack("CFG_LOAD FACTORY", LOAD_ID, ref)
        f = s.cfg_get(kp)
        if f is not None and abs(f.value - kp_spec.default) > 1e-6:
            fail(f"cfg-factory: FACTORY load gave {f.value}, expected default "
                 f"{kp_spec.default}")
    finally:
        s.close()

    # 4. INVALID: garbage over both config slot headers (nvram §9 lets an
    #    existing 2048 B file through as-is) -> CFG_LOAD NACKs(NVM_ERROR)
    #    and the running config stays exactly as set live.
    bad = str(Path(tmp) / "nvm15.bin")
    blob = bytearray(b"\x00" * 2048)
    blob[0x0000] = 0xA5  # slot A header magic byte
    blob[0x0100] = 0xA5  # slot B header magic byte
    Path(bad).write_bytes(blob)
    s = CfgPersistSession(binary, bad, "cfg-invalid")
    try:
        ref = s.cfg_set(kp, 3.0)
        s.check_ack("CFG_SET pid.kp_l=3.0", int(codec.MsgId.CFG_SET), ref)
        ref = s.send(LOAD_ID, load_body)
        s.check_nack("CFG_LOAD INVALID", LOAD_ID, ref, NVM_ERR)
        f = s.cfg_get(kp)
        if f is not None and abs(f.value - 3.0) > 1e-6:
            fail(f"cfg-invalid: INVALID load changed the live config to {f.value}")
    finally:
        s.close()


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
            # with wdt_reset (taxonomy code 2 -> mask bit 1 -> 0x0002,
            # code c -> bit c-1, safety-v0 §5) active+latched.
            fault = None
            end = time.monotonic() + 5.0
            while time.monotonic() < end and fault is None:
                fr = read_frame(sock, buf)
                if fr.msg_id == int(codec.MsgId.FAULT):
                    fault = codec.fault_decode(fr.body)
            if fault is None:
                fail("wdt: no FAULT frame after the injected superloop hang")
            elif not (fault.active_mask & 0x0002 and fault.latched_mask & 0x0002):
                fail(f"wdt: FAULT masks {fault.active_mask:#06x}/{fault.latched_mask:#06x} "
                     "lack wdt_reset (0x0002)")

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
            # E6-ii: the latched boot fault shows as STATUS bit9 (fw_fault,
            # protocol §5.1 v0.2) and blocks mode entry with NACK(FW_FAULT)
            # (err 11, safety-v0 §5) until the RESET magic reboots.
            if st is not None and not st.flags & int(codec.StatusFlag.FW_FAULT):
                fail(f"wdt: STATUS fw_fault bit9 not set after the boot latch: "
                     f"{st.flags:#06x}")
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.SET_MODE), 3,
                codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID)))))
            fr = next_frame_of(
                sock, buf, {int(codec.MsgId.ACK), int(codec.MsgId.NACK)}, RECV_TIMEOUT_S
            )
            if fr is None:
                fail("wdt: no reply to SET_MODE(PID) after the boot latch")
            elif fr.msg_id == int(codec.MsgId.NACK):
                n = codec.nack_decode(fr.body)
                if n.err_code != int(codec.NackCode.FW_FAULT):
                    fail(f"wdt: SET_MODE(PID) NACK err {n.err_code} != FW_FAULT (11)")
            else:
                fail("wdt: SET_MODE(PID) was ACKed despite the latched wdt_reset fault")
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


def smoke_fault_query(binary: str, nvm_path: str) -> None:
    """E6-ii — FAULT_GET round trip over loopback (protocol §5.1 v0.2):
    FAULT_GET (0x51) is answered by a FAULT (0x50) frame carrying the
    monitor's active/latched masks, the four since-boot counters and t_ms
    (16-byte body), and neither message is ever ACKed (§3.4). On a fresh
    boot the monitor is clean: zero masks and zero event/enc_spike/
    cmd_reject counters, and STATUS bit9 (fw_fault) is clear."""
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
            hello = codec.hello_encode(
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-fault!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("fault: expected HELLO_ACK")
                return

            # Clean boot: STATUS bit9 clear (no latched fault yet).
            st = next_status(sock, buf, 2.0)
            if st is None:
                fail("fault: no STATUS before FAULT_GET")
            elif st.flags & int(codec.StatusFlag.FW_FAULT):
                fail(f"fault: STATUS fw_fault bit9 set on a clean boot: {st.flags:#06x}")

            # FAULT_GET (empty body) -> exactly one FAULT frame, decoded
            # with the §5.1 field layout; masks and the deterministic
            # counters are zero on a clean boot (near_miss_count may tick
            # up on a loaded CI, so it is not asserted).
            sock.sendall(codec.frame_encode(int(codec.MsgId.FAULT_GET), 2, b""))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.FAULT)}, RECV_TIMEOUT_S)
            if fr is None:
                fail("fault: no FAULT reply to FAULT_GET")
            else:
                f = codec.fault_decode(fr.body)
                if f.active_mask != 0 or f.latched_mask != 0:
                    fail(f"fault: clean-boot masks {f.active_mask:#06x}/{f.latched_mask:#06x} "
                         "not zero")
                if f.event_count != 0 or f.enc_spike_count != 0 or f.cmd_reject_count != 0:
                    fail(f"fault: clean-boot counters not zero: event={f.event_count} "
                         f"enc_spike={f.enc_spike_count} cmd_reject={f.cmd_reject_count}")

            # Never ACKed (§3.4): no ACK/NACK may answer FAULT_GET (STATUS
            # telemetry may interleave; next_frame_of skips it).
            reply = next_frame_of(
                sock, buf, {int(codec.MsgId.ACK), int(codec.MsgId.NACK)}, 0.5
            )
            if reply is not None:
                fail(f"fault: FAULT_GET got an ACK-class reply (msg {reply.msg_id:#04x})")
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


def smoke_plant(binary: str, nvm_path: str) -> None:
    """S1-iv-a plant end-to-end (bead arlobot-v71.1.4.1): with the plant in
    the tick, a CMD_VEL in PID mode must move the ENCODERS/ODOM counts in
    the commanded (forward, positive) direction at a plausible rate over
    loopback. telem.enc_hz defaults to 0 (off), so the case enables it via
    CFG_SET first; telem.odom_hz defaults to 50."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    seq = 40
    ENC_ID = int(codec.MsgId.ENCODERS)
    ODOM_ID = int(codec.MsgId.ODOM)
    ACK_ID = int(codec.MsgId.ACK)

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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-plant!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("plant: expected HELLO_ACK")
                return

            # Enable the ENCODERS stream (telem.enc_hz = 50) and confirm ACK.
            send(
                int(codec.MsgId.CFG_SET),
                codec.cfg_set_encode(
                    codec.CfgSetFields(key=int(codec.ConfigKeyId.TELEM_ENC_HZ), value=50.0)
                ),
            )
            if next_frame_of(sock, buf, {ACK_ID}, RECV_TIMEOUT_S) is None:
                fail("plant: CFG_SET telem.enc_hz was not ACKed")
                return

            # PID mode + a forward command, refreshed well inside the 2 s
            # CMD_VEL timeout while the limiter ramps and the plant settles.
            send(int(codec.MsgId.SET_MODE), codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            st = next_status(sock, buf, 2.0)
            if st is None or st.mode != int(codec.Mode.PID):
                fail(f"plant: PID entry not observed: {st}")
                return
            cmd = codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=0.3, w_rad_s=0.0))
            send(int(codec.MsgId.CMD_VEL), cmd)
            end = time.monotonic() + 2.0
            next_refresh = time.monotonic() + 0.5
            while time.monotonic() < end:
                next_frame_of(sock, buf, {0xFF}, 0.1)  # drain the link
                if time.monotonic() >= next_refresh:
                    send(int(codec.MsgId.CMD_VEL), cmd)
                    next_refresh = time.monotonic() + 0.5

            # Measure the count rate over a 1 s window. v = 0.3 m/s at
            # r = 0.035 m, cpr = 1000 => ~1364 cps => ~1364 counts/s per
            # wheel; accept anything plausibly near that (PID + lag).
            first = next_frame_of(sock, buf, {ENC_ID}, RECV_TIMEOUT_S)
            if first is None:
                fail("plant: no ENCODERS frame after enabling telem.enc_hz")
                return
            e0 = codec.encoders_decode(first.body)
            window_end = time.monotonic() + 1.0
            last = e0
            odom_fr = None
            while time.monotonic() < window_end:
                fr = next_frame_of(sock, buf, {ENC_ID, ODOM_ID}, 1.0)
                if fr is None:
                    break
                if fr.msg_id == ENC_ID:
                    last = codec.encoders_decode(fr.body)
                elif odom_fr is None:
                    odom_fr = codec.odom_decode(fr.body)
            dt_s = max(0.2, (last.t_ms - e0.t_ms) / 1000.0)
            dl = last.enc_l - e0.enc_l
            dr = last.enc_r - e0.enc_r
            if dl <= 0 or dr <= 0:
                fail(f"plant: counts did not move forward: dEnc=({dl}, {dr})")
            else:
                rate_l = dl / dt_s
                rate_r = dr / dt_s
                if not 700.0 < rate_l < 2200.0 or not 700.0 < rate_r < 2200.0:
                    fail(f"plant: implausible cps rates {rate_l:.0f}/{rate_r:.0f} (expect ~1364)")
                if last.cps_l <= 0 or last.cps_r <= 0:
                    fail(f"plant: ENCODERS cps not positive: {last.cps_l}/{last.cps_r}")
            if odom_fr is None:
                fail("plant: no ODOM frame arrived (telem.odom_hz default 50)")
            elif odom_fr.v <= 0.15:
                fail(f"plant: ODOM v {odom_fr.v} does not reflect the 0.3 m/s command")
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


def smoke_loop_near_miss(binary: str, nvm_path: str) -> None:
    """S3 (bead arlobot-x85.7.3.1, E6-iii) — loop block in the near-miss
    band on the fi build: ARLO_SIM_LOOP_BLOCK_* arms a single 75 ms
    superloop block, so the next arlo_safety_tick gap is ~95 ms (> 50 ms
    near-miss, missed-tick streak 1 -> no fault). Assert near_miss_count
    increments (observable via FAULT_GET), both masks stay zero, no
    event-driven FAULT push arrives, and STATUS bit9 stays clear."""
    port = free_port()
    env = dict(os.environ, ARLO_SIM_LOOP_BLOCK_AFTER_MS="400",
               ARLO_SIM_LOOP_BLOCK_MS="75")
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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-s3!!!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("S3: expected HELLO_ACK")
                return

            # Drain ~1.5 s across the block (~400 ms after boot): STATUS
            # keeps flowing and NO FAULT frame may arrive (no mask change).
            saw_status = False
            end = time.monotonic() + 1.5
            while time.monotonic() < end:
                sock.settimeout(0.3)
                try:
                    fr = read_frame(sock, buf)
                except (TimeoutError, OSError):
                    continue
                if fr.msg_id == int(codec.MsgId.STATUS):
                    saw_status = True
                elif fr.msg_id == int(codec.MsgId.FAULT):
                    f0 = codec.fault_decode(fr.body)
                    fail(f"S3: event FAULT push in the near-miss band: "
                         f"masks {f0.active_mask:#06x}/{f0.latched_mask:#06x}")
                    break
            if not saw_status:
                fail("S3: no STATUS during the near-miss window")

            # FAULT_GET: near_miss_count >= 1 (the 75 ms block; CI jitter
            # may add more), masks zero, no fault event recorded.
            sock.sendall(codec.frame_encode(int(codec.MsgId.FAULT_GET), 2, b""))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.FAULT)}, RECV_TIMEOUT_S)
            if fr is None:
                fail("S3: no FAULT reply to FAULT_GET")
            else:
                f = codec.fault_decode(fr.body)
                if f.near_miss_count < 1:
                    fail(f"S3: near_miss_count {f.near_miss_count} after the block (want >= 1)")
                if f.active_mask != 0 or f.latched_mask != 0:
                    fail(f"S3: masks {f.active_mask:#06x}/{f.latched_mask:#06x} not zero "
                         "after a near-miss")
                if f.event_count != 0:
                    fail(f"S3: event_count {f.event_count} != 0 (no fault may latch)")

            st = next_status(sock, buf, 2.0)
            if st is None:
                fail("S3: no STATUS after FAULT_GET")
            elif st.flags & int(codec.StatusFlag.FW_FAULT):
                fail(f"S3: STATUS fw_fault bit9 set after a near-miss: {st.flags:#06x}")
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


def smoke_loop_overrun(binary: str, nvm_path: str) -> None:
    """S4 (bead arlobot-x85.7.3.1, E6-iii) — sustained loop starvation on
    the fi build: 6 consecutive 25 ms blocks (~45 ms tick gaps) drive the
    5-consecutive-missed-tick rule (safety-v0 §4): loop_overrun (mask bit
    0) latches active+latched with exactly one event FAULT push carrying
    the bit active (the recovery push clears only active), the latched
    fault forces IDLE (from PID), STATUS bit9 sets, and mode entry is
    blocked with NACK(FW_FAULT=11)."""
    port = free_port()
    env = dict(os.environ, ARLO_SIM_LOOP_BLOCK_AFTER_MS="400",
               ARLO_SIM_LOOP_BLOCK_MS="25", ARLO_SIM_LOOP_BLOCK_TICKS="6")
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env,
    )
    seq = 10
    OVERRUN = 0x0001  # taxonomy code 1 -> mask bit 0 (safety-v0 §5)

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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-s4!!!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("S4: expected HELLO_ACK")
                return

            # Enter PID first so the forced IDLE on latch is observable.
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.ACK), int(codec.MsgId.NACK)},
                               RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != int(codec.MsgId.ACK):
                fail(f"S4: SET_MODE(PID) not ACKed before the injection: {fr}")
                return
            st = next_status(sock, buf, 2.0)
            if st is None or st.mode != int(codec.Mode.PID):
                fail(f"S4: PID mode not observed before the injection: {st}")

            # The block schedule fires ~400 ms after boot: the latch push
            # is the first FAULT frame with loop_overrun active.
            latch = None
            end = time.monotonic() + 5.0
            while time.monotonic() < end and latch is None:
                sock.settimeout(0.5)
                try:
                    fr = read_frame(sock, buf)
                except (TimeoutError, OSError):
                    continue
                if fr.msg_id == int(codec.MsgId.FAULT):
                    f = codec.fault_decode(fr.body)
                    if f.active_mask & OVERRUN:
                        latch = f
            if latch is None:
                fail("S4: no event FAULT frame with loop_overrun active after the blocks")
            elif not latch.latched_mask & OVERRUN:
                fail(f"S4: latch push lacks the latched bit: {latch.latched_mask:#06x}")
            elif latch.event_count != 1:
                fail(f"S4: event_count {latch.event_count} != 1 on the latch push")

            # Recovery: the streak break clears active (a second push with
            # active=0 is protocol-correct, §5.1) but the bit must never
            # go active again — exactly one active FAULT push total.
            end = time.monotonic() + 1.0
            while time.monotonic() < end:
                sock.settimeout(0.3)
                try:
                    fr = read_frame(sock, buf)
                except (TimeoutError, OSError):
                    continue
                if fr.msg_id == int(codec.MsgId.FAULT):
                    f = codec.fault_decode(fr.body)
                    if f.active_mask & OVERRUN:
                        fail("S4: a second FAULT push re-activated loop_overrun")
                    elif not f.latched_mask & OVERRUN:
                        fail(f"S4: recovery push lost the latched bit: {f.latched_mask:#06x}")

            # FAULT_GET: the latch persists (latched bit, event_count 1).
            send(int(codec.MsgId.FAULT_GET), b"")
            fr = next_frame_of(sock, buf, {int(codec.MsgId.FAULT)}, RECV_TIMEOUT_S)
            if fr is None:
                fail("S4: no FAULT reply to FAULT_GET")
            else:
                f = codec.fault_decode(fr.body)
                if not f.latched_mask & OVERRUN:
                    fail(f"S4: FAULT_GET latched_mask {f.latched_mask:#06x} lacks loop_overrun")
                if f.event_count != 1:
                    fail(f"S4: FAULT_GET event_count {f.event_count} != 1")

            # Forced IDLE + STATUS bit9 (fw_fault), then NACK(FW_FAULT).
            idle = None
            end = time.monotonic() + 2.0
            while time.monotonic() < end and idle is None:
                st = next_status(sock, buf, 0.5)
                if st is not None and st.mode == int(codec.Mode.IDLE):
                    idle = st
            if idle is None:
                fail("S4: mode did not fall to IDLE after the loop_overrun latch")
            elif not idle.flags & int(codec.StatusFlag.FW_FAULT):
                fail(f"S4: STATUS fw_fault bit9 not set: {idle.flags:#06x}")
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.ACK), int(codec.MsgId.NACK)},
                               RECV_TIMEOUT_S)
            if fr is None:
                fail("S4: no reply to SET_MODE(PID) after the latch")
            elif fr.msg_id == int(codec.MsgId.NACK):
                n = codec.nack_decode(fr.body)
                if n.err_code != int(codec.NackCode.FW_FAULT):
                    fail(f"S4: SET_MODE(PID) NACK err {n.err_code} != FW_FAULT (11)")
            else:
                fail("S4: SET_MODE(PID) was ACKed despite the latched loop_overrun")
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


def smoke_nvm_commit_latency(binary: str, nvm_path: str) -> None:
    """S17 (bead arlobot-e3z.5) — CAL_WRITE_TABLE at worst-case row timing
    on the fi build: ARLO_SIM_NVM_ROW_DELAY_MS=20 delays every row write,
    so the 10-row CAL commit (header + 9 payload rows) blocks the
    superloop ~200 ms (safety-v0 §4: 10 × 20 ms worst case; the sim's
    file-NVRAM has no latency of its own, hence the explicit injection).
    Assert the commit ACKs within the 500 ms save-ACK budget, no
    loop_overrun latches (the commit site suspends the overrun detector,
    ADR-0030), the post-resume gap counts as a near-miss only
    (near_miss_count increments, §4 C20), both masks stay zero, no event
    FAULT push arrives, and STATUS bit9 stays clear.
    NOT covered here (deliberately, not silently skipped): the S17
    RESET-mid-commit clause as amended by safety-v0 C21 (ADR-0033/0034):
    a RESET arriving mid-commit is DEFERRED — queued in the RX path,
    answered with its own ACK after the commit's response (never
    NACK(BUSY)), then acted on after the ACK is fully transmitted. The
    wire assertion belongs to the RESET handler (bead arlobot-5l1)."""
    port = free_port()
    env = dict(os.environ, ARLO_SIM_NVM_ROW_DELAY_MS="20")
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env,
    )
    ACK_ID = int(codec.MsgId.ACK)
    NACK_ID = int(codec.MsgId.NACK)
    REPLY_IDS = {ACK_ID, NACK_ID}

    def valid_cal_fields() -> "codec.CalWriteTableFields":
        """A §6-valid table: 4 points/side, pwm strictly increasing in
        [1500, 2000], cps strictly increasing in [0, 8000], embedded
        CRC-16/CCITT-FALSE over the four padded i16 LE arrays."""
        pwm = [1500, 1600, 1800, 2000] + [0] * 12
        cps = [0, 1000, 3000, 6000] + [0] * 12
        crc_buf = b"".join(struct.pack("<16h", *a) for a in (pwm, cps, pwm, cps))
        return codec.CalWriteTableFields(
            n_left=4, n_right=4, reserved=(0, 0),
            pwm_l_us=tuple(pwm), cps_l=tuple(cps),
            pwm_r_us=tuple(pwm), cps_r=tuple(cps),
            table_crc=codec.crc16_ccitt_false(crc_buf),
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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-s17!!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("S17: expected HELLO_ACK")
                return

            # Baseline near-miss count (boot jitter may already have ticked
            # it; the assertion below is on the increment).
            sock.sendall(codec.frame_encode(int(codec.MsgId.FAULT_GET), 2, b""))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.FAULT)}, RECV_TIMEOUT_S)
            if fr is None:
                fail("S17: no FAULT reply to baseline FAULT_GET")
                return
            base_near = codec.fault_decode(fr.body).near_miss_count

            # Worst-case commit: 10 rows x 20 ms injected row latency.
            # Measure the save ACK against the 500 ms budget (§4).
            body = codec.cal_write_table_encode(valid_cal_fields())
            t0 = time.monotonic()
            sock.sendall(codec.frame_encode(int(codec.MsgId.CAL_WRITE_TABLE), 3, body))
            fr = next_frame_of(sock, buf, REPLY_IDS, 0.5)
            ack_ms = (time.monotonic() - t0) * 1000.0
            if fr is None:
                fail("S17: no ACK/NACK for CAL_WRITE_TABLE within the 500 ms budget")
            elif fr.msg_id == NACK_ID:
                n = codec.nack_decode(fr.body)
                fail(f"S17: CAL_WRITE_TABLE NACKed err={n.err_code} (want ACK)")
            else:
                a = codec.ack_decode(fr.body)
                if a.ref_id != int(codec.MsgId.CAL_WRITE_TABLE) or a.ref_seq != 3:
                    fail(f"S17: ACK ref {a.ref_id:#04x}/{a.ref_seq} != "
                         f"{int(codec.MsgId.CAL_WRITE_TABLE):#04x}/3")
                if ack_ms > 500.0:
                    fail(f"S17: commit ACK took {ack_ms:.0f} ms (> 500 ms budget)")

            # Drain ~1 s after the commit: STATUS keeps flowing and NO
            # FAULT push may arrive (the ~200 ms blocker is absorbed as a
            # near-miss, not a loop_overrun latch).
            saw_status = False
            end = time.monotonic() + 1.0
            while time.monotonic() < end:
                sock.settimeout(0.3)
                try:
                    fr = read_frame(sock, buf)
                except (TimeoutError, OSError):
                    continue
                if fr.msg_id == int(codec.MsgId.STATUS):
                    saw_status = True
                elif fr.msg_id == int(codec.MsgId.FAULT):
                    f0 = codec.fault_decode(fr.body)
                    fail(f"S17: event FAULT push around the commit: "
                         f"masks {f0.active_mask:#06x}/{f0.latched_mask:#06x}")
                    break
            if not saw_status:
                fail("S17: no STATUS after the commit")

            # FAULT_GET: near_miss_count incremented past the baseline
            # (the post-resume gap, §4 C20), masks zero, no fault event.
            sock.sendall(codec.frame_encode(int(codec.MsgId.FAULT_GET), 4, b""))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.FAULT)}, RECV_TIMEOUT_S)
            if fr is None:
                fail("S17: no FAULT reply to FAULT_GET")
            else:
                f = codec.fault_decode(fr.body)
                if f.near_miss_count <= base_near:
                    fail(f"S17: near_miss_count {f.near_miss_count} did not increment past "
                         f"baseline {base_near} (post-resume gap must count as near-miss)")
                if f.active_mask != 0 or f.latched_mask != 0:
                    fail(f"S17: masks {f.active_mask:#06x}/{f.latched_mask:#06x} not zero "
                         "after a sanctioned commit blocker")
                if f.event_count != 0:
                    fail(f"S17: event_count {f.event_count} != 0 (no fault may latch)")

            st = next_status(sock, buf, 2.0)
            if st is None:
                fail("S17: no STATUS after FAULT_GET")
            elif st.flags & int(codec.StatusFlag.FW_FAULT):
                fail(f"S17: STATUS fw_fault bit9 set after the commit: {st.flags:#06x}")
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


# ---- RESET / NVM_ERASE cases (bead arlobot-5l1, protocol §4, ADR-0033/0034) --


def sim_spawn(binary: str, nvm_path: str, env: "dict[str, str] | None" = None):
    """Launch the sim on a free port; returns (proc, port)."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        env=dict(os.environ, **(env or {})),
    )
    return proc, port


def sim_connect(proc, port) -> socket.socket:
    """Connect to the sim's listener (no HELLO yet). Raises on failure."""
    deadline = time.monotonic() + CONNECT_TIMEOUT_S
    while True:
        if proc.poll() is not None:
            raise RuntimeError(f"sim exited early with code {proc.returncode}")
        if time.monotonic() >= deadline:
            raise RuntimeError("timed out connecting to the sim listener")
        try:
            sock = socket.create_connection(("127.0.0.1", port), timeout=RECV_TIMEOUT_S)
            sock.settimeout(RECV_TIMEOUT_S)
            return sock
        except OSError:
            time.sleep(0.05)


def do_hello(sock: socket.socket, buf: bytearray, host_id: str, seq: int = 1) -> None:
    """HELLO -> HELLO_ACK; raises if the handshake is wrong."""
    hello = codec.hello_encode(
        codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id=host_id)
    )
    sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), seq, hello))
    if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
        raise RuntimeError("expected HELLO_ACK")


def drain_until_eof(sock: socket.socket, buf: bytearray, timeout_s: float):
    """Read frames until the sim severs the link (a simulated reboot).
    Returns (saw_eof, frames_read_after_this_call)."""
    frames: list[codec.Frame] = []
    end = time.monotonic() + timeout_s
    while time.monotonic() < end:
        sock.settimeout(max(0.05, end - time.monotonic()))
        try:
            frames.append(read_frame(sock, buf))
        except RuntimeError:
            return True, frames  # read_frame raises on a clean close
        except OSError:
            return False, frames  # recv timeout: the link is still open
    return False, frames


def sim_kill(proc) -> None:
    if proc.poll() is None:
        proc.terminate()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)


def valid_cal_fields() -> "codec.CalWriteTableFields":
    """A §6-valid table (same shape as the S17 case): 4 points/side, pwm
    strictly increasing in [1500, 2000], cps in [0, 8000], embedded CRC."""
    pwm = [1500, 1600, 1800, 2000] + [0] * 12
    cps = [0, 1000, 3000, 6000] + [0] * 12
    crc_buf = b"".join(struct.pack("<16h", *a) for a in (pwm, cps, pwm, cps))
    return codec.CalWriteTableFields(
        n_left=4, n_right=4, reserved=(0, 0),
        pwm_l_us=tuple(pwm), cps_l=tuple(cps),
        pwm_r_us=tuple(pwm), cps_r=tuple(cps),
        table_crc=codec.crc16_ccitt_false(crc_buf),
    )


def fault_masks(sock: socket.socket, buf: bytearray, seq: int, label: str):
    """FAULT_GET -> FAULT fields, or None (with a fail() recorded)."""
    sock.sendall(codec.frame_encode(int(codec.MsgId.FAULT_GET), seq, b""))
    fr = next_frame_of(sock, buf, {int(codec.MsgId.FAULT)}, RECV_TIMEOUT_S)
    if fr is None:
        fail(f"{label}: no FAULT reply to FAULT_GET")
        return None
    return codec.fault_decode(fr.body)


def smoke_reset_magic(binary: str, nvm_path: str) -> None:
    """RESET (0x08) over the wire (bead arlobot-5l1, protocol §4, ADR-0033):
    the session gates run before the handler (pre-HELLO → NACK(NOT_READY)),
    a magic mismatch or short body is NACK(BAD_PAYLOAD) with no effect, and
    a valid RESET gets exactly one ACK whose bytes are fully drained before
    the simulated reboot severs the link (C21 TX-drain). The reboot is a
    clean command boot: §5 RESET-only recovery clears every latch, so the
    reconnected sim reports zero fault masks."""
    ACK, NACK = int(codec.MsgId.ACK), int(codec.MsgId.NACK)
    RESET = int(codec.MsgId.RESET)
    proc, port = sim_spawn(binary, nvm_path)
    try:
        sock = sim_connect(proc, port)
        buf = bytearray()
        try:
            # Pre-HELLO: the session gate answers NACK(NOT_READY) before
            # the magic check ever runs (ADR-0033 gate order).
            sock.sendall(codec.frame_encode(
                RESET, 1, codec.reset_encode(codec.ResetFields(magic=codec.RESET_MAGIC))))
            fr = next_frame_of(sock, buf, {NACK}, RECV_TIMEOUT_S)
            if fr is None:
                fail("RESET: no NACK pre-HELLO")
                return
            if codec.nack_decode(fr.body).err_code != int(codec.NackCode.NOT_READY):
                fail("RESET: pre-HELLO reply is not NACK(NOT_READY)")

            do_hello(sock, buf, "sim-smoke-reset!")

            # Wrong magic → NACK(BAD_PAYLOAD), no effect: the link stays
            # up and the session stays READY (the PING proves it).
            sock.sendall(codec.frame_encode(
                RESET, 2, codec.reset_encode(codec.ResetFields(magic=0x12345678))))
            fr = next_frame_of(sock, buf, {ACK, NACK}, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != NACK or \
                    codec.nack_decode(fr.body).err_code != int(codec.NackCode.BAD_PAYLOAD):
                fail("RESET: wrong magic did not NACK(BAD_PAYLOAD)")
                return
            # Short body (2 B) → same NACK: decode fails before the magic.
            sock.sendall(codec.frame_encode(RESET, 3, b"\x01\x02"))
            fr = next_frame_of(sock, buf, {ACK, NACK}, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != NACK or \
                    codec.nack_decode(fr.body).err_code != int(codec.NackCode.BAD_PAYLOAD):
                fail("RESET: short body did not NACK(BAD_PAYLOAD)")
                return
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.PING), 4, codec.ping_encode(codec.PingFields(t_ms=7))))
            if next_frame_of(sock, buf, {int(codec.MsgId.PONG)}, RECV_TIMEOUT_S) is None:
                fail("RESET: session not READY after the rejected RESETs (no PONG)")
                return

            # Valid RESET: exactly one ACK, then the link closes (reboot).
            sock.sendall(codec.frame_encode(
                RESET, 5, codec.reset_encode(codec.ResetFields(magic=codec.RESET_MAGIC))))
            fr = next_frame_of(sock, buf, {ACK}, RECV_TIMEOUT_S)
            if fr is None:
                fail("RESET: no ACK for a valid magic")
                return
            a = codec.ack_decode(fr.body)
            if a.ref_id != RESET or a.ref_seq != 5:
                fail(f"RESET: ACK ref {a.ref_id:#04x}/{a.ref_seq} != {RESET:#04x}/5")
            eof, extra = drain_until_eof(sock, buf, 3.0)
            if not eof:
                fail("RESET: link still open after a valid RESET (no reboot)")
                return
            if any(f.msg_id == NACK for f in extra):
                fail("RESET: a second response followed the ACK (one response per frame)")

            # The "rebooted" sim re-accepts HELLO, and the boot is clean:
            # the §5 RESET-only recovery cleared every latch, so FAULT_GET
            # reports zero masks (no boot-cause report was pushed either).
            sock.close()
            sock = sim_connect(proc, port)
            buf = bytearray()
            do_hello(sock, buf, "sim-smoke-reset2")
            f = fault_masks(sock, buf, 6, "RESET")
            if f is not None and (f.active_mask or f.latched_mask):
                fail(f"RESET: clean-boot masks {f.active_mask:#06x}/{f.latched_mask:#06x} "
                     "not zero")
        finally:
            sock.close()
    finally:
        sim_kill(proc)


def smoke_nvm_erase(binary: str, nvm_path: str) -> None:
    """NVM_ERASE (0x09) happy path (bead arlobot-5l1, nvram-blob §4 T16,
    ADR-0033): same magic gate as RESET; a valid erase ACKs, wipes both
    blobs, and reboots anyway. The reconnected sim boots FACTORY —
    CAL_GET_TABLE returns the zeroed fallback, config back at the frozen
    ROM default — with zero fault masks (a successful erase is silent, no
    FAULT push)."""
    ACK, NACK = int(codec.MsgId.ACK), int(codec.MsgId.NACK)
    ERASE = int(codec.MsgId.NVM_ERASE)
    proc, port = sim_spawn(binary, nvm_path)
    try:
        sock = sim_connect(proc, port)
        buf = bytearray()
        try:
            do_hello(sock, buf, "sim-smoke-erase!")

            # Persist a non-default config and a cal table so the FACTORY
            # boot after the erase is observable.
            kp = int(codec.ConfigKeyId.PID_KP_L)
            kp_default = codec.CONFIG_BY_KEY[kp].default
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.CFG_SET), 2,
                codec.cfg_set_encode(codec.CfgSetFields(key=kp, value=5.0))))
            if next_frame_of(sock, buf, {ACK}, RECV_TIMEOUT_S) is None:
                fail("NVM_ERASE: no ACK for CFG_SET")
                return
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.CFG_SAVE), 3,
                codec.cfg_save_encode(codec.CfgSaveFields(magic=int(codec.CFG_SAVE_MAGIC)))))
            if next_frame_of(sock, buf, {ACK}, 1.0) is None:
                fail("NVM_ERASE: no ACK for CFG_SAVE")
                return
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.CAL_WRITE_TABLE), 4,
                codec.cal_write_table_encode(valid_cal_fields())))
            if next_frame_of(sock, buf, {ACK}, 1.0) is None:
                fail("NVM_ERASE: no ACK for CAL_WRITE_TABLE")
                return
            # CAL_GET_TABLE must echo the committed table (the sim never
            # sets STATUS CAL_VALID, so the table read is the proof the
            # cal blob is VALID before the erase).
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.CAL_GET_TABLE), 5,
                codec.cal_get_table_encode(codec.CalGetTableFields())))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.CAL_TABLE)}, RECV_TIMEOUT_S)
            if fr is None or codec.cal_table_decode(fr.body).n_left != 4:
                fail("NVM_ERASE: CAL_GET_TABLE does not echo the committed table")
                return
            next_frame_of(sock, buf, {ACK}, RECV_TIMEOUT_S)  # CAL_GET_TABLE's own ACK

            # Bad magic → NACK(BAD_PAYLOAD), no effect (PING proves READY).
            sock.sendall(codec.frame_encode(
                ERASE, 6, codec.nvm_erase_encode(codec.NvmEraseFields(magic=0xDEAD))))
            fr = next_frame_of(sock, buf, {ACK, NACK}, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != NACK or \
                    codec.nack_decode(fr.body).err_code != int(codec.NackCode.BAD_PAYLOAD):
                fail("NVM_ERASE: bad magic did not NACK(BAD_PAYLOAD)")
                return
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.PING), 7, codec.ping_encode(codec.PingFields(t_ms=9))))
            if next_frame_of(sock, buf, {int(codec.MsgId.PONG)}, RECV_TIMEOUT_S) is None:
                fail("NVM_ERASE: session not READY after the rejected erase")
                return

            # Valid erase: one ACK, then the reboot severs the link. A
            # successful erase is a clean boot — no FAULT push before EOF.
            sock.sendall(codec.frame_encode(
                ERASE, 8, codec.nvm_erase_encode(codec.NvmEraseFields(
                    magic=codec.NVM_ERASE_MAGIC))))
            fr = next_frame_of(sock, buf, {ACK}, 2.0)
            if fr is None:
                fail("NVM_ERASE: no ACK for a valid erase")
                return
            a = codec.ack_decode(fr.body)
            if a.ref_id != ERASE or a.ref_seq != 8:
                fail(f"NVM_ERASE: ACK ref {a.ref_id:#04x}/{a.ref_seq} != {ERASE:#04x}/8")
            eof, extra = drain_until_eof(sock, buf, 5.0)
            if not eof:
                fail("NVM_ERASE: link still open after a valid erase (no reboot)")
                return
            if any(f.msg_id == int(codec.MsgId.FAULT) for f in extra):
                fail("NVM_ERASE: a successful erase must not push a FAULT frame")

            # FACTORY boot: cal gone, config back at ROM default, no faults.
            sock.close()
            sock = sim_connect(proc, port)
            buf = bytearray()
            do_hello(sock, buf, "sim-smoke-erase2")
            st = next_status(sock, buf, 2.0)
            if st is not None and st.flags & int(codec.StatusFlag.NVM_ERROR):
                fail(f"NVM_ERASE: NVM_ERROR set after a clean erase: {st.flags:#06x}")
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.CAL_GET_TABLE), 9,
                codec.cal_get_table_encode(codec.CalGetTableFields())))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.CAL_TABLE)}, RECV_TIMEOUT_S)
            if fr is None:
                fail("NVM_ERASE: no CAL_TABLE after the erase reboot")
            elif codec.cal_table_decode(fr.body).n_left != 0:
                fail("NVM_ERASE: cal table survived the erase (not FACTORY)")
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.CFG_GET), 10, codec.cfg_get_encode(codec.CfgGetFields(key=kp))))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.CFG_SNAPSHOT)}, RECV_TIMEOUT_S)
            if fr is None:
                fail("NVM_ERASE: no CFG_SNAPSHOT for the persisted key")
            elif abs(codec.cfg_snapshot_decode(fr.body).value - kp_default) > 1e-6:
                fail(f"NVM_ERASE: config not erased: {codec.cfg_snapshot_decode(fr.body).value} "
                     f"!= default {kp_default}")
            f = fault_masks(sock, buf, 11, "NVM_ERASE")
            if f is not None and (f.active_mask or f.latched_mask):
                fail(f"NVM_ERASE: clean-erase boot masks {f.active_mask:#06x}/"
                     f"{f.latched_mask:#06x} not zero")
        finally:
            sock.close()
    finally:
        sim_kill(proc)


def smoke_nvm_erase_fail(fi_binary: str, nvm_path: str) -> None:
    """T18 (bead arlobot-5l1, nvram-blob §4, ADR-0033): an erase row fails
    mid-erase (ARLO_SIM_NVM_ERASE_FAIL_ROW=8, one-shot). The contract: an
    erase failure is NEVER NACK(NVM_ERROR) — the ACK is already on the
    wire — the sim reboots anyway, and the boot latches taxonomy code 6
    (nvm_erase_failed → mask bit 5 = 0x20) with STATUS fw_fault, never
    NVM_ERROR bit3. A RESET clears the §5 RESET-only latch, and the
    re-issued erase succeeds (the injected failure is transient)."""
    ACK = int(codec.MsgId.ACK)
    ERASE = int(codec.MsgId.NVM_ERASE)
    CODE6_BIT = 0x20  # taxonomy code 6 → mask bit 5 (safety.h)
    WDT_BIT = 0x02    # code 2 wdt_reset → mask bit 1 (must NOT appear)
    proc, port = sim_spawn(fi_binary, nvm_path, {"ARLO_SIM_NVM_ERASE_FAIL_ROW": "8"})
    try:
        sock = sim_connect(proc, port)
        buf = bytearray()
        try:
            do_hello(sock, buf, "sim-erase-fail0!")
            sock.sendall(codec.frame_encode(
                ERASE, 2, codec.nvm_erase_encode(codec.NvmEraseFields(
                    magic=codec.NVM_ERASE_MAGIC))))
            fr = next_frame_of(sock, buf, {ACK}, 2.0)
            if fr is None:
                fail("erase-fail: no ACK (an erase failure must never be NACKed)")
                return
            eof, extra = drain_until_eof(sock, buf, 5.0)
            if not eof:
                fail("erase-fail: link still open after the erase (must reboot anyway)")
                return
            faults = [codec.fault_decode(f.body) for f in extra
                      if f.msg_id == int(codec.MsgId.FAULT)]
            if not faults or not faults[0].latched_mask & CODE6_BIT:
                fail("erase-fail: no boot FAULT push latching code 6 before the sever")

            # Reconnected: code 6 latched, fw_fault set, NVM_ERROR clear.
            sock.close()
            sock = sim_connect(proc, port)
            buf = bytearray()
            do_hello(sock, buf, "sim-erase-fail1!")
            f = fault_masks(sock, buf, 3, "erase-fail")
            if f is None:
                return
            if not f.latched_mask & CODE6_BIT:
                fail(f"erase-fail: latched mask {f.latched_mask:#06x} lacks code 6 bit")
            if f.latched_mask & WDT_BIT:
                fail("erase-fail: wdt_reset latched — the erase failure must own the boot")
            st = next_status(sock, buf, 2.0)
            if st is None:
                fail("erase-fail: no STATUS after the erase-failure boot")
            else:
                if not st.flags & int(codec.StatusFlag.FW_FAULT):
                    fail(f"erase-fail: STATUS fw_fault clear: {st.flags:#06x}")
                if st.flags & int(codec.StatusFlag.NVM_ERROR):
                    fail(f"erase-fail: STATUS NVM_ERROR set: {st.flags:#06x}")

            # RESET clears the §5 RESET-only latch (clean boot, silent).
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.RESET), 4,
                codec.reset_encode(codec.ResetFields(magic=codec.RESET_MAGIC))))
            if next_frame_of(sock, buf, {ACK}, RECV_TIMEOUT_S) is None:
                fail("erase-fail: no ACK for the recovery RESET")
                return
            eof, extra = drain_until_eof(sock, buf, 3.0)
            if not eof:
                fail("erase-fail: RESET did not reboot")
                return
            sock.close()
            sock = sim_connect(proc, port)
            buf = bytearray()
            do_hello(sock, buf, "sim-erase-fail2!")
            f = fault_masks(sock, buf, 5, "erase-fail")
            if f is not None and (f.active_mask or f.latched_mask):
                fail(f"erase-fail: RESET did not clear the latch: "
                     f"{f.active_mask:#06x}/{f.latched_mask:#06x}")

            # Re-erase recovers (the injected failure was one-shot): ACK,
            # clean reboot, zero masks.
            sock.sendall(codec.frame_encode(
                ERASE, 6, codec.nvm_erase_encode(codec.NvmEraseFields(
                    magic=codec.NVM_ERASE_MAGIC))))
            if next_frame_of(sock, buf, {ACK}, 2.0) is None:
                fail("erase-fail: re-erase not ACKed")
                return
            eof, extra = drain_until_eof(sock, buf, 5.0)
            if not eof:
                fail("erase-fail: re-erase did not reboot")
                return
            if any(f.msg_id == int(codec.MsgId.FAULT) for f in extra):
                fail("erase-fail: the recovered erase pushed a FAULT")
            sock.close()
            sock = sim_connect(proc, port)
            buf = bytearray()
            do_hello(sock, buf, "sim-erase-fail3!")
            f = fault_masks(sock, buf, 7, "erase-fail")
            if f is not None and (f.active_mask or f.latched_mask):
                fail(f"erase-fail: masks after recovery: {f.active_mask:#06x}/"
                     f"{f.latched_mask:#06x}")
        finally:
            sock.close()
    finally:
        sim_kill(proc)


def smoke_reset_mid_commit(fi_binary: str, nvm_path: str) -> None:
    """C21/ADR-0034 deferral over the wire (bead arlobot-5l1): a RESET
    arrives while a CAL_WRITE_TABLE commit blocks the superloop
    (ARLO_SIM_NVM_ROW_DELAY_MS=20 → ~200 ms). The RESET is DEFERRED —
    never NACK(BUSY) — answered in arrival order after the commit's ACK,
    then acted on once both ACKs are fully transmitted (the reboot
    follows the second ACK). Assert: ACK(CAL) → ACK(RESET) → EOF, no
    NACK anywhere."""
    ACK, NACK = int(codec.MsgId.ACK), int(codec.MsgId.NACK)
    CAL = int(codec.MsgId.CAL_WRITE_TABLE)
    RESET = int(codec.MsgId.RESET)
    proc, port = sim_spawn(fi_binary, nvm_path, {"ARLO_SIM_NVM_ROW_DELAY_MS": "20"})
    try:
        sock = sim_connect(proc, port)
        buf = bytearray()
        try:
            do_hello(sock, buf, "sim-midcommit!!!")
            burst = (codec.frame_encode(CAL, 2,
                        codec.cal_write_table_encode(valid_cal_fields()))
                     + codec.frame_encode(RESET, 3,
                        codec.reset_encode(codec.ResetFields(magic=codec.RESET_MAGIC))))
            sock.sendall(burst)  # both frames land while the commit blocks

            replies = []
            for _ in range(2):
                fr = next_frame_of(sock, buf, {ACK, NACK}, 1.5)
                if fr is None:
                    break
                replies.append(fr)
            if len(replies) != 2:
                fail(f"mid-commit RESET: expected 2 replies, got {len(replies)}")
            if any(f.msg_id == NACK for f in replies):
                fail("mid-commit RESET: a deferral was NACKed (must be deferred, "
                     "never BUSY)")
            elif len(replies) == 2:
                a0, a1 = codec.ack_decode(replies[0].body), codec.ack_decode(replies[1].body)
                if a0.ref_id != CAL or a0.ref_seq != 2:
                    fail(f"mid-commit RESET: first ACK ref {a0.ref_id:#04x}/{a0.ref_seq} "
                         f"!= {CAL:#04x}/2 (arrival order)")
                if a1.ref_id != RESET or a1.ref_seq != 3:
                    fail(f"mid-commit RESET: second ACK ref {a1.ref_id:#04x}/{a1.ref_seq} "
                         f"!= {RESET:#04x}/3")
            eof, _ = drain_until_eof(sock, buf, 3.0)
            if not eof:
                fail("mid-commit RESET: no reboot after both ACKs drained")
                return
            sock.close()
            sock = sim_connect(proc, port)
            buf = bytearray()
            do_hello(sock, buf, "sim-midcommit2!!")  # the rebooted sim re-HELLOs
        finally:
            sock.close()
    finally:
        sim_kill(proc)


def smoke_nvm_erase_wdt_feed(fi_binary: str, nvm_path: str) -> None:
    """S18 (bead arlobot-5l1, ADR-0031): NVM_ERASE at worst-case row
    timing — 64 rows × 20 ms ≈ 1.3 s ≫ the 200 ms sim WDT window. The
    core's per-row feed hook (the sim ops table binds feed → wdt_feed) is
    what keeps the watchdog quiet across the blocking erase: the erase
    completes, the sim reboots cleanly, and the reconnected sim reports
    zero masks — no wdt_reset latch, no erase fault."""
    ACK = int(codec.MsgId.ACK)
    ERASE = int(codec.MsgId.NVM_ERASE)
    proc, port = sim_spawn(fi_binary, nvm_path, {"ARLO_SIM_NVM_ROW_DELAY_MS": "20"})
    try:
        sock = sim_connect(proc, port)
        buf = bytearray()
        try:
            do_hello(sock, buf, "sim-s18-feed!!!!")
            t0 = time.monotonic()
            sock.sendall(codec.frame_encode(
                ERASE, 2, codec.nvm_erase_encode(codec.NvmEraseFields(
                    magic=codec.NVM_ERASE_MAGIC))))
            if next_frame_of(sock, buf, {ACK}, 2.0) is None:
                fail("S18 feed: no ACK for the erase")
                return
            # 64 rows × 20 ms injected latency ≈ 1.28 s, plus slack.
            eof, extra = drain_until_eof(sock, buf, 6.0)
            erase_s = time.monotonic() - t0
            if not eof:
                fail("S18 feed: link still open after the erase")
                return
            if erase_s < 0.5:
                fail(f"S18 feed: erase took only {erase_s:.2f} s — the row-delay "
                     "injection did not fire (the test would prove nothing)")
            if any(f.msg_id == int(codec.MsgId.FAULT) for f in extra):
                fail("S18 feed: a FAULT push arrived — the WDT fired mid-erase")
            sock.close()
            sock = sim_connect(proc, port)
            buf = bytearray()
            do_hello(sock, buf, "sim-s18-feed2!!!")
            f = fault_masks(sock, buf, 3, "S18 feed")
            if f is not None and (f.active_mask or f.latched_mask):
                fail(f"S18 feed: masks {f.active_mask:#06x}/{f.latched_mask:#06x} "
                     "not zero — the per-row feed failed to hold the WDT")
            st = next_status(sock, buf, 2.0)
            if st is not None and st.flags & int(codec.StatusFlag.FW_FAULT):
                fail(f"S18 feed: STATUS fw_fault set: {st.flags:#06x}")
        finally:
            sock.close()
    finally:
        sim_kill(proc)


def smoke_nvm_erase_unfed_control(fi_binary: str, nvm_path: str) -> None:
    """S18 negative control (bead arlobot-5l1, ADR-0031): the same erase
    at the same row timing, but ARLO_SIM_NVM_NO_FEED=1 gates the ops feed
    hook off. The unfed 1.3 s erase must trip the 200 ms sim WDT: the
    watchdog cause outranks the command cause, so the boot latches
    wdt_reset (code 2 → mask bit 1) — proving the per-row feed hook, not
    luck, is what holds the watchdog in the fed case."""
    ACK = int(codec.MsgId.ACK)
    ERASE = int(codec.MsgId.NVM_ERASE)
    WDT_BIT = 0x02  # code 2 wdt_reset → mask bit 1
    proc, port = sim_spawn(fi_binary, nvm_path, {
        "ARLO_SIM_NVM_ROW_DELAY_MS": "20", "ARLO_SIM_NVM_NO_FEED": "1"})
    try:
        sock = sim_connect(proc, port)
        buf = bytearray()
        try:
            do_hello(sock, buf, "sim-s18-nofed!!!")
            sock.sendall(codec.frame_encode(
                ERASE, 2, codec.nvm_erase_encode(codec.NvmEraseFields(
                    magic=codec.NVM_ERASE_MAGIC))))
            if next_frame_of(sock, buf, {ACK}, 2.0) is None:
                fail("S18 unfed: no ACK (the ACK still precedes the erase)")
                return
            eof, extra = drain_until_eof(sock, buf, 6.0)
            if not eof:
                fail("S18 unfed: link still open after the erase")
                return
            faults = [codec.fault_decode(f.body) for f in extra
                      if f.msg_id == int(codec.MsgId.FAULT)]
            if not faults or not faults[0].latched_mask & WDT_BIT:
                fail("S18 unfed: the unfed erase did not trip the WDT — the "
                     "control case proves nothing")
            sock.close()
            sock = sim_connect(proc, port)
            buf = bytearray()
            do_hello(sock, buf, "sim-s18-nofed2!!")
            f = fault_masks(sock, buf, 3, "S18 unfed")
            if f is None:
                return
            if not f.latched_mask & WDT_BIT:
                fail(f"S18 unfed: latched mask {f.latched_mask:#06x} lacks wdt_reset")
            st = next_status(sock, buf, 2.0)
            if st is not None and not st.flags & int(codec.StatusFlag.FW_FAULT):
                fail(f"S18 unfed: STATUS fw_fault clear: {st.flags:#06x}")
        finally:
            sock.close()
    finally:
        sim_kill(proc)


def smoke_enc_spike(binary: str, nvm_path: str) -> None:
    """S9 (bead arlobot-x85.7.3.2, E6-iii-b) — single encoder spike on the
    fi build: ARLO_SIM_ENC_SPIKE_* arms one +1000-count jump on the left
    plant encoder, so that tick's delta reads 50 000 cps (> 8000 cap,
    safety-v0 §6). The monitor substitutes the previous rate: enc_spike_count
    increments (observable via FAULT_GET), both masks stay zero, event_count
    stays 0, no event FAULT push arrives, STATUS bit9 stays clear, and the
    ENCODERS/ODOM streams keep advancing in the commanded direction (motion
    unaffected)."""
    port = free_port()
    env = dict(os.environ, ARLO_SIM_ENC_SPIKE_AFTER_MS="400",
               ARLO_SIM_ENC_SPIKE_TICKS="1")
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env,
    )
    seq = 10
    ENC_ID = int(codec.MsgId.ENCODERS)
    ODOM_ID = int(codec.MsgId.ODOM)
    FAULT_ID = int(codec.MsgId.FAULT)
    ACK_ID = int(codec.MsgId.ACK)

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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-s9!!!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("S9: expected HELLO_ACK")
                return

            # ENCODERS stream on + PID forward command, so "motion
            # unaffected" is observable on the wire.
            send(int(codec.MsgId.CFG_SET),
                 codec.cfg_set_encode(codec.CfgSetFields(
                     key=int(codec.ConfigKeyId.TELEM_ENC_HZ), value=50.0)))
            if next_frame_of(sock, buf, {ACK_ID}, RECV_TIMEOUT_S) is None:
                fail("S9: CFG_SET telem.enc_hz was not ACKed")
                return
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            st = next_status(sock, buf, 2.0)
            if st is None or st.mode != int(codec.Mode.PID):
                fail(f"S9: PID entry not observed: {st}")
                return
            cmd = codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=0.3, w_rad_s=0.0))
            send(int(codec.MsgId.CMD_VEL), cmd)

            # Drain ~1.5 s across the spike (~400 ms after boot): STATUS
            # keeps flowing and NO FAULT frame may arrive (no mask change).
            saw_status = False
            end = time.monotonic() + 1.5
            next_refresh = time.monotonic() + 0.5
            while time.monotonic() < end:
                sock.settimeout(0.3)
                try:
                    fr = read_frame(sock, buf)
                except (TimeoutError, OSError):
                    continue
                if fr.msg_id == int(codec.MsgId.STATUS):
                    saw_status = True
                elif fr.msg_id == FAULT_ID:
                    f0 = codec.fault_decode(fr.body)
                    fail(f"S9: event FAULT push for a substituted spike: "
                         f"masks {f0.active_mask:#06x}/{f0.latched_mask:#06x}")
                    break
                if time.monotonic() >= next_refresh:
                    send(int(codec.MsgId.CMD_VEL), cmd)
                    next_refresh = time.monotonic() + 0.5
            if not saw_status:
                fail("S9: no STATUS during the spike window")

            # FAULT_GET: the spike is counted, but nothing faulted.
            send(int(codec.MsgId.FAULT_GET), b"")
            fr = next_frame_of(sock, buf, {FAULT_ID}, RECV_TIMEOUT_S)
            if fr is None:
                fail("S9: no FAULT reply to FAULT_GET")
            else:
                f = codec.fault_decode(fr.body)
                if f.enc_spike_count < 1:
                    fail(f"S9: enc_spike_count {f.enc_spike_count} after the spike (want >= 1)")
                if f.active_mask != 0 or f.latched_mask != 0:
                    fail(f"S9: masks {f.active_mask:#06x}/{f.latched_mask:#06x} not zero "
                         "after a substituted spike")
                if f.event_count != 0:
                    fail(f"S9: event_count {f.event_count} != 0 (no fault may latch)")

            st = next_status(sock, buf, 2.0)
            if st is None:
                fail("S9: no STATUS after FAULT_GET")
            elif st.flags & int(codec.StatusFlag.FW_FAULT):
                fail(f"S9: STATUS fw_fault bit9 set after a substituted spike: {st.flags:#06x}")

            # Motion unaffected: over a 1 s window both plant encoders and
            # the odometer keep advancing forward (the spike is substituted
            # out of the feedback path; the plant count jump itself is a
            # one-shot offset, not a rate).
            first = next_frame_of(sock, buf, {ENC_ID}, RECV_TIMEOUT_S)
            if first is None:
                fail("S9: no ENCODERS frame after enabling telem.enc_hz")
                return
            e0 = codec.encoders_decode(first.body)
            window_end = time.monotonic() + 1.0
            last = e0
            odom_fr = None
            while time.monotonic() < window_end:
                fr = next_frame_of(sock, buf, {ENC_ID, ODOM_ID}, 1.0)
                if fr is None:
                    break
                if fr.msg_id == ENC_ID:
                    last = codec.encoders_decode(fr.body)
                elif odom_fr is None:
                    odom_fr = codec.odom_decode(fr.body)
                if time.monotonic() >= next_refresh:
                    send(int(codec.MsgId.CMD_VEL), cmd)
                    next_refresh = time.monotonic() + 0.5
            if last.enc_l <= e0.enc_l or last.enc_r <= e0.enc_r:
                fail(f"S9: encoders stopped advancing after the spike: "
                     f"dEnc=({last.enc_l - e0.enc_l}, {last.enc_r - e0.enc_r})")
            if odom_fr is None:
                fail("S9: no ODOM frame arrived (telem.odom_hz default 50)")
            elif odom_fr.v <= 0.15:
                fail(f"S9: ODOM v {odom_fr.v} does not reflect the 0.3 m/s command "
                     "(motion was affected by the substituted spike)")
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


def smoke_enc_implausible_run(binary: str, nvm_path: str) -> None:
    """S10 (bead arlobot-x85.7.3.2, E6-iii-b) — sustained implausible
    encoder run on the fi build: 6 consecutive spiked ticks drive the
    5-consecutive-sample rule (safety-v0 §6): encoder_implausible (mask bit
    3 = 0x0008) latches active+latched with exactly one event FAULT push
    carrying the bit active (the recovery push clears only active), the
    latched fault forces IDLE (from PID), STATUS bit9 sets, and mode entry
    is blocked with NACK(FW_FAULT=11)."""
    port = free_port()
    env = dict(os.environ, ARLO_SIM_ENC_SPIKE_AFTER_MS="400",
               ARLO_SIM_ENC_SPIKE_TICKS="6")
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env,
    )
    seq = 10
    IMPLAUSIBLE = 0x0008  # taxonomy code 4 -> mask bit 3 (safety-v0 §5)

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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-s10!!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("S10: expected HELLO_ACK")
                return

            # Enter PID first so the forced IDLE on latch is observable.
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.ACK), int(codec.MsgId.NACK)},
                               RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != int(codec.MsgId.ACK):
                fail(f"S10: SET_MODE(PID) not ACKed before the injection: {fr}")
                return
            st = next_status(sock, buf, 2.0)
            if st is None or st.mode != int(codec.Mode.PID):
                fail(f"S10: PID mode not observed before the injection: {st}")

            # The spike run fires ~400 ms after boot: the latch push is the
            # first FAULT frame with encoder_implausible active.
            latch = None
            end = time.monotonic() + 5.0
            while time.monotonic() < end and latch is None:
                sock.settimeout(0.5)
                try:
                    fr = read_frame(sock, buf)
                except (TimeoutError, OSError):
                    continue
                if fr.msg_id == int(codec.MsgId.FAULT):
                    f = codec.fault_decode(fr.body)
                    if f.active_mask & IMPLAUSIBLE:
                        latch = f
            if latch is None:
                fail("S10: no event FAULT frame with encoder_implausible active after the run")
            elif not latch.latched_mask & IMPLAUSIBLE:
                fail(f"S10: latch push lacks the latched bit: {latch.latched_mask:#06x}")
            elif latch.event_count != 1:
                fail(f"S10: event_count {latch.event_count} != 1 on the latch push")

            # Recovery: the run break clears active (a second push with
            # active=0 is protocol-correct, §5.1) but the bit must never
            # go active again — exactly one active FAULT push total.
            end = time.monotonic() + 1.0
            while time.monotonic() < end:
                sock.settimeout(0.3)
                try:
                    fr = read_frame(sock, buf)
                except (TimeoutError, OSError):
                    continue
                if fr.msg_id == int(codec.MsgId.FAULT):
                    f = codec.fault_decode(fr.body)
                    if f.active_mask & IMPLAUSIBLE:
                        fail("S10: a second FAULT push re-activated encoder_implausible")
                    elif not f.latched_mask & IMPLAUSIBLE:
                        fail(f"S10: recovery push lost the latched bit: {f.latched_mask:#06x}")

            # FAULT_GET: the latch persists (latched bit, event_count 1)
            # and the six substituted samples are counted.
            send(int(codec.MsgId.FAULT_GET), b"")
            fr = next_frame_of(sock, buf, {int(codec.MsgId.FAULT)}, RECV_TIMEOUT_S)
            if fr is None:
                fail("S10: no FAULT reply to FAULT_GET")
            else:
                f = codec.fault_decode(fr.body)
                if not f.latched_mask & IMPLAUSIBLE:
                    fail(f"S10: FAULT_GET latched_mask {f.latched_mask:#06x} "
                         "lacks encoder_implausible")
                if f.event_count != 1:
                    fail(f"S10: FAULT_GET event_count {f.event_count} != 1")
                if f.enc_spike_count < 5:
                    fail(f"S10: FAULT_GET enc_spike_count {f.enc_spike_count} < 5")

            # Forced IDLE + STATUS bit9 (fw_fault), then NACK(FW_FAULT).
            idle = None
            end = time.monotonic() + 2.0
            while time.monotonic() < end and idle is None:
                st = next_status(sock, buf, 0.5)
                if st is not None and st.mode == int(codec.Mode.IDLE):
                    idle = st
            if idle is None:
                fail("S10: mode did not fall to IDLE after the encoder_implausible latch")
            elif not idle.flags & int(codec.StatusFlag.FW_FAULT):
                fail(f"S10: STATUS fw_fault bit9 not set: {idle.flags:#06x}")
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.ACK), int(codec.MsgId.NACK)},
                               RECV_TIMEOUT_S)
            if fr is None:
                fail("S10: no reply to SET_MODE(PID) after the latch")
            elif fr.msg_id == int(codec.MsgId.NACK):
                n = codec.nack_decode(fr.body)
                if n.err_code != int(codec.NackCode.FW_FAULT):
                    fail(f"S10: SET_MODE(PID) NACK err {n.err_code} != FW_FAULT (11)")
            else:
                fail("S10: SET_MODE(PID) was ACKed despite the latched encoder_implausible")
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


def smoke_boot_hard_fault(binary: str, nvm_path: str) -> None:
    """S6 (bead arlobot-x85.7.3.2, E6-iii-b) — hard-fault marker at boot on
    the fi build: ARLO_SIM_BOOT_FAULT=hard_fault models the .noinit marker
    (safety-v0 §2): the boot path latches hard_fault (code 3 -> mask bit 2
    = 0x0004, active+latched), reports it via a FAULT frame once a client
    connects, keeps the sim IDLE with STATUS bit9 set, and blocks mode
    entry with NACK(FW_FAULT=11)."""
    port = free_port()
    env = dict(os.environ, ARLO_SIM_BOOT_FAULT="hard_fault")
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env,
    )
    HARD_FAULT = 0x0004  # taxonomy code 3 -> mask bit 2 (safety-v0 §5)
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

            # The boot-latched fault is reported on the wire as soon as a
            # link exists — before HELLO (the report belongs to the boot).
            fault = None
            end = time.monotonic() + 5.0
            while time.monotonic() < end and fault is None:
                fr = read_frame(sock, buf)
                if fr.msg_id == int(codec.MsgId.FAULT):
                    fault = codec.fault_decode(fr.body)
            if fault is None:
                fail("S6: no connect-pushed FAULT frame for the boot hard_fault marker")
            elif not (fault.active_mask & HARD_FAULT and fault.latched_mask & HARD_FAULT):
                fail(f"S6: FAULT masks {fault.active_mask:#06x}/{fault.latched_mask:#06x} "
                     "lack hard_fault (0x0004)")

            # Normal session boot on top of the latched fault: IDLE + bit9.
            hello = codec.hello_encode(
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-s6!!!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("S6: expected HELLO_ACK")
                return
            st = next_status(sock, buf, 2.0)
            if st is None:
                fail("S6: no STATUS after HELLO")
            elif st.mode != int(codec.Mode.IDLE) or not st.flags & int(codec.StatusFlag.FW_FAULT):
                fail(f"S6: boot state not IDLE+bit9 with the hard_fault marker: "
                     f"mode={st.mode} flags={st.flags:#06x}")

            # Mode entry is blocked until a RESET reboot (safety-v0 §5).
            sock.sendall(codec.frame_encode(
                int(codec.MsgId.SET_MODE), 3,
                codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID)))))
            fr = next_frame_of(sock, buf, {int(codec.MsgId.ACK), int(codec.MsgId.NACK)},
                               RECV_TIMEOUT_S)
            if fr is None:
                fail("S6: no reply to SET_MODE(PID) with the boot hard_fault")
            elif fr.msg_id == int(codec.MsgId.NACK):
                n = codec.nack_decode(fr.body)
                if n.err_code != int(codec.NackCode.FW_FAULT):
                    fail(f"S6: SET_MODE(PID) NACK err {n.err_code} != FW_FAULT (11)")
            else:
                fail("S6: SET_MODE(PID) was ACKed despite the latched hard_fault")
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


def smoke_cmd_nan_timeout(binary: str, nvm_path: str) -> None:
    """S11 (bead arlobot-x85.7.3.2, E6-iii-b) — CMD_VEL NaN/inf guard as
    pure wire behavior (no injection; runs on either binary): a NaN and an
    +inf CMD_VEL are each NACK(BAD_PAYLOAD) and counted (FAULT_GET
    cmd_reject_count), the stored command is untouched so cmd_age_ms keeps
    growing, and the 2 s command watchdog still fires (timeout flag, ramp
    down to IDLE with cmd_age_ms = 0xFFFF)."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    seq = 10
    ACK_ID = int(codec.MsgId.ACK)
    NACK_ID = int(codec.MsgId.NACK)
    REPLY_IDS = {ACK_ID, NACK_ID}

    def send(msg_id: int, body: bytes) -> int:
        nonlocal seq
        sock.sendall(codec.frame_encode(msg_id, seq, body))
        used = seq
        seq += 1
        return used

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
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-s11!!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("S11: expected HELLO_ACK")
                return

            # PID entry + one valid command: this is the command the 2 s
            # watchdog must time out (the rejects must not refresh it).
            send(int(codec.MsgId.SET_MODE),
                 codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != ACK_ID:
                fail(f"S11: SET_MODE(PID) not ACKed: {fr}")
                return
            send(int(codec.MsgId.CMD_VEL),
                 codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=0.3, w_rad_s=0.0)))
            fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
            if fr is None or fr.msg_id != ACK_ID:
                fail(f"S11: valid CMD_VEL not ACKed: {fr}")
                return

            # NaN then +inf (little-endian f32 per the frozen codec): each
            # NACK(BAD_PAYLOAD), each counted (§7 command guard).
            for label, bad in (("NaN", float("nan")), ("+inf", float("inf"))):
                send(int(codec.MsgId.CMD_VEL),
                     codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=bad, w_rad_s=0.0)))
                fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
                if fr is None:
                    fail(f"S11: no reply to the {label} CMD_VEL")
                elif fr.msg_id == ACK_ID:
                    fail(f"S11: {label} CMD_VEL was ACKed (must NACK(BAD_PAYLOAD))")
                else:
                    n = codec.nack_decode(fr.body)
                    if n.err_code != int(codec.NackCode.BAD_PAYLOAD):
                        fail(f"S11: {label} CMD_VEL NACK err {n.err_code} != BAD_PAYLOAD (2)")

            # FAULT_GET: both rejects are counted; nothing faulted.
            send(int(codec.MsgId.FAULT_GET), b"")
            fr = next_frame_of(sock, buf, {int(codec.MsgId.FAULT)}, RECV_TIMEOUT_S)
            if fr is None:
                fail("S11: no FAULT reply to FAULT_GET")
            else:
                f = codec.fault_decode(fr.body)
                if f.cmd_reject_count < 2:
                    fail(f"S11: cmd_reject_count {f.cmd_reject_count} after two rejects "
                         "(want >= 2)")
                if f.active_mask != 0 or f.latched_mask != 0:
                    fail(f"S11: masks {f.active_mask:#06x}/{f.latched_mask:#06x} not zero "
                         "(payload rejects are not faults)")

            # The rejects did NOT refresh the command: cmd_age_ms keeps
            # growing across ~1 s of STATUS frames.
            ages: list[int] = []
            end = time.monotonic() + 1.0
            while time.monotonic() < end and len(ages) < 4:
                st = next_status(sock, buf, 1.0)
                if st is None:
                    break
                ages.append(st.cmd_age_ms)
            if len(ages) < 2:
                fail(f"S11: too few STATUS frames to compare cmd_age_ms: {ages}")
            elif any(b <= a for a, b in zip(ages, ages[1:])):
                fail(f"S11: cmd_age_ms not strictly growing after the rejects: {ages}")

            # The 2 s command watchdog still fires on the rejected host:
            # timeout flag observed, then the ramp ends in IDLE with the
            # command aged out (0xFFFF).
            saw_timeout = False
            done = None
            end = time.monotonic() + 4.0
            while time.monotonic() < end:
                st = next_status(sock, buf, 1.0)
                if st is None:
                    break
                if st.flags & 0x0002:
                    saw_timeout = True
                if saw_timeout and st.mode == int(codec.Mode.IDLE) and st.cmd_age_ms == 0xFFFF:
                    done = st
                    break
            if not saw_timeout:
                fail("S11: cmd_timeout STATUS bit never set after the NaN/inf flood")
            if done is None:
                fail("S11: the command watchdog did not end in IDLE with cmd_age_ms 0xFFFF")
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


def smoke_estop_slice(binary: str, nvm_path: str) -> None:
    """Z1 M1 vertical slice over the raw wire (bead arlobot-jk6.1): the
    frozen acceptance sequence in ONE session — HELLO -> STATUS stream ->
    SET_MODE(PID) -> CMD_VEL (ramp observed) -> ESTOP (ACK, forced IDLE,
    relay cut, ESTOP_LATCHED flag) -> mode entry blocked with
    NACK(ESTOP_ACTIVE) -> wrong-magic ESTOP_CLEAR NACK(BAD_PAYLOAD) with
    the latch held -> ESTOP_CLEAR (magic 0x53544F50) releases the latch
    and PID re-entry is accepted again (§5.2 v0.2)."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    seq = 10
    ACK_ID = int(codec.MsgId.ACK)
    NACK_ID = int(codec.MsgId.NACK)
    REPLY_IDS = {ACK_ID, NACK_ID}
    ESTOP_FLAG = int(codec.StatusFlag.ESTOP_LATCHED)
    RELAY_FLAG = int(codec.StatusFlag.MOTOR_RELAY_ON)
    PID_FLAG = int(codec.StatusFlag.PID_ENABLED)

    def send(msg_id: int, body: bytes) -> int:
        nonlocal seq
        sock.sendall(codec.frame_encode(msg_id, seq, body))
        used = seq
        seq += 1
        return used

    def check_ack(label: str, ref_id: int, ref_seq: int) -> None:
        fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
        if fr is None:
            fail(f"estop: {label}: no ACK/NACK arrived")
        elif fr.msg_id == NACK_ID:
            n = codec.nack_decode(fr.body)
            fail(f"estop: {label}: expected ACK, got NACK err={n.err_code}")
        else:
            a = codec.ack_decode(fr.body)
            if a.ref_id != ref_id or a.ref_seq != ref_seq:
                fail(f"estop: {label}: ACK ref {a.ref_id:#04x}/{a.ref_seq} "
                     f"!= {ref_id:#04x}/{ref_seq}")

    def check_nack(label: str, ref_id: int, ref_seq: int, err: int) -> None:
        fr = next_frame_of(sock, buf, REPLY_IDS, RECV_TIMEOUT_S)
        if fr is None:
            fail(f"estop: {label}: no ACK/NACK arrived")
        elif fr.msg_id == ACK_ID:
            fail(f"estop: {label}: expected NACK({err}), got ACK")
        else:
            n = codec.nack_decode(fr.body)
            if n.ref_id != ref_id or n.ref_seq != ref_seq or n.err_code != err:
                fail(f"estop: {label}: got NACK ref {n.ref_id:#04x}/{n.ref_seq} "
                     f"err={n.err_code}, expected ref {ref_id:#04x}/{ref_seq} err={err}")

    def await_status(pred, deadline_s: float = 2.0):
        end = time.monotonic() + deadline_s
        while time.monotonic() < end:
            st = next_status(sock, buf, min(1.0, max(0.05, end - time.monotonic())))
            if st is not None and pred(st):
                return st
        return None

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

            # 1. HELLO -> HELLO_ACK.
            hello = codec.hello_encode(
                codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id="sim-smoke-z1!!!!")
            )
            sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), 1, hello))
            if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                fail("estop: expected HELLO_ACK")
                return

            # 2. STATUS stream: three consecutive packet numbers.
            pkt: int | None = None
            for i in range(3):
                st = next_status(sock, buf, 2.0)
                if st is None:
                    fail(f"estop: STATUS frame {i + 1} did not arrive")
                    return
                if pkt is not None and st.packet_number != pkt + 1:
                    fail(f"estop: STATUS packet_number {st.packet_number} after {pkt}")
                pkt = st.packet_number

            # 3. SET_MODE(PID) -> ACK + PID observed on the stream.
            ref = send(int(codec.MsgId.SET_MODE),
                       codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            check_ack("SET_MODE(PID)", int(codec.MsgId.SET_MODE), ref)
            st = await_status(
                lambda s: s.mode == int(codec.Mode.PID) and s.flags & PID_FLAG)
            if st is None:
                fail("estop: PID entry not observed (mode/pid_enabled)")
                return

            # 4. CMD_VEL -> ACK + the limiter ramps v_cmd toward the target.
            ref = send(int(codec.MsgId.CMD_VEL),
                       codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=0.3, w_rad_s=0.0)))
            check_ack("CMD_VEL", int(codec.MsgId.CMD_VEL), ref)
            st = await_status(lambda s: s.v_cmd > 0.2)
            if st is None:
                fail("estop: v_cmd never ramped after CMD_VEL")

            # 5. ESTOP -> ACK; forced IDLE, relay cut, latch flag set (§5.2).
            ref = send(int(codec.MsgId.ESTOP), codec.estop_encode(codec.EstopFields()))
            check_ack("ESTOP", int(codec.MsgId.ESTOP), ref)
            st = await_status(
                lambda s: s.mode == int(codec.Mode.IDLE)
                and s.flags & ESTOP_FLAG
                and not s.flags & RELAY_FLAG)
            if st is None:
                fail("estop: ESTOP did not produce IDLE + ESTOP_LATCHED + relay off")

            # 6. Mode entry is blocked while latched: NACK(ESTOP_ACTIVE=4).
            ref = send(int(codec.MsgId.SET_MODE),
                       codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            check_nack("SET_MODE(PID) while latched", int(codec.MsgId.SET_MODE), ref,
                       int(codec.NackCode.ESTOP_ACTIVE))

            # 7. Wrong-magic ESTOP_CLEAR -> NACK(BAD_PAYLOAD), latch held.
            ref = send(int(codec.MsgId.ESTOP_CLEAR),
                       codec.estop_clear_encode(codec.EstopClearFields(magic=0x00000000)))
            check_nack("ESTOP_CLEAR bad magic", int(codec.MsgId.ESTOP_CLEAR), ref,
                       int(codec.NackCode.BAD_PAYLOAD))
            st = await_status(lambda s: bool(s.flags & ESTOP_FLAG), 1.0)
            if st is None:
                fail("estop: latch flag dropped after the wrong-magic clear")

            # 8. ESTOP_CLEAR (magic) -> ACK + latch flag drops on the stream.
            ref = send(int(codec.MsgId.ESTOP_CLEAR), codec.estop_clear_encode(
                codec.EstopClearFields(magic=int(codec.ESTOP_CLEAR_MAGIC))))
            check_ack("ESTOP_CLEAR", int(codec.MsgId.ESTOP_CLEAR), ref)
            st = await_status(lambda s: not s.flags & ESTOP_FLAG)
            if st is None:
                fail("estop: ESTOP_LATCHED flag still set after ESTOP_CLEAR")

            # 9. PID re-entry is accepted again (then back to IDLE, hygiene).
            ref = send(int(codec.MsgId.SET_MODE),
                       codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))))
            check_ack("SET_MODE(PID) after clear", int(codec.MsgId.SET_MODE), ref)
            ref = send(int(codec.MsgId.SET_MODE),
                       codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.IDLE))))
            check_ack("SET_MODE(IDLE)", int(codec.MsgId.SET_MODE), ref)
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


def smoke_cli_slice(binary: str, nvm_path: str) -> None:
    """Z1 M1 vertical slice through the operator CLI (bead arlobot-jk6.1):
    launch the sim, then drive the committed `arlo` CLI as a SUBPROCESS
    (no CLI internals imported) through the acceptance sequence — hello ->
    status stream -> mode pid -> cmd (CMD_VEL) -> estop -> estop-clear —
    asserting each verb's exit class and key output. Every verb opens a
    fresh HELLO-gated session, so the ESTOP latch's cross-session
    persistence is proven between verbs: `arlo mode pid` exits 4
    (NACK(ESTOP_ACTIVE)) after `arlo estop` and 0 again after
    `arlo estop-clear`."""
    port = free_port()
    proc = subprocess.Popen(
        [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    arlo = shutil.which("arlo")
    base = [arlo] if arlo else [sys.executable, "-m", "arlobot.cli"]

    def run_cli(label: str, args: list[str], expect_exit: int,
                needles: list[str], lines_with: str | None = None,
                min_lines: int = 1) -> None:
        try:
            # `--port` is a per-verb flag (subparser parents), so it goes
            # after the verb name: `arlo status --port N --count 3`.
            p = subprocess.run([*base, *args, "--port", str(port)],
                               capture_output=True, text=True, timeout=20, check=False)
        except subprocess.TimeoutExpired:
            fail(f"cli: {label}: timed out after 20 s")
            return
        if p.returncode != expect_exit:
            fail(f"cli: {label}: exit {p.returncode}, expected {expect_exit} "
                 f"(stdout={p.stdout.strip()!r} stderr={p.stderr.strip()!r})")
            return
        blob = p.stdout + p.stderr
        for needle in needles:
            if needle not in blob:
                fail(f"cli: {label}: output lacks {needle!r}: {blob.strip()!r}")
        if lines_with is not None:
            n = sum(1 for line in p.stdout.splitlines() if lines_with in line)
            if n < min_lines:
                fail(f"cli: {label}: only {n} line(s) contain {lines_with!r} "
                     f"(want >= {min_lines}): {p.stdout.strip()!r}")

    try:
        # Wait for the listener (same budget as the socket sessions).
        deadline = time.monotonic() + CONNECT_TIMEOUT_S
        up = False
        while time.monotonic() < deadline and not up:
            if proc.poll() is not None:
                raise RuntimeError(f"sim exited early with code {proc.returncode}")
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=1.0):
                    up = True
            except OSError:
                time.sleep(0.05)
        if not up:
            raise RuntimeError("timed out connecting to the sim listener")

        # hello: HELLO gate + board identity (§2).
        run_cli("hello", ["hello"], 0,
                [f"board 0x{SIM_BOARD_ID:08x}", "protocol"])
        # status stream: three STATUS lines (§5.1).
        run_cli("status --count 3", ["status", "--count", "3"], 0, [],
                lines_with="mode=", min_lines=3)
        # mode pid: SET_MODE(PID) accepted (§5.2).
        run_cli("mode pid", ["mode", "pid"], 0, ["set_mode(PID) accepted"])
        # cmd: CMD_VEL in PID, then back to IDLE (design §4.2 hygiene).
        run_cli("cmd 0.2 0.0", ["cmd", "0.2", "0.0"], 0,
                ["cmd_vel v=+0.200", "returned to IDLE"])
        # estop: latch set (§5.2).
        run_cli("estop", ["estop"], 0, ["ESTOP asserted"])
        # The latch survives the session: PID entry is NACK(ESTOP_ACTIVE)
        # -> CLI exit class 4 (cal §9).
        run_cli("mode pid while latched", ["mode", "pid"], 4, ["ESTOP_ACTIVE"])
        # estop-clear: magic clear releases the latch.
        run_cli("estop-clear", ["estop-clear"], 0, ["ESTOP latch cleared"])
        # ...and PID entry works again.
        run_cli("mode pid after clear", ["mode", "pid"], 0,
                ["set_mode(PID) accepted"])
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

    # The E6-iii/E6-iii-b fault injections (S3/S4 loop timing, S9/S10
    # encoder spikes, S6 boot marker) live in the compile-gated faultinj
    # module, so they run against the arlobot_sim_fi twin: pick it up next
    # to the passed binary, or use the passed binary itself when it already
    # is the fi build.
    fi_binary = binary
    if Path(binary).name != "arlobot_sim_fi":
        sibling = Path(binary).with_name("arlobot_sim_fi")
        if sibling.exists():
            fi_binary = str(sibling)
        else:
            fail(f"fault-injection cases: {sibling} not found (build arlobot_sim_fi)")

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
        smoke_ping_watchdog(binary, str(Path(tmp) / "nvm19.bin"))
        smoke_raw_clamp_liveness(binary, str(Path(tmp) / "nvm20.bin"))
        smoke_ping_liveness_e2e(binary, str(Path(tmp) / "nvm27.bin"))
        smoke_tx_backpressure(binary, str(Path(tmp) / "nvm28.bin"))
        smoke_config(binary, str(Path(tmp) / "nvm4.bin"))
        smoke_cfg_persist(binary, tmp)
        smoke_plant(binary, str(Path(tmp) / "nvm5.bin"))
        smoke_fault_query(binary, str(Path(tmp) / "nvm6.bin"))
        smoke_wdt_reset(binary, str(Path(tmp) / "nvm3.bin"))
        smoke_loop_near_miss(fi_binary, str(Path(tmp) / "nvm7.bin"))
        smoke_loop_overrun(fi_binary, str(Path(tmp) / "nvm8.bin"))
        smoke_nvm_commit_latency(fi_binary, str(Path(tmp) / "nvm18.bin"))
        smoke_reset_magic(binary, str(Path(tmp) / "nvm21.bin"))
        smoke_nvm_erase(binary, str(Path(tmp) / "nvm22.bin"))
        smoke_nvm_erase_fail(fi_binary, str(Path(tmp) / "nvm23.bin"))
        smoke_reset_mid_commit(fi_binary, str(Path(tmp) / "nvm24.bin"))
        smoke_nvm_erase_wdt_feed(fi_binary, str(Path(tmp) / "nvm25.bin"))
        smoke_nvm_erase_unfed_control(fi_binary, str(Path(tmp) / "nvm26.bin"))
        smoke_enc_spike(fi_binary, str(Path(tmp) / "nvm9.bin"))
        smoke_enc_implausible_run(fi_binary, str(Path(tmp) / "nvm10.bin"))
        smoke_boot_hard_fault(fi_binary, str(Path(tmp) / "nvm11.bin"))
        smoke_cmd_nan_timeout(binary, str(Path(tmp) / "nvm12.bin"))
        smoke_estop_slice(binary, str(Path(tmp) / "nvm16.bin"))
        smoke_cli_slice(binary, str(Path(tmp) / "nvm17.bin"))

    if failures:
        for line in failures:
            print(f"FAIL: {line}", file=sys.stderr)
        return 1
    print("sim_smoke: PASS (CLI contract + HELLO/PING round trip + config/persist "
          "+ plant + fault cases + Z1 M1 slice over wire and `arlo` CLI)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
