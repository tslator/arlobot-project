#!/usr/bin/env python3
"""test_fi_stall_pin.py — integration check for the plant-stall-only env
pins (bead arlobot-za9, follow-up to arlobot-jk6.2 / cal-capture §10).

The legacy ARLO_SIM_STALL_AFTER_MS hook pins the plant-stall start but
also arms the S5 superloop hang (WDT reset -> link loss -> capture exit 3),
so a seeded plant stall was unreachable. The new pins
ARLO_SIM_STALL_START_MS (0..10000) / ARLO_SIM_STALL_DURATION_MS (0..5000)
pin the faultinj window WITHOUT arming S5. This check proves the S5 leg
end-to-end (the faultinj Unity suite cannot observe main.c's S5 state):

  1. launch arlobot_sim_fi with ONLY the seed + the two new pins set
     (ARLO_SIM_STALL_AFTER_MS explicitly unset),
  2. assert the armed log line reports the pinned window (schedule
     readback: "stalls at 2000 ms for 1500 ms"),
  3. connect a raw TCP client, HELLO, enable the ENCODERS stream, enter
     PID mode with a refreshed forward CMD_VEL, and read frames until
     start + duration + 2 s after boot,
  4. assert the stalled wheel's encoder is frozen inside the pinned window
     and moving again after it (the plant stall really fired),
  5. assert NO FAULT frame (no wdt_reset), the link stays open, PING/PONG
     still works past the window, and the sim process is still alive —
     i.e. no WDT reset, no link drop.

Invalid-value startup refusal is covered by the Unity suite
(test_invalid_pin_values_rejected + arlo_faultinj_stall_pin_check).

Run under pytest (binary from $ARLO_FI_SIM_BIN, else build/arlobot_sim_fi,
skipped when not built) or standalone:

    python test_fi_stall_pin.py /path/to/arlobot_sim_fi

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

import pytest
from arlobot.gen import codec

PROTOCOL_MAJOR = 0  # v0.x line: the sim's firmware major is 0 (§2)
CONNECT_TIMEOUT_S = 10.0
RECV_TIMEOUT_S = 5.0

SEED = "7"
START_MS = 2000
DUR_MS = 1500
# Read until this long after boot (boot-relative, like the pin window):
# the window closes at START_MS + DUR_MS; +2 s proves the link survives.
OBSERVE_S = (START_MS + DUR_MS) / 1000.0 + 2.0

REPO = Path(__file__).resolve().parents[2]


def resolve_binary(argv: list[str] | None = None) -> str:
    if argv:
        return argv[0]
    env = os.environ.get("ARLO_FI_SIM_BIN")
    if env:
        return env
    return str(REPO / "build" / "arlobot_sim_fi")


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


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


def next_frame_of(
    sock: socket.socket, buf: bytearray, want: set[int], deadline_s: float
) -> "codec.Frame | None":
    """Read frames until one has msg_id in `want` (skipping interleaved
    telemetry), or None at the deadline."""
    end = time.monotonic() + deadline_s
    while time.monotonic() < end:
        sock.settimeout(max(0.05, end - time.monotonic()))
        try:
            fr = read_frame(sock, buf)
        except (TimeoutError, OSError):
            return None
        if fr.msg_id in want:
            return fr
    return None


def run_stall_pin_case(binary: str) -> list[str]:
    """Run the pinned-stall scenario; return a list of failure strings."""
    failures: list[str] = []
    port = free_port()
    env = dict(os.environ)
    # The pins must stand alone: make sure the S5-arming legacy var is off.
    env.pop("ARLO_SIM_STALL_AFTER_MS", None)
    env.pop("ARLO_SIM_STALL_TRIGGER_CPS", None)
    env["ARLO_SIM_STALL_SEED"] = SEED
    env["ARLO_SIM_STALL_START_MS"] = str(START_MS)
    env["ARLO_SIM_STALL_DURATION_MS"] = str(DUR_MS)

    enc_id = int(codec.MsgId.ENCODERS)
    fault_id = int(codec.MsgId.FAULT)
    pin_needle = f"stalls at {START_MS} ms for {DUR_MS} ms"
    fired_needle = f"stalled at {START_MS} ms for {DUR_MS} ms"

    with tempfile.TemporaryDirectory() as tmp:
        nvm_path = str(Path(tmp) / "nvm.bin")
        err_path = Path(tmp) / "stderr.log"
        seq = 10
        with open(err_path, "w+") as errlog:
            proc = subprocess.Popen(
                [binary, "--tcp", f"127.0.0.1:{port}", "--nvm-file", nvm_path],
                stdout=subprocess.DEVNULL,
                stderr=errlog,
                env=env,
            )
            t_boot = time.monotonic()
            try:
                deadline = time.monotonic() + CONNECT_TIMEOUT_S
                sock: socket.socket | None = None
                while time.monotonic() < deadline:
                    if proc.poll() is not None:
                        raise RuntimeError(f"sim exited early with code {proc.poll()}")
                    try:
                        sock = socket.create_connection(
                            ("127.0.0.1", port), timeout=RECV_TIMEOUT_S
                        )
                        break
                    except OSError:
                        time.sleep(0.05)
                if sock is None:
                    raise RuntimeError("timed out connecting to the sim listener")
                sock.settimeout(RECV_TIMEOUT_S)
                try:
                    buf = bytearray()
                    hello = codec.hello_encode(
                        codec.HelloFields(
                            major=PROTOCOL_MAJOR, minor=0, host_id="fi-stall-pin!!!!"
                        )
                    )
                    sock.sendall(codec.frame_encode(int(codec.MsgId.HELLO), seq, hello))
                    seq += 1
                    if read_frame(sock, buf).msg_id != int(codec.MsgId.HELLO_ACK):
                        failures.append("pin: expected HELLO_ACK")
                        return failures

                    def send(msg_id: int, body: bytes) -> None:
                        nonlocal seq
                        sock.sendall(codec.frame_encode(msg_id, seq, body))
                        seq += 1

                    # ENCODERS stream on (telem.enc_hz = 50) + PID forward
                    # command, so the stall shows as an encoder freeze.
                    send(
                        int(codec.MsgId.CFG_SET),
                        codec.cfg_set_encode(
                            codec.CfgSetFields(
                                key=int(codec.ConfigKeyId.TELEM_ENC_HZ), value=50.0
                            )
                        ),
                    )
                    send(
                        int(codec.MsgId.SET_MODE),
                        codec.set_mode_encode(
                            codec.SetModeFields(mode=int(codec.Mode.PID))
                        ),
                    )
                    cmd = codec.cmd_vel_encode(
                        codec.CmdVelFields(v_m_s=0.3, w_rad_s=0.0)
                    )
                    send(int(codec.MsgId.CMD_VEL), cmd)

                    # Observe until start + duration + 2 s after boot.
                    enc_samples: list = []
                    next_cmd = time.monotonic() + 0.5
                    while time.monotonic() - t_boot < OBSERVE_S:
                        if proc.poll() is not None:
                            failures.append(
                                f"pin: sim exited during the window (code {proc.poll()})"
                            )
                            return failures
                        fr = next_frame_of(sock, buf, {enc_id, fault_id}, 0.5)
                        if fr is None:
                            continue
                        if fr.msg_id == fault_id:
                            f = codec.fault_decode(fr.body)
                            failures.append(
                                f"pin: unexpected FAULT frame (active {f.active_mask:#06x}, "
                                f"latched {f.latched_mask:#06x}) — S5 must stay unarmed"
                            )
                        elif fr.msg_id == enc_id:
                            enc_samples.append(codec.encoders_decode(fr.body))
                        if time.monotonic() >= next_cmd:
                            send(int(codec.MsgId.CMD_VEL), cmd)
                            next_cmd = time.monotonic() + 0.5

                    # Link still alive past the window: PING -> PONG.
                    send(
                        int(codec.MsgId.PING),
                        codec.ping_encode(codec.PingFields(t_ms=4242)),
                    )
                    if next_frame_of(sock, buf, {int(codec.MsgId.PONG)}, 2.0) is None:
                        failures.append(
                            "pin: no PONG after the pinned window (link lost?)"
                        )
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

        errlog_text = err_path.read_text()

    # Schedule readback: the armed log line carries the pinned window, and
    # the in-window announce proves the stall actually fired there.
    if pin_needle not in errlog_text:
        failures.append(f"pin: armed log lacks {pin_needle!r}: {errlog_text!r}")
    if fired_needle not in errlog_text:
        failures.append(f"pin: stall announce lacks {fired_needle!r}: {errlog_text!r}")

    # Encoder freeze: the stalled wheel (from the log line) is frozen
    # strictly inside the window and moving again after it.
    stalled_side = None
    for line in errlog_text.splitlines():
        if pin_needle in line:
            stalled_side = "left" if "left wheel stalls" in line else "right"
    if stalled_side is not None and len(enc_samples) >= 4:
        inside = [
            e
            for e in enc_samples
            if START_MS + 150 <= e.t_ms <= START_MS + DUR_MS - 150
        ]
        after = [e for e in enc_samples if e.t_ms >= START_MS + DUR_MS + 300]
        enc = (lambda e: e.enc_l) if stalled_side == "left" else (lambda e: e.enc_r)
        if len(inside) >= 2:
            vals = {enc(e) for e in inside}
            if len(vals) != 1:
                failures.append(
                    f"pin: {stalled_side} encoder not frozen inside the window: "
                    f"{sorted(vals)}"
                )
        else:
            failures.append(
                f"pin: too few ENCODERS samples inside the window ({len(inside)})"
            )
        if len(after) >= 2 and enc(after[-1]) == enc(after[0]):
            failures.append("pin: stalled wheel did not resume after the window")
    elif stalled_side is None:
        failures.append("pin: could not read the stalled wheel side from the armed log")

    return failures


@pytest.mark.skipif(
    not Path(resolve_binary()).exists(), reason="arlobot_sim_fi not built"
)
def test_stall_pin_no_wdt_reset() -> None:
    fails = run_stall_pin_case(resolve_binary())
    assert not fails, "\n".join(fails)


def main(argv: list[str]) -> int:
    binary = resolve_binary(argv)
    if not Path(binary).exists():
        print(f"fi_stall_pin: binary not found: {binary}", file=sys.stderr)
        return 1
    fails = run_stall_pin_case(binary)
    for f in fails:
        print(f"FAIL: {f}", file=sys.stderr)
    if fails:
        return 1
    print("fi_stall_pin: pinned plant stall, no WDT reset, link alive — OK")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
