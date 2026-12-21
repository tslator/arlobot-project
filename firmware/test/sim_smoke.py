#!/usr/bin/env python3
"""sim_smoke.py — arlobot_sim loopback smoke test (bead arlobot-v71.1.1, S1-i).

CTest-registered smoke test: launches the built arlobot_sim on a loopback
port, sends framed HELLO and PING over a raw socket, and asserts the
replies are well-formed HELLO_ACK / PONG frames (CRC valid — frame_decode
verifies it). Also asserts the CLI contract: missing --tcp / --nvm-file,
unparseable port/host, and unknown args exit nonzero with a clear message,
plus the nvram §9 file policy at the binary level (T15: missing file ->
created 0x00-filled; wrong size -> refuse start, file untouched).

Usage: python sim_smoke.py /path/to/arlobot_sim
Exit 0 on success, 1 on any failure (each failure prints a line).

Reuses the generated Python codec (host/src/arlobot/gen/codec.py) for
COBS + CRC-16 framing — no hand-rolled framing here.
"""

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

    if failures:
        for line in failures:
            print(f"FAIL: {line}", file=sys.stderr)
        return 1
    print("sim_smoke: PASS (CLI contract + HELLO/PING round trip over loopback)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
