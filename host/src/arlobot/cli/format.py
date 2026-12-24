"""Human-readable one-line renderings for CLI output (design §4.2).

Pure formatting only: decode results in, operator text out. No protocol
logic and no I/O here so the verbs own all printing and testing stays
string-comparison simple. The TUI REPL (:mod:`arlobot.tui.repl`) imports
these same builders, so CLI and TUI wording are identical by construction.
"""

from __future__ import annotations

from arlobot.gen import codec

_MODE_NAMES = {int(m): m.name for m in codec.Mode}


def nack_name(code: int | None) -> str:
    """Operator name for a NACK err code (protocol §5.3); hex fallback."""
    if code is None:
        return "UNKNOWN"
    try:
        return codec.NackCode(code).name
    except ValueError:
        return f"ERR_{code}"


def mode_name(mode: int) -> str:
    """STATUS.mode / SET_MODE arg as the §5.2 name; hex fallback."""
    return _MODE_NAMES.get(mode, f"0x{mode:02x}")


def nack_line(msg_id: int, nack_code: int | None) -> str:
    """One-line NACK rejection (protocol §5.3): the rejected command and
    the named error code. Shared by the CLI error path and the TUI REPL
    so both word a rejection identically."""
    try:
        name = codec.MsgId(msg_id).name
    except ValueError:
        name = f"0x{msg_id:02x}"
    return f"{name} rejected: NACK({nack_name(nack_code)})"


def pong_line(
    echoed_ms: int, rtt_ms: float, mismatch_sent_ms: int | None = None
) -> str:
    """PING/PONG result line (§4): echoed t_ms, optional echo-mismatch
    note (the sent value that failed to come back), and the measured RTT."""
    echo = "" if mismatch_sent_ms is None else f" MISMATCH sent {mismatch_sent_ms}"
    return f"pong t_ms={echoed_ms}{echo} rtt={rtt_ms:.1f} ms"


def set_mode_accepted(mode: int) -> str:
    """SET_MODE acceptance line (§5.2)."""
    return f"set_mode({mode_name(mode)}) accepted"


def cmd_vel_accepted(v_m_s: float, w_rad_s: float) -> str:
    """CMD_VEL acceptance line (§4/§5.2) with the commanded values."""
    return f"cmd_vel v={v_m_s:+.3f} m/s w={w_rad_s:+.3f} rad/s accepted (PID mode)"


def estop_accepted() -> str:
    """ESTOP acceptance line (§5.2): the MCU latch is the truth."""
    return "ESTOP asserted: motors cut, latch set (STATUS.flags ESTOP_LATCHED)"


def estop_clear_accepted() -> str:
    """ESTOP_CLEAR acceptance line (§4): the latch released."""
    return "ESTOP latch cleared"


def returned_to_idle() -> str:
    """``cmd`` session-hygiene line: the board was returned to IDLE."""
    return "returned to IDLE"


def format_hello_ack(ack: codec.HelloAckFields) -> str:
    """One-line HELLO_ACK summary (§4): versions, board identity, caps."""
    caps = "+".join(
        name
        for bit, name in ((0, "SIM"), (1, "CAL_TABLES"), (2, "HIGH_RATE_SAMPLE"))
        if ack.caps & (1 << bit)
    )
    return (
        f"protocol {ack.major}.{ack.minor} fw {ack.fw_maj}.{ack.fw_min}.{ack.fw_patch} "
        f"board 0x{ack.board_id:08x} caps[{caps or '-'}] "
        f"max_sample_hz {ack.max_sample_hz} git {ack.git_hash} "
        f"built {ack.build_date}"
    )


def format_status(st: codec.StatusFields) -> str:
    """One-line STATUS summary (§5.1) with decoded mode and flags."""
    # Iterate the declared members (not the value's bits) so composite
    # values render identically on every Python ≥ 3.10.
    names = "+".join(f.name for f in codec.StatusFlag if st.flags & int(f))
    names = names or "-"
    return (
        f"mode={mode_name(st.mode)} flags=0x{st.flags:04x}[{names}] "
        f"cmd_age_ms={st.cmd_age_ms} "
        f"v_cmd={st.v_cmd:+.3f} w_cmd={st.w_cmd:+.3f} "
        f"v_meas={st.v_meas:+.3f} w_meas={st.w_meas:+.3f} "
        f"uptime_ms={st.uptime_ms} pkt={st.packet_number} resync={st.resync_count}"
    )
