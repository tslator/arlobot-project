#!/usr/bin/env python3
# /// script
# requires-python = ">=3.9"
# dependencies = ["pyserial"]
# ///
r"""psoc_probe.py — bench probe for the PSoC 5LP USB CDC link (Windows-safe).

Sends real protocol frames (COBS + CRC-16, 0x00-delimited, protocol §1)
to the board on a COM port and prints every raw byte that comes back.
This is deliberately standalone: it declares its only dependency
(pyserial) inline via PEP 723, needs no arlobot host package, and uses
no flock/select (those are Linux-only), so it runs on the Windows
bench machine with uv:

    uv run tools\psoc_probe.py COM5 hello   # HELLO -> expect HELLO_ACK (0x02)
    uv run tools\psoc_probe.py COM5 ping    # PING  -> expect PONG (0x04)
    uv run tools\psoc_probe.py COM5 listen 5  # dump raw bytes 5 s (telemetry?)

(`uv run` builds a temporary env with pyserial — nothing is installed
globally. Plain `python` also works if pyserial happens to be present.)

If `hello` prints a HELLO_ACK, the whole RX->framing->session->TX path
works. If it prints nothing while the terminal shows the frame was sent,
the board never answered (see the runbook debugger watch list).

Raw text typed into a serial terminal is NOT a protocol frame: the board
correctly ignores anything that is not COBS-encoded with a valid CRC-16
and a 0x00 delimiter. That silence is expected, not a bug.
"""

import struct
import sys
import time

# --- protocol wire format (§1), self-contained -------------------------------

MSG_NAMES = {
    0x01: "HELLO", 0x02: "HELLO_ACK", 0x03: "PING", 0x04: "PONG",
    0x06: "ACK", 0x07: "NACK", 0x08: "RESET", 0x09: "NVM_ERASE",
    0x10: "CMD_VEL", 0x11: "SET_MODE", 0x12: "ESTOP", 0x13: "ESTOP_CLEAR",
    0x14: "ODOM_CLEAR", 0x15: "ENC_CLEAR", 0x20: "STATUS", 0x21: "ODOM",
    0x22: "ENCODERS", 0x23: "SAMPLE", 0x30: "CAL_GET_TABLE",
    0x31: "CAL_TABLE", 0x32: "CAL_WRITE_TABLE", 0x33: "CAL_CLEAR",
    0x34: "RAW_MOTOR", 0x40: "CFG_GET",
}

STATUS_FLAGS = {
    0x0001: "ESTOP_LATCHED", 0x0002: "CMD_TIMEOUT", 0x0004: "CAL_VALID",
    0x0008: "NVM_ERROR", 0x0010: "RELAY_ON", 0x0020: "PID_ENABLED",
    0x0040: "NEW_CMD_PENDING", 0x0080: "SIM_ACTIVE", 0x0100: "RESYNCED",
    0x0200: "FW_FAULT",
}


def describe_status(body: bytes) -> str:
    """STATUS body (§5.1, 29 B): mode B, flags H, then floats/ints. Decode
    just mode + flags — enough to watch the NVM_ERROR gate open/close."""
    if len(body) < 3:
        return ""
    mode, flags = struct.unpack("<BH", body[:3])
    names = [n for bit, n in STATUS_FLAGS.items() if flags & bit]
    return f" mode={mode} flags=0x{flags:04X}[{','.join(names) if names else '-'}]"


def crc16_ccitt_false(data: bytes) -> int:
    """CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflect, no xorout)."""
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def cobs_encode(data: bytes) -> bytes:
    """Consistent Overhead Byte Stuffing (§1.1): output has no 0x00 byte.

    Group-based form: split on zeros; each group emits code=len+1 followed
    by the group bytes, with 0xFF codes for runs of 254 nonzero bytes.
    """
    out = bytearray()
    for g in data.split(b"\x00"):
        while len(g) >= 0xFF:
            out.append(0xFF)
            out.extend(g[:0xFE])
            g = g[0xFE:]
        out.append(len(g) + 1)
        out.extend(g)
    return bytes(out)


def cobs_decode(data: bytes) -> bytes:
    """Decode one COBS block (delimiter already stripped). Raises ValueError."""
    out = bytearray()
    i = 0
    while i < len(data):
        code = data[i]
        if code == 0:
            raise ValueError("zero byte inside COBS block")
        i += 1
        end = i + code - 1
        if end > len(data):
            raise ValueError("truncated COBS block")
        out.extend(data[i:end])
        i = end
        if code != 0xFF and i < len(data):
            out.append(0)
    return bytes(out)


def encode_frame(msg_id: int, seq: int, body: bytes = b"") -> bytes:
    """One wire frame (§1.1–§1.2): COBS(msg_id|seq|body|crc16_le) + 0x00."""
    raw = bytes([msg_id, seq]) + body
    crc = crc16_ccitt_false(raw)
    raw += struct.pack("<H", crc)
    return cobs_encode(raw) + b"\x00"


def hello_body(major: int = 0, minor: int = 0, host_id: str = "probe-windows-01") -> bytes:
    """HELLO body (§4): major, minor, 16-ASCII host_id. major must match the
    firmware (psoc_main sets fw_major = 0) or the board NACKs VERSION_MISMATCH
    — which is still a reply, so you see it either way."""
    hid = host_id.encode("ascii")
    assert len(hid) == 16, "host_id must be exactly 16 ASCII chars"
    return struct.pack("<BB16s", major, minor, hid)


def ping_body(t_ms: int) -> bytes:
    return struct.pack("<I", t_ms & 0xFFFFFFFF)


# --- serial plumbing ----------------------------------------------------------


def drain_frames(ser, seconds: float, label: str) -> list:
    """Read for `seconds`, print raw bytes, decode 0x00-delimited frames."""
    frames = []
    buf = bytearray()
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        n = ser.in_waiting
        if n:
            chunk = ser.read(n)
            print(f"  rx raw [{len(chunk)}]: {chunk.hex(' ')}")
            buf += chunk
        while b"\x00" in buf:
            seg, buf = buf.split(b"\x00", 1)
            if not seg:
                continue
            try:
                raw = cobs_decode(seg)
            except ValueError as exc:
                print(f"  frame: COBS error ({exc}) — {len(seg)} bytes")
                continue
            if len(raw) < 4:
                print(f"  frame: too short ({len(raw)} bytes)")
                continue
            crc = crc16_ccitt_false(raw[:-2])
            wire = struct.unpack("<H", raw[-2:])[0]
            name = MSG_NAMES.get(raw[0], f"0x{raw[0]:02X}")
            ok = "CRC-OK" if crc == wire else f"CRC-BAD (calc {crc:04X} wire {wire:04X})"
            extra = describe_status(raw[2:-2]) if raw[0] == 0x20 else ""
            print(f"  frame: {name} seq={raw[1]} body={raw[2:-2].hex(' ')} {ok}{extra}")
            frames.append(raw[0])
    return frames


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    port = sys.argv[1]
    verb = sys.argv[2] if len(sys.argv) > 2 else "hello"
    import serial  # deferred: framing helpers work without pyserial installed
    ser = serial.Serial(port, 115200, timeout=0.1)
    time.sleep(0.2)  # let DTR/RTS settle after port open
    ser.reset_input_buffer()
    try:
        if verb == "hello":
            frame = encode_frame(0x01, 0, hello_body())
            print(f"tx HELLO [{len(frame)}]: {frame.hex(' ')}")
            ser.write(frame)
            frames = drain_frames(ser, 2.0, "hello")
            return 0 if 0x02 in frames or 0x07 in frames else 1
        if verb == "ping":
            frame = encode_frame(0x03, 0, ping_body(int(time.monotonic() * 1000) & 0xFFFFFFFF))
            print(f"tx PING [{len(frame)}]: {frame.hex(' ')}")
            ser.write(frame)
            frames = drain_frames(ser, 2.0, "ping")
            return 0 if 0x04 in frames else 1
        if verb == "listen":
            secs = float(sys.argv[3]) if len(sys.argv) > 3 else 5.0
            print(f"listening {secs}s (no tx — telemetry should stream if the ms clock runs)...")
            drain_frames(ser, secs, "listen")
            return 0
        print(f"unknown verb {verb!r} (use hello|ping|listen)")
        return 2
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
