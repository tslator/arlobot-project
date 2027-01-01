#!/usr/bin/env python3
"""link_rx_timing.py — link-RX timing evidence for the superloop assumption.

Collects the on-target measurements that confirm (or contradict) design
decision D3 / assumption E131 in docs/design/mcu-firmware.md §5/§9: link RX
handled by polling inside the single-threaded superloop must meet the frozen
timing budgets on real silicon (bead arlobot-7ms.5).

The falsifiable claim and the budgets it is judged against (all frozen):

* window-1 command ACK latency            <= 100 ms   (protocol §3.2, E22)
* CFG_SAVE / CAL_WRITE_TABLE ACK latency  <= 500 ms   (protocol §3.2 v0.1;
  covers the ~120/200 ms NVRAM commit stall, nvram-blob §4)
* PING/PONG RTT during a commit stall     <= 500 ms and every PING answered
  (RX is deferred to the next dispatch point, not lost — the USB bulk-OUT
  NAK flow control in link_usbuart.c makes a slow poll delay the host)
* telemetry inter-arrival gap             <  500 ms   (host link-loss rule,
  protocol §3.2)
* STATUS packet_number                    no emitted-but-unreceived
  frames at the 5 Hz STATUS continuity profile (distinguishes a TX-path
  loss from a skipped emission), measured after a short settle window:
  the CFG_SET profile switch makes the board ACK and re-align all
  telemetry at once, and that burst transiently overruns the 4-slot TX
  ring (~16 ms of buffer) and evicts ~1 STATUS on most runs; settle-window
  drops are recorded as evidence, not judged. At the 50 Hz eviction
  profile the TX queue is *expected* to fill and evict its oldest
  telemetry slot (link_usbuart.c decision (c)), so drops there are
  bounded (< 1% of emitted STATUS) instead of zero — while control
  frames (PING/ACK) must never be lost under either profile (load
  windows start no new PING in their last 250 ms so no in-flight PONG
  is miscounted as unanswered).
* FAULT_GET latched mask                  no loop_overrun / wdt_reset /
  hard_fault (safety §4/§5); uptime_ms strictly monotonic (no hidden reset)

Phase order is deliberate: the NVRAM-commit probes run BEFORE any CFG_SET,
so CFG_SAVE re-persists exactly the config the board loaded (live config ==
stored config at that point) and nothing is mutated. The two sustained-load
phases raise telemetry rates with CFG_SET, which is live-only (protocol §7)
and reverts on reboot; rates are also restored explicitly at the end. The
continuity phase reproduces the profile the frozen packet_number budget was
calibrated at (STATUS 5 Hz); the eviction phase runs STATUS at the 50 Hz cap
so the TX queue actually backs up and the designed eviction policy fires.
CAL_WRITE_TABLE
writes back the byte-identical table read via CAL_GET_TABLE. NVM_ERASE
(destructive: erases cal + config blobs) never runs unless
--include-nvm-erase is passed.

Transport: USB CDC via --port (hardware, ADR-0026 connect sequence via
arlobot.link.transports) or TCP via --tcp host:port (sim self-test).

Usage:
    python scripts/link_rx_timing.py --port /dev/ttyACM0 --json evidence.json
    python scripts/link_rx_timing.py --tcp 127.0.0.1:5760 --json sim.json
"""

from __future__ import annotations

import argparse
import json
import platform
import statistics
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

try:
    from arlobot.gen import codec
except ModuleNotFoundError:
    # The arlobot host package is not installed in this interpreter. Fall
    # back to the in-repo source tree (repo/host/src) so the script runs
    # from a plain checkout; pyserial must still be importable for --port.
    _REPO_HOST_SRC = Path(__file__).resolve().parent.parent / "host" / "src"
    if not (_REPO_HOST_SRC / "arlobot").is_dir():
        raise SystemExit(
            "cannot find the arlobot package: install it "
            "(`pip install -e host/`) or run from the repo checkout"
        )
    sys.path.insert(0, str(_REPO_HOST_SRC))
    from arlobot.gen import codec
from arlobot.link.framing import FrameFramer
from arlobot.link.session import LinkClient
from arlobot.link.transports import ReadTimeout, SerialTransport, TcpTransport

# Frozen budgets (ms) this tool judges against — see module docstring.
ACK_BUDGET_MS = 100.0
SLOW_ACK_BUDGET_MS = 500.0
LINK_LOSS_GAP_MS = 500.0

# Protocol §7 telemetry keys and their caps (0x0500..0x0503).
TELEM_KEYS = {
    "telem.status_hz": 0x0500,
    "telem.odom_hz": 0x0501,
    "telem.enc_hz": 0x0502,
    "telem.sample_hz": 0x0503,
}
# Spec defaults (protocol §7) — restored after the load phase.
TELEM_DEFAULTS = {
    "telem.status_hz": 10.0,
    "telem.odom_hz": 50.0,
    "telem.enc_hz": 0.0,
    "telem.sample_hz": 0.0,
}
TELEM_LOAD = {
    "telem.status_hz": 50.0,
    "telem.odom_hz": 100.0,
    "telem.enc_hz": 100.0,
    "telem.sample_hz": 100.0,
}
# Continuity-phase profile: STATUS at the 5 Hz rate the F4 baseline was
# calibrated at (docs/reports/f4-link-rx-timing.md §2), odom/enc/sample at
# caps. In steady state this load drains faster than the board produces it,
# so the strict packet_number == 0 drops budget is the link-integrity gate
# here. But the TX ring is only 4 frame slots (~16 ms of buffer at this
# load), and the CFG_SET that switches into this profile makes the board
# ACK and re-align every telemetry stream at once: that burst transiently
# overruns the ring and evicts ~1 STATUS on most runs (observed twice:
# uptime delta exactly the STATUS period, no host stall). The profile
# switch is setup, not the load under test, so measurement starts after a
# settle window (SETTLE_S); drops inside it are recorded as evidence.
TELEM_CONTINUITY = {
    "telem.status_hz": 5.0,
    "telem.odom_hz": 100.0,
    "telem.enc_hz": 100.0,
    "telem.sample_hz": 100.0,
}
# Settle time after a CFG_SET profile switch before measurement starts
# (see TELEM_CONTINUITY). One STATUS period plus margin for the re-aligned
# streams to reach their steady cadence.
SETTLE_S = 0.5
# Do not start a PING within this margin of a load window's end: its PONG
# would land after the poll loop exits and be miscounted as unanswered
# (same in-flight rationale as stall_probe's post-ACK drain).
PING_HOLDOFF_MS = 250.0
# Eviction-phase tolerance: telemetry drops are the designed behavior
# (link_usbuart.c evicts the oldest queued telemetry slot under TX
# backpressure; control frames are never evicted), so drops are allowed
# but bounded. Healthy eviction measured ~0.7% of STATUS frames
# (2027-01-01, board 0x7c2fcd95, two 30 s runs at full caps).
EVICTION_DROP_TOLERANCE = 0.01

# safety-v0 §5 fault taxonomy → latched-mask bit positions.
FAULT_BITS = {
    1: "loop_overrun",
    2: "wdt_reset",
    3: "hard_fault",
    4: "encoder_implausible",
}
# Faults whose latching contradicts the superloop assumption outright.
DISQUALIFYING_FAULTS = {1, 2, 3}


def now_ms() -> float:
    """Local monotonic clock in milliseconds."""
    return time.monotonic() * 1000.0


def stats(samples: list[float]) -> dict[str, float | int]:
    """min/mean/p50/p99/max summary of a latency sample list (ms)."""
    if not samples:
        return {"n": 0}
    s = sorted(samples)

    def pick(q: float) -> float:
        return s[min(len(s) - 1, int(q * len(s)))]

    return {
        "n": len(s),
        "min_ms": round(s[0], 3),
        "mean_ms": round(statistics.fmean(s), 3),
        "p50_ms": round(pick(0.50), 3),
        "p99_ms": round(pick(0.99), 3),
        "max_ms": round(s[-1], 3),
    }


@dataclass
class Check:
    """One pass/fail line of the evidence record."""

    name: str
    limit: str
    observed: str
    passed: bool


@dataclass
class Session:
    """Mutable accumulator for one measurement run."""

    transport_desc: str
    checks: list[Check] = field(default_factory=list)
    phases: dict[str, Any] = field(default_factory=dict)
    fatal: str | None = None

    def check(self, name: str, limit: str, observed: str, passed: bool) -> None:
        self.checks.append(Check(name, limit, observed, passed))
        mark = "PASS" if passed else "FAIL"
        print(f"  [{mark}] {name}: {observed} (limit {limit})")


def ping_once(client: LinkClient, echo_base: int) -> tuple[float, bool]:
    """One PING/PONG round trip; returns (rtt_ms, echo_matched).

    PING is ACK-exempt (§3.4), so it slips past the window and can be
    issued while the MCU is busy; the RTT is bounded by one dispatch
    point plus transport, which is exactly what D3 is about.
    """
    t_ms = (int(now_ms()) + echo_base) & 0xFFFFFFFF
    t0 = time.monotonic()
    client.send_unacked(
        codec.MsgId.PING, codec.ping_encode(codec.PingFields(t_ms=t_ms))
    )
    deadline = time.monotonic() + 2.0
    while time.monotonic() < deadline:
        for f in client.poll(0.005):
            if f.msg_id == codec.MsgId.PONG:
                echoed = codec.ping_decode(f.body).t_ms
                return (time.monotonic() - t0) * 1000.0, echoed == t_ms
    raise TimeoutError("no PONG within 2 s")


def ping_flood(
    client: LinkClient,
    seconds: float,
    interval_ms: float,
    echo_base: int,
    settle_s: float = 0.0,
) -> dict[str, Any]:
    """Sustained pings while telemetry streams; also logs telemetry gaps.

    Returns a dict with ping_rtts, telemetry_gaps_ms, status_drops,
    status_received, pings_unanswered, uptime_deltas_ms, resyncs, and
    max_nontstatus_gap_ms. STATUS packet_number continuity and uptime_ms
    monotonicity are tracked here: a hidden reboot or a stalled loop shows
    up without extra traffic, and status_drops vs status_received
    separates designed TX eviction from a link defect.

    PINGs are issued inline (not via ping_once): ping_once drains and
    discards every non-PONG frame it polls, which would swallow telemetry
    and fake up gaps and packet_number jumps. Here one poll loop sees
    every frame exactly once. The last PING_HOLDOFF_MS of the window
    starts no new PINGs, so every PONG is judged inside the window that
    sent its PING.

    settle_s: consume frames without measuring or pinging for this long
    first. A CFG_SET profile switch makes the board ACK and re-align all
    telemetry streams at once; that burst can transiently fill the 4-slot
    TX ring and evict one STATUS (observed: exactly 1 drop per continuity
    phase, uptime delta exactly the STATUS period). The steady-state
    budgets apply after the switch settles, so the transient is excluded
    from measurement, not from the link — drops during the settle window
    are still recorded in the evidence as `settle_status_drops`.
    """
    settle_deadline = now_ms() + settle_s * 1000.0
    settle_status_drops = 0
    settle_last_pkt: int | None = None
    while now_ms() < settle_deadline:
        for f in client.poll(0.01):
            if f.msg_id == codec.MsgId.STATUS:
                pkt = codec.status_decode(f.body).packet_number
                if settle_last_pkt is not None and pkt != settle_last_pkt + 1:
                    settle_status_drops += max(0, pkt - settle_last_pkt - 1)
                settle_last_pkt = pkt
    rtts: list[float] = []
    gaps: list[float] = []
    uptime_deltas: list[float] = []
    pkt_gaps: list[int] = []
    drop_at_ms: list[int] = []
    status_received = 0
    max_nontstatus_gap = 0.0
    board_resync_max = 0
    last_seen: dict[int, float] = {}
    last_uptime: int | None = None
    last_pkt: int | None = None
    pending: dict[int, float] = {}
    echo = echo_base
    t0 = now_ms()
    deadline = t0 + seconds * 1000.0
    next_ping = t0
    pings_sent = 0
    while now_ms() < deadline:
        if now_ms() >= next_ping and deadline - now_ms() > PING_HOLDOFF_MS:
            t_ms = (int(now_ms()) + echo) & 0xFFFFFFFF
            pending[t_ms] = now_ms()
            client.send_unacked(
                codec.MsgId.PING, codec.ping_encode(codec.PingFields(t_ms=t_ms))
            )
            echo += 1
            pings_sent += 1
            next_ping = now_ms() + interval_ms
        for f in client.poll(0.005):
            t = now_ms()
            if f.msg_id == codec.MsgId.PONG:
                t_ms = codec.ping_decode(f.body).t_ms
                if t_ms in pending:
                    rtts.append(t - pending.pop(t_ms))
                continue
            if f.msg_id in last_seen:
                gap = t - last_seen[f.msg_id]
                gaps.append(gap)
                # Non-STATUS telemetry runs at 10-20 ms cadence at caps, so
                # a large gap there separates a host/USB stall from a
                # board-side STATUS eviction (which leaves other streams
                # at cadence).
                if f.msg_id != codec.MsgId.STATUS and gap > max_nontstatus_gap:
                    max_nontstatus_gap = gap
            last_seen[f.msg_id] = t
            if f.msg_id == codec.MsgId.STATUS:
                st = codec.status_decode(f.body)
                status_received += 1
                # Board-side framer resyncs (link framer in the MCU): a
                # rise during a phase means host→board frames were
                # corrupted on the wire before the board could answer —
                # the discriminator for an unanswered PING being wire
                # noise versus a board TX-path loss.
                board_resync_max = max(board_resync_max, st.resync_count)
                if last_uptime is not None:
                    uptime_deltas.append(st.uptime_ms - last_uptime)
                last_uptime = st.uptime_ms
                # packet_number increments on every MCU-side STATUS emit
                # (app.c status_pkt): a jump with a matching uptime delta
                # proves frames were emitted and lost in the TX/USB path,
                # not that the loop stalled.
                if last_pkt is not None and st.packet_number > last_pkt + 1:
                    pkt_gaps.append(st.packet_number - last_pkt - 1)
                    drop_at_ms.append(round(t - t0))
                last_pkt = st.packet_number
    return {
        "ping_rtts": rtts,
        "pings_sent": pings_sent,
        "telemetry_gaps": gaps,
        "status_drops": sum(pkt_gaps),
        "status_drop_at_ms": drop_at_ms,
        "settle_status_drops": settle_status_drops,
        "status_received": status_received,
        "pings_unanswered": len(pending),
        "pings_unanswered_at_ms": sorted(round(t - t0) for t in pending.values()),
        "board_resync_max": board_resync_max,
        "uptime_deltas": uptime_deltas,
        "resyncs": client.resync_count,
        "max_nontstatus_gap_ms": round(max_nontstatus_gap, 3),
    }


def stall_probe(
    transport: Any,
    seq: int,
    cmd_msg_id: int,
    cmd_body: bytes,
    interval_ms: float,
    budget_s: float,
    echo_base: int,
) -> dict[str, Any]:
    """Send one slow command and ping through it until its ACK lands.

    Uses raw framing (not LinkClient) because the point is to interleave
    PING traffic while a window-1 command is outstanding — LinkClient is
    single-threaded by design and blocks in ``command()`` until the ACK.
    Every PING must be answered (late is fine, lost is not) and the ACK
    must land inside the 500 ms slow budget.
    """
    framer = FrameFramer()
    t0 = time.monotonic()
    transport.write(codec.frame_encode(cmd_msg_id, seq, cmd_body))
    rtts: list[float] = []
    pending: dict[int, float] = {}
    ack_ms: float | None = None
    nack: int | None = None
    telemetry = 0
    next_ping = t0
    deadline = t0 + budget_s
    drain_until: float | None = None
    echo = echo_base
    while time.monotonic() < deadline:
        now = time.monotonic()
        if ack_ms is None and nack is None and now >= next_ping:
            t_ms = (int(now * 1000) + echo) & 0xFFFFFFFF
            pending[t_ms] = now
            transport.write(
                codec.frame_encode(
                    codec.MsgId.PING,
                    (seq + 128 + echo) & 0xFF,
                    codec.ping_encode(codec.PingFields(t_ms=t_ms)),
                )
            )
            echo += 1
            next_ping = now + interval_ms / 1000.0
        try:
            data = transport.read(0.005)
        except ReadTimeout:
            data = b""
        for f in framer.feed(data, time.monotonic()):
            if f.msg_id == codec.MsgId.PONG:
                t_ms = codec.ping_decode(f.body).t_ms
                if t_ms in pending:
                    rtts.append((time.monotonic() - pending.pop(t_ms)) * 1000.0)
            elif f.msg_id == codec.MsgId.ACK:
                a = codec.ack_decode(f.body)
                if a.ref_id == cmd_msg_id and a.ref_seq == seq:
                    ack_ms = (time.monotonic() - t0) * 1000.0
                    # Let in-flight PONGs land before judging "answered":
                    # a PING sent microseconds before a fast ACK is not
                    # evidence of a lost frame.
                    drain_until = time.monotonic() + 0.25
            elif f.msg_id == codec.MsgId.NACK:
                a = codec.nack_decode(f.body)
                if a.ref_id == cmd_msg_id and a.ref_seq == seq:
                    nack = a.err_code
                    drain_until = time.monotonic() + 0.25
            elif f.msg_id in (
                codec.MsgId.STATUS,
                codec.MsgId.ODOM,
                codec.MsgId.ENCODERS,
                codec.MsgId.SAMPLE,
            ):
                telemetry += 1
        if drain_until is not None and time.monotonic() >= drain_until:
            break
    return {
        "ack_latency_ms": None if ack_ms is None else round(ack_ms, 3),
        "nack_code": nack,
        "ping_rtts_ms": [round(r, 3) for r in rtts],
        "pings_unanswered": len(pending),
        "telemetry_frames_during": telemetry,
        "framer_resyncs": framer.resync_count,
    }


def read_fault(client: LinkClient) -> codec.FaultFields:
    """FAULT_GET (ACK-exempt) then await the FAULT reply (§4)."""
    client.send_unacked(codec.MsgId.FAULT_GET, b"")
    deadline = time.monotonic() + 1.0
    while time.monotonic() < deadline:
        for f in client.poll(0.01):
            if f.msg_id == codec.MsgId.FAULT:
                return codec.fault_decode(f.body)
    raise TimeoutError("no FAULT reply to FAULT_GET within 1 s")


def cfg_set(client: LinkClient, key: int, value: float) -> None:
    res = client.command(
        codec.MsgId.CFG_SET,
        codec.cfg_set_encode(codec.CfgSetFields(key=key, value=value)),
    )
    if not res.ok:
        raise RuntimeError(f"CFG_SET 0x{key:04x}={value} NACKed: {res.nack_code}")


def latched_names(mask: int) -> list[str]:
    return [name for bit, name in FAULT_BITS.items() if mask & (1 << (bit - 1))]


def judge_load(
    s: Session, phase_key: str, label: str, res: dict[str, Any], resync_before: int
) -> None:
    """Record + judge the checks common to both sustained-load phases.

    Control-path latency/liveness, link liveness, no hidden reset, and no
    wire corruption apply identically under the continuity (5 Hz STATUS)
    and eviction (50 Hz STATUS) profiles; the packet_number judgment
    differs per profile and is checked by the caller.
    """
    resyncs = res["resyncs"] - resync_before
    s.phases[phase_key] = {
        "ping": stats(res["ping_rtts"]),
        "telemetry_gaps": stats(res["telemetry_gaps"]),
        "uptime_deltas": stats([float(d) for d in res["uptime_deltas"]]),
        "status_drops": res["status_drops"],
        "status_drop_at_ms": res["status_drop_at_ms"],
        "settle_status_drops": res["settle_status_drops"],
        "status_received": res["status_received"],
        "pings_sent": res["pings_sent"],
        "pings_unanswered": res["pings_unanswered"],
        "pings_unanswered_at_ms": res["pings_unanswered_at_ms"],
        "board_resync_max": res["board_resync_max"],
        "resyncs": resyncs,
        "max_nontstatus_gap_ms": res["max_nontstatus_gap_ms"],
    }
    p = s.phases[phase_key]
    s.check(
        f"{label} PING RTT max",
        f"< {ACK_BUDGET_MS:.0f} ms",
        f"{p['ping']['max_ms']} ms",
        p["ping"]["max_ms"] < ACK_BUDGET_MS,
    )
    unanswered_note = ""
    if p["pings_unanswered"]:
        unanswered_note = (
            f", sent at {p['pings_unanswered_at_ms']} ms into phase; "
            f"board framer resyncs ≤ {p['board_resync_max']} since boot"
            " (a board-resync rise means wire noise ate the PING; a flat"
            " board resync means the PONG died in the board TX path)"
        )
    s.check(
        f"{label} PINGs all answered (control frames not lost)",
        "0 unanswered",
        f"{p['pings_unanswered']} unanswered{unanswered_note}",
        p["pings_unanswered"] == 0,
    )
    s.check(
        f"{label} telemetry inter-arrival gap max",
        f"< {LINK_LOSS_GAP_MS:.0f} ms",
        f"{p['telemetry_gaps']['max_ms']} ms",
        p["telemetry_gaps"]["max_ms"] < LINK_LOSS_GAP_MS,
    )
    s.check(
        f"{label} STATUS uptime_ms monotonic (no hidden reset)",
        "all deltas >= 0",
        f"min delta {p['uptime_deltas']['min_ms']} ms",
        all(d >= 0 for d in res["uptime_deltas"]),
    )
    s.check(f"{label} host framer resyncs", "== 0", f"{resyncs}", resyncs == 0)


def run(args: argparse.Namespace) -> Session:
    if args.port:
        transport = SerialTransport.open(args.port)
        desc = f"serial {args.port}"
    else:
        host, _, port = args.tcp.rpartition(":")
        transport = TcpTransport.connect(host or "127.0.0.1", int(port))
        desc = f"tcp {args.tcp}"
    client = LinkClient(transport)
    s = Session(transport_desc=desc)
    echo_base = 0x1000_0000  # keeps our PING echoes out of ambient range
    try:
        ack = client.hello()
        s.phases["hello"] = {
            "proto": f"{ack.major}.{ack.minor}",
            "fw": f"{ack.fw_maj}.{ack.fw_min}.{ack.fw_patch}",
            "board_id": hex(ack.board_id),
            "caps": hex(ack.caps),
            "git_hash": ack.git_hash,
            "max_sample_hz": ack.max_sample_hz,
        }
        print(
            f"HELLO ok: fw {s.phases['hello']['fw']} board {s.phases['hello']['board_id']} "
            f"git {ack.git_hash}"
        )

        print("phase: baseline RTT (IDLE, default telemetry)")
        rtts = [ping_once(client, echo_base + i)[0] for i in range(args.count)]
        s.phases["baseline_ping"] = stats(rtts)
        s.check(
            "baseline PING RTT max",
            f"< {ACK_BUDGET_MS:.0f} ms",
            f"{s.phases['baseline_ping']['max_ms']} ms",
            s.phases["baseline_ping"]["max_ms"] < ACK_BUDGET_MS,
        )

        print("phase: ACK latency (SET_MODE to current mode, IDLE)")
        acks: list[float] = []
        for _ in range(args.count):
            t0 = time.monotonic()
            res = client.command(
                codec.MsgId.SET_MODE,
                codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.IDLE))),
            )
            acks.append((time.monotonic() - t0) * 1000.0)
            if not res.ok:
                raise RuntimeError(f"SET_MODE NACKed: {res.nack_code}")
        s.phases["ack_latency"] = stats(acks)
        s.check(
            "command ACK latency max",
            f"< {ACK_BUDGET_MS:.0f} ms",
            f"{s.phases['ack_latency']['max_ms']} ms",
            s.phases["ack_latency"]["max_ms"] < ACK_BUDGET_MS,
        )

        fault0 = read_fault(client)
        s.phases["fault_before"] = codec.fault_encode(fault0).hex()

        print("phase: CFG_SAVE commit stall (config unchanged, re-persist)")
        seq = client.seq
        probe = stall_probe(
            transport,
            seq,
            codec.MsgId.CFG_SAVE,
            codec.cfg_save_encode(codec.CfgSaveFields(magic=codec.CFG_SAVE_MAGIC)),
            args.ping_interval_ms,
            2.0,
            echo_base,
        )
        s.phases["cfg_save_stall"] = probe
        al = probe["ack_latency_ms"]
        s.check(
            "CFG_SAVE ACK latency",
            f"<= {SLOW_ACK_BUDGET_MS:.0f} ms",
            f"{al} ms",
            al is not None and al <= SLOW_ACK_BUDGET_MS,
        )
        worst = max(probe["ping_rtts_ms"], default=0.0)
        s.check(
            "PING RTT during CFG_SAVE",
            f"<= {SLOW_ACK_BUDGET_MS:.0f} ms, all answered",
            f"max {round(worst, 1)} ms, unanswered {probe['pings_unanswered']}",
            al is not None
            and worst <= SLOW_ACK_BUDGET_MS
            and probe["pings_unanswered"] == 0,
        )

        print("phase: CAL_WRITE_TABLE worst-case commit (byte-identical rewrite)")
        client.command(codec.MsgId.CAL_GET_TABLE, b"")
        table: codec.CalTableFields | None = None
        deadline = time.monotonic() + 1.0
        while table is None and time.monotonic() < deadline:
            for f in client.poll(0.02):
                if f.msg_id == codec.MsgId.CAL_TABLE:
                    table = codec.cal_table_decode(f.body)
        if table is None:
            raise RuntimeError("no CAL_TABLE reply")
        if table.n_left == 0 and table.n_right == 0:
            # Uncalibrated board: the zero table carries crc 0, which the
            # write validator (caltab.c) rejects — a byte-identical
            # rewrite is impossible and writing a dummy table would
            # mutate calibration state with no way to restore "empty".
            s.phases["cal_write_stall"] = {
                "skipped": "board uncalibrated (empty table)"
            }
            print(
                "  [SKIP] CAL_WRITE_TABLE probe: board uncalibrated; the empty "
                "table cannot be rewritten byte-identically"
            )
        else:
            body = codec.cal_write_table_encode(
                codec.CalWriteTableFields(**vars(table))
            )
            seq = client.seq
            probe = stall_probe(
                transport,
                seq,
                codec.MsgId.CAL_WRITE_TABLE,
                body,
                args.ping_interval_ms,
                2.0,
                echo_base,
            )
            s.phases["cal_write_stall"] = probe
            al = probe["ack_latency_ms"]
            s.check(
                "CAL_WRITE_TABLE ACK latency",
                f"<= {SLOW_ACK_BUDGET_MS:.0f} ms",
                f"{al} ms",
                al is not None and al <= SLOW_ACK_BUDGET_MS,
            )
            worst = max(probe["ping_rtts_ms"], default=0.0)
            s.check(
                "PING RTT during CAL_WRITE_TABLE",
                f"<= {SLOW_ACK_BUDGET_MS:.0f} ms, all answered",
                f"max {round(worst, 1)} ms, unanswered {probe['pings_unanswered']}",
                al is not None
                and worst <= SLOW_ACK_BUDGET_MS
                and probe["pings_unanswered"] == 0,
            )
            # Prove the rewrite was faithful: re-read and compare bodies.
            client.command(codec.MsgId.CAL_GET_TABLE, b"")
            again: bytes | None = None
            deadline = time.monotonic() + 1.0
            while again is None and time.monotonic() < deadline:
                for f in client.poll(0.02):
                    if f.msg_id == codec.MsgId.CAL_TABLE:
                        again = f.body
            s.check(
                "CAL table byte-identical after rewrite",
                "equal",
                "equal" if again == codec.cal_table_encode(table) else "DIFFERS",
                again == codec.cal_table_encode(table),
            )

        print(
            f"phase: continuity load {args.duration:.0f} s @ status 5 Hz + "
            "odom/enc/sample caps (F4 budget profile)"
        )
        for name, hz in TELEM_CONTINUITY.items():
            cfg_set(client, TELEM_KEYS[name], hz)
        resync0 = client.resync_count
        res = ping_flood(
            client, args.duration, args.ping_interval_ms, echo_base, settle_s=SETTLE_S
        )
        judge_load(s, "load_continuity", "continuity", res, resync0)
        # Strict link-integrity gate for the steady-state window: at 5 Hz
        # STATUS with a responsive host the TX queue drains faster than
        # the board fills it, so any emitted-but-lost frame after the
        # profile switch settles is a real defect. The switch burst is
        # excluded via the settle window (see ping_flood), and its drops
        # are recorded as settle_status_drops, not silently ignored.
        drops = res["status_drops"]
        s.check(
            "continuity STATUS packet_number continuity (emitted-but-lost)",
            "== 0 drops (steady state)",
            f"{drops} drops ({res['status_received']} STATUS received; "
            f"{res['settle_status_drops']} more during {SETTLE_S} s settle)",
            drops == 0,
        )

        print(
            f"phase: eviction load {args.duration:.0f} s @ full telemetry caps "
            "(status 50 Hz; TX telemetry eviction expected under backpressure)"
        )
        for name, hz in TELEM_LOAD.items():
            cfg_set(client, TELEM_KEYS[name], hz)
        resync0 = client.resync_count
        # Same settle rationale as continuity, plus: no PING is in flight
        # during the reconfiguration burst, so an unanswered PING can no
        # longer be a switch transient.
        res = ping_flood(
            client, args.duration, args.ping_interval_ms, echo_base, settle_s=SETTLE_S
        )
        judge_load(s, "load_eviction", "eviction", res, resync0)
        # Eviction-phase packet_number judgment: drops are the designed
        # policy firing (telemetry evictable, control never is), so the
        # budget is a bounded drop RATE, not zero. Control loss is caught
        # by the unanswered-PING check in judge_load.
        drops = res["status_drops"]
        emitted = drops + res["status_received"]
        rate = drops / emitted if emitted else 0.0
        s.check(
            "eviction STATUS drop rate (designed telemetry eviction)",
            f"<= {EVICTION_DROP_TOLERANCE:.0%} of emitted STATUS",
            f"{drops} drops / {emitted} emitted ({rate:.2%})",
            rate <= EVICTION_DROP_TOLERANCE,
        )
        for name, hz in TELEM_DEFAULTS.items():
            cfg_set(client, TELEM_KEYS[name], hz)

        if args.include_nvm_erase:
            print("phase: NVM_ERASE worst case (DESTRUCTIVE — requested)")
            seq = client.seq
            probe = stall_probe(
                transport,
                seq,
                codec.MsgId.NVM_ERASE,
                b"\x00\xee\xff\xc0",
                args.ping_interval_ms,
                5.0,
                echo_base,
            )
            s.phases["nvm_erase"] = probe
        else:
            print(
                "phase: NVM_ERASE skipped (destructive; --include-nvm-erase to enable)"
            )

        print("phase: fault audit")
        fault1 = read_fault(client)
        s.phases["fault_after"] = {
            "active_mask": fault1.active_mask,
            "latched_mask": fault1.latched_mask,
            "event_count": fault1.event_count,
            "near_miss_count": fault1.near_miss_count,
            "enc_spike_count": fault1.enc_spike_count,
            "cmd_reject_count": fault1.cmd_reject_count,
            "t_ms": fault1.t_ms,
            "latched": latched_names(fault1.latched_mask),
        }
        bad = [
            n
            for c, n in FAULT_BITS.items()
            if c in DISQUALIFYING_FAULTS and fault1.latched_mask & (1 << (c - 1))
        ]
        s.check(
            "latched faults (loop_overrun/wdt_reset/hard_fault)",
            "none",
            ", ".join(bad) if bad else "none",
            not bad,
        )
    finally:
        client.close()
    return s


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    tgt = ap.add_mutually_exclusive_group(required=True)
    tgt.add_argument("--port", help="CDC serial device, e.g. /dev/ttyACM0")
    tgt.add_argument("--tcp", metavar="HOST:PORT", help="TCP transport (sim self-test)")
    ap.add_argument(
        "--count", type=int, default=50, help="samples for baseline/ACK phases"
    )
    ap.add_argument(
        "--duration",
        type=float,
        default=30.0,
        help="seconds per sustained-load phase (continuity and eviction)",
    )
    ap.add_argument("--ping-interval-ms", type=float, default=20.0)
    ap.add_argument(
        "--include-nvm-erase",
        action="store_true",
        help="ALSO run NVM_ERASE (destroys cal + config blobs, reboots)",
    )
    ap.add_argument("--json", metavar="PATH", help="write machine-readable evidence")
    args = ap.parse_args()

    print(
        f"link_rx_timing — {platform.node()} {platform.release()} "
        f"python {platform.python_version()} @ {time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}"
    )
    s = run(args)
    verdict = all(c.passed for c in s.checks) and s.fatal is None
    print(f"\nVERDICT: {'ALL CHECKS PASS' if verdict else 'FAILURES PRESENT'}")
    if args.json:
        payload = {
            "host": {
                "node": platform.node(),
                "release": platform.release(),
                "python": platform.python_version(),
            },
            "utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "transport": s.transport_desc,
            "budgets_ms": {
                "ack": ACK_BUDGET_MS,
                "slow_ack": SLOW_ACK_BUDGET_MS,
                "link_loss_gap": LINK_LOSS_GAP_MS,
            },
            "phases": s.phases,
            "checks": [
                {
                    "name": c.name,
                    "limit": c.limit,
                    "observed": c.observed,
                    "passed": c.passed,
                }
                for c in s.checks
            ],
            "verdict": "PASS" if verdict else "FAIL",
        }
        with open(args.json, "w") as fh:
            json.dump(payload, fh, indent=2)
        print(f"evidence written: {args.json}")
    return 0 if verdict else 1


if __name__ == "__main__":
    sys.exit(main())
