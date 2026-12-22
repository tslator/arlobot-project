"""Human-readable one-line renderings for CLI output (design §4.2).

Pure formatting only: decode results in, operator text out. No protocol
logic and no I/O here so the verbs own all printing and testing stays
string-comparison simple.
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
