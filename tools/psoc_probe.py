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
    uv run tools\psoc_probe.py COM5 fault   # HELLO -> FAULT_GET -> decoded FAULT
    uv run tools\psoc_probe.py COM5 faultcheck  # same, but exit != 0 unless clean
    uv run tools\psoc_probe.py COM5 listen 5  # dump raw bytes 5 s (telemetry?)
    uv run tools\psoc_probe.py COM5 gate    # compact PASS/FAIL gate verdict

On Linux the same verbs take the device node:

    uv run tools/psoc_probe.py /dev/ttyACM0 gate

`gate` runs the whole bench check quietly (HELLO -> FAULT_GET -> PING ->
telemetry window) and prints one PASS/FAIL per check (hello, fault state,
ping, telemetry, odom cadence, crc, no faults) instead of a raw hex dump;
exit code is 0 only if every check passes.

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
    0x50: "FAULT", 0x51: "FAULT_GET",
}

STATUS_FLAGS = {
    0x0001: "ESTOP_LATCHED", 0x0002: "CMD_TIMEOUT", 0x0004: "CAL_VALID",
    0x0008: "NVM_ERROR", 0x0010: "RELAY_ON", 0x0020: "PID_ENABLED",
    0x0040: "NEW_CMD_PENDING", 0x0080: "SIM_ACTIVE", 0x0100: "RESYNCED",
    0x0200: "FW_FAULT",
}

# safety-v0 §5 fault codes, as FAULT mask bits (bit = 1 << (code - 1)).
FAULT_CODES = {
    0x0001: "LOOP_OVERRUN(1)", 0x0002: "WDT_RESET(2)", 0x0004: "HARD_FAULT(3)",
    0x0008: "ENC_IMPLAUSIBLE(4)", 0x0020: "NVM_ERASE_FAILED(6)",
}

# STATUS body (§5.1, 29 B): mode B, flags H, cmd_age_ms H, v_cmd f,
# w_cmd f, v_meas f, w_meas f, uptime_ms I, packet_number H, resync_count H.
# Same layout as host codec._STATUS_BODY ("<BHHffffIHH").
_STATUS_BODY = struct.Struct("<BHHffffIHH")


def parse_status(body: bytes):
    """Decode a full STATUS body into a dict, or None if too short."""
    if len(body) < _STATUS_BODY.size:
        return None
    (mode, flags, cmd_age, v_cmd, w_cmd, v_meas, w_meas,
     uptime, pkt, resync) = _STATUS_BODY.unpack_from(body)
    return {
        "mode": mode, "flags": flags, "cmd_age_ms": cmd_age,
        "v_cmd": v_cmd, "w_cmd": w_cmd, "v_meas": v_meas, "w_meas": w_meas,
        "uptime_ms": uptime, "packet_number": pkt, "resync_count": resync,
    }


def describe_status(body: bytes) -> str:
    """STATUS body (§5.1, 29 B): decode mode + flags plus the four
    command/measured floats and counters — enough to watch the NVM_ERROR
    gate and (from cycle 13) the PID outputs without a hex dump."""
    st = parse_status(body)
    if st is None:
        return ""
    names = [n for bit, n in STATUS_FLAGS.items() if st["flags"] & bit]
    return (
        f" mode={st['mode']} flags=0x{st['flags']:04X}"
        f"[{','.join(names) if names else '-'}]"
        f" v_cmd={st['v_cmd']:+.3f} w_cmd={st['w_cmd']:+.3f}"
        f" v_meas={st['v_meas']:+.3f} w_meas={st['w_meas']:+.3f}"
        f" up={st['uptime_ms']}ms pkt={st['packet_number']}"
        f" resync={st['resync_count']}"
    )


def describe_fault(body: bytes) -> str:
    """FAULT body (§5.1 v0.2, 16 B): active/latched masks decoded to the
    safety-v0 §5 code names plus the diagnostic counters — the frame that
    carries the boot-latch verdict (e.g. latched 0x0002 = WDT reset)."""
    if len(body) < 16:
        return ""
    active, latched, events, near, spikes, rejects, t_ms = struct.unpack("<6HI", body[:16])

    def mask_names(mask):
        return ",".join(n for bit, n in FAULT_CODES.items() if mask & bit) or "-"

    return (
        f" active=0x{active:04X}[{mask_names(active)}]"
        f" latched=0x{latched:04X}[{mask_names(latched)}]"
        f" ev={events} near={near} spikes={spikes} rejects={rejects} t={t_ms}ms"
    )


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


def collect_frames(ser, seconds: float, verbose: bool = True) -> list:
    """Read for `seconds`, return decoded frames as dicts:
    {msg_id, seq, body, crc_ok, t (monotonic)}. `verbose` prints the raw
    byte dump (hello/ping/listen); gate runs quiet and prints verdicts."""
    frames = []
    buf = bytearray()
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        n = ser.in_waiting
        if n:
            chunk = ser.read(n)
            if verbose:
                print(f"  rx raw [{len(chunk)}]: {chunk.hex(' ')}")
            buf += chunk
        while b"\x00" in buf:
            seg, buf = buf.split(b"\x00", 1)
            if not seg:
                continue
            try:
                raw = cobs_decode(seg)
            except ValueError as exc:
                if verbose:
                    print(f"  frame: COBS error ({exc}) — {len(seg)} bytes")
                continue
            if len(raw) < 4:
                if verbose:
                    print(f"  frame: too short ({len(raw)} bytes)")
                continue
            crc = crc16_ccitt_false(raw[:-2])
            wire = struct.unpack("<H", raw[-2:])[0]
            crc_ok = crc == wire
            name = MSG_NAMES.get(raw[0], f"0x{raw[0]:02X}")
            if verbose:
                ok = "CRC-OK" if crc_ok else f"CRC-BAD (calc {crc:04X} wire {wire:04X})"
                extra = describe_status(raw[2:-2]) if raw[0] == 0x20 else ""
                if raw[0] == 0x50:
                    extra = describe_fault(raw[2:-2])
                print(f"  frame: {name} seq={raw[1]} body={raw[2:-2].hex(' ')} {ok}{extra}")
            frames.append({"msg_id": raw[0], "seq": raw[1], "body": raw[2:-2],
                           "crc_ok": crc_ok, "t": time.monotonic()})
    return frames


def drain_frames(ser, seconds: float, label: str) -> list:
    """Verbose read window; returns the list of message ids seen."""
    return [f["msg_id"] for f in collect_frames(ser, seconds, verbose=True)]


def odom_t_ms(body: bytes):
    """ODOM body (§5, 32 B, '<fffffiiI'): t_ms is the last field."""
    if len(body) < 32:
        return None
    return struct.unpack_from("<I", body, 28)[0]


def gate(ser, seconds: float) -> int:
    """Run the full bench gate quietly and print one PASS/FAIL per check.
    Sequence: HELLO (syncs the session — telemetry only streams after
    HELLO_ACK), PING, then a `seconds` listen window. Exit 0 iff all pass."""
    results = []  # (name, ok, detail)

    def check(name, ok, detail=""):
        results.append((name, ok, detail))

    # 1. HELLO -> HELLO_ACK
    ser.write(encode_frame(0x01, 0, hello_body()))
    frames = collect_frames(ser, 2.0, verbose=False)
    acks = [f for f in frames if f["msg_id"] == 0x02 and f["crc_ok"]]
    nacks = [f for f in frames if f["msg_id"] == 0x07]
    check("hello", bool(acks),
          "HELLO_ACK CRC-OK" if acks else
          (f"NACK code={nacks[0]['body'][0]}" if nacks else "no reply"))

    # 2. FAULT_GET -> FAULT: the boot-latch verdict (WDT reset vs hard fault
    # vs NVM erase) is only on the wire if we ask — the boot push happens
    # before the link is up and is discarded. Decode it as its own check so
    # a latched code names itself instead of showing as a bare FW_FAULT flag.
    ser.write(encode_frame(0x51, 0))
    ff = collect_frames(ser, 1.0, verbose=False)
    frames += ff
    fframes = [f for f in ff if f["msg_id"] == 0x50 and f["crc_ok"]]
    if fframes:
        active, latched = struct.unpack("<HH", fframes[0]["body"][:4])
        check("fault state", active == 0 and latched == 0,
              describe_fault(fframes[0]["body"]).strip())
    else:
        check("fault state", False, "no FAULT reply to FAULT_GET")

    # 3. PING -> PONG
    ser.write(encode_frame(0x03, 0, ping_body(int(time.monotonic() * 1000) & 0xFFFFFFFF)))
    frames += collect_frames(ser, 2.0, verbose=False)
    check("ping", any(f["msg_id"] == 0x04 and f["crc_ok"] for f in frames),
          "PONG CRC-OK")

    # 4. telemetry window
    win = collect_frames(ser, seconds, verbose=False)
    frames += win
    odoms = [f for f in win if f["msg_id"] == 0x21 and f["crc_ok"]]
    stats = [f for f in win if f["msg_id"] == 0x20 and f["crc_ok"]]
    check("telemetry", bool(odoms) and bool(stats),
          f"{len(odoms)} ODOM + {len(stats)} STATUS in {seconds:.1f} s")

    # 5. ODOM cadence: median t_ms gap ~20 ms (wrap-safe deltas)
    ts = [t for t in (odom_t_ms(f["body"]) for f in odoms) if t is not None]
    gaps = sorted((b - a) & 0xFFFFFFFF for a, b in zip(ts, ts[1:]))
    if len(gaps) >= 3:
        med = gaps[len(gaps) // 2]
        check("odom cadence", 15 <= med <= 30, f"median gap {med} ms (n={len(gaps)})")
    else:
        check("odom cadence", False, f"only {len(gaps)} gaps")

    # 6. CRC integrity across everything seen
    bad = [f for f in frames if not f["crc_ok"]]
    check("crc", not bad, f"{len(frames) - len(bad)}/{len(frames)} frames CRC-OK")

    # 7. no self-raised faults / resyncs (cycle-12 gate: flags stay 0x0000)
    parsed = [parse_status(f["body"]) for f in stats]
    parsed = [p for p in parsed if p]
    flag_or = 0
    for p in parsed:
        flag_or |= p["flags"]
    resync_max = max((p["resync_count"] for p in parsed), default=0)
    names = [n for bit, n in STATUS_FLAGS.items() if flag_or & bit]
    check("no faults", bool(parsed) and flag_or == 0 and resync_max == 0,
          f"flags OR=0x{flag_or:04X}[{','.join(names) if names else '-'}]"
          f" resync_max={resync_max}" if parsed else "no STATUS decoded")

    print("\nGATE RESULTS")
    for name, ok, detail in results:
        print(f"  {'PASS' if ok else 'FAIL'}  {name}: {detail}")
    allok = all(ok for _, ok, _ in results)
    print(f"  {'ALL PASS' if allok else 'FAILURES PRESENT'}")
    return 0 if allok else 1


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
        if verb == "fault":
            # HELLO (open the link) -> FAULT_GET -> decoded FAULT. Shows the
            # boot-latch verdict (e.g. latched 0x0002 = WDT_RESET) on demand.
            ser.write(encode_frame(0x01, 0, hello_body()))
            drain_frames(ser, 1.0, "hello")
            frame = encode_frame(0x51, 0)
            print(f"tx FAULT_GET [{len(frame)}]: {frame.hex(' ')}")
            ser.write(frame)
            frames = drain_frames(ser, 1.5, "fault")
            return 0 if 0x50 in frames else 1
        if verb == "faultcheck":
            # Port-close regression check (runbook psoc5-core-integration):
            # after the host has hung up for >=10 s, the board must still
            # report a clean latch — firmware before the link_flush fix
            # latched LOOP_OVERRUN within seconds of every port-close.
            # Same wire sequence as `fault`, but exits non-zero unless
            # active=0 and latched=0, so scripts can gate on it.
            ser.write(encode_frame(0x01, 0, hello_body()))
            drain_frames(ser, 1.0, "hello")
            frame = encode_frame(0x51, 0)
            print(f"tx FAULT_GET [{len(frame)}]: {frame.hex(' ')}")
            ser.write(frame)
            frames = collect_frames(ser, 1.5, verbose=False)
            fframes = [f for f in frames if f["msg_id"] == 0x50 and f["crc_ok"]]
            if not fframes:
                print("faultcheck: FAIL (no FAULT reply to FAULT_GET)")
                return 1
            body = fframes[0]["body"]
            active, latched = struct.unpack("<HH", body[:4])
            print(f"faultcheck:{describe_fault(body).strip()}")
            if active or latched:
                print("faultcheck: FAIL (expected active=0 latched=0)")
                return 1
            print("faultcheck: PASS (active=0 latched=0)")
            return 0
        if verb == "listen":
            secs = float(sys.argv[3]) if len(sys.argv) > 3 else 5.0
            print(f"listening {secs}s (no tx — telemetry should stream if the ms clock runs)...")
            drain_frames(ser, secs, "listen")
            return 0
        if verb == "gate":
            secs = float(sys.argv[3]) if len(sys.argv) > 3 else 5.0
            print(f"gate: HELLO -> PING -> {secs:.1f} s telemetry window (quiet)...")
            return gate(ser, secs)
        print(f"unknown verb {verb!r} (use hello|ping|fault|faultcheck|listen|gate)")
        return 2
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
