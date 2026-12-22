"""Verb implementations: one or a few ``LinkClient`` calls each (design §3).

Every verb runs after the ``HELLO`` gate (protocol §2) and prints its
result to stdout; failures raise :class:`NackRejection` (MCU said NACK →
exit class 4) or :class:`NoReply` (expected reply missing → exit class 3);
link faults propagate from the client (also class 3). No retry, window,
or framing logic lives here — :class:`arlobot.link.LinkClient` owns all
of it.
"""

from __future__ import annotations

import time

from arlobot.gen import codec
from arlobot.link import LinkClient

from .format import format_hello_ack, format_status, mode_name, nack_name

# How long a verb waits for one STATUS frame after a mode change, and for
# a PONG after an ACKed PING. Both are generous vs. the frozen budgets
# (protocol §3.2 ACK 100 ms; sim STATUS stream 5 Hz).
_STATUS_LOOKBACK_S = 1.0
_PONG_WAIT_S = 1.0
# Bounded wait so a scripted `status --count N` cannot hang on a quiet link.
_STATUS_COUNT_DEADLINE_S = 10.0

_MODE_ARG = {"idle": codec.Mode.IDLE, "pid": codec.Mode.PID, "raw": codec.Mode.RAW}


class NackRejection(Exception):
    """MCU answered a command with NACK (exit class 4, cal §9)."""

    def __init__(self, msg_id: int, nack_code: int | None) -> None:
        super().__init__(
            f"{codec.MsgId(msg_id).name} rejected: NACK({nack_name(nack_code)})"
        )


class NoReply(Exception):
    """Expected reply never arrived within its budget (exit class 3)."""


def _command(client: LinkClient, msg_id: int, body: bytes = b"") -> None:
    """Windowed command; raise :class:`NackRejection` on NACK (§3.1)."""
    result = client.command(msg_id, body)
    if not result.ok:
        raise NackRejection(msg_id, result.nack_code)


def _print_status(frame, msg_id: int) -> bool:
    """Print ``frame`` if it is a STATUS telemetry frame; True if printed."""
    if frame.msg_id == msg_id:
        print(format_status(codec.status_decode(frame.body)))
        return True
    return False


def _await_status(client: LinkClient, wait_s: float = _STATUS_LOOKBACK_S) -> None:
    """Print the first STATUS frame seen within ``wait_s`` (best effort)."""
    deadline = time.monotonic() + wait_s
    while time.monotonic() < deadline:
        for frame in client.poll(0.1):
            if _print_status(frame, codec.MsgId.STATUS):
                return


def hello(client: LinkClient) -> int:
    """HELLO handshake; print the board identity from HELLO_ACK (§2)."""
    print(format_hello_ack(client.hello_ack))
    return 0


def ping(client: LinkClient) -> int:
    """PING t_ms → PONG echo (§4); report the round-trip time.

    Sent fire-and-forget: the committed sim (session.c) answers PING with
    the PONG echo alone, and the PONG — not an ACK — is the liveness
    answer the operator cares about, so the verb measures the send→PONG
    round trip. A spec-literal MCU that also ACKs the PING is unaffected:
    the stray ACK simply queues unread.
    """
    t_ms = time.monotonic_ns() // 1_000_000 & 0xFFFFFFFF
    t0 = time.monotonic()
    client.send_unacked(
        codec.MsgId.PING, codec.ping_encode(codec.PingFields(t_ms=t_ms))
    )
    deadline = t0 + _PONG_WAIT_S
    while time.monotonic() < deadline:
        for frame in client.poll(0.05):
            if frame.msg_id == codec.MsgId.PONG:
                pong = codec.pong_decode(frame.body)
                rtt_ms = (time.monotonic() - t0) * 1000.0
                echo = "" if pong.t_ms == t_ms else f" MISMATCH sent {t_ms}"
                print(f"pong t_ms={pong.t_ms}{echo} rtt={rtt_ms:.1f} ms")
                if pong.t_ms != t_ms:
                    raise NoReply(f"PONG echoed {pong.t_ms}, sent {t_ms}")
                return 0
    raise NoReply("no PONG within 1 s of PING")


def status(client: LinkClient, count: int | None, duration: float | None) -> int:
    """Stream STATUS frames (§5.1) until ``--count``/``--duration`` or Ctrl-C.

    With neither flag the stream runs until interrupted (exit 0). A
    ``--count`` the link never delivers within its window is a link abort
    (exit class 3), not a success.
    """
    if count is not None and duration is None:
        duration = _STATUS_COUNT_DEADLINE_S
    deadline = None if duration is None else time.monotonic() + duration
    seen = 0
    try:
        while True:
            for frame in client.poll(0.2):
                if _print_status(frame, codec.MsgId.STATUS):
                    seen += 1
                    if count is not None and seen >= count:
                        return 0
            if deadline is not None and time.monotonic() >= deadline:
                break
    except KeyboardInterrupt:
        print(f"status: interrupted after {seen} frame(s)")
        return 0
    if count is not None:
        raise NoReply(f"status: only {seen} of {count} STATUS frames received")
    print(f"status: {seen} frame(s) in {duration:.1f} s")
    return 0


def mode(client: LinkClient, name: str) -> int:
    """SET_MODE (§5.2); print the resulting STATUS once it arrives."""
    _command(
        client,
        codec.MsgId.SET_MODE,
        codec.set_mode_encode(codec.SetModeFields(mode=int(_MODE_ARG[name]))),
    )
    print(f"set_mode({mode_name(int(_MODE_ARG[name]))}) accepted")
    _await_status(client)
    return 0


def cmd(client: LinkClient, v_m_s: float, w_rad_s: float, watch_s: float) -> int:
    """CMD_VEL in PID mode (§4/§5.2), then return the board to IDLE.

    The one-shot CLI always starts from a fresh ``HELLO``, and §2.2 hands
    control over with the board forced to IDLE — so ``cmd`` must enter PID
    itself for the PID-only ``CMD_VEL`` to be accepted. The closing
    ``SET_MODE(IDLE)`` is the design §4.2 session-hygiene rule (every exit
    path leaves the board IDLE); ``--watch`` streams telemetry while the
    command is live so the operator sees the plant respond.
    """
    _command(
        client,
        codec.MsgId.SET_MODE,
        codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))),
    )
    _command(
        client,
        codec.MsgId.CMD_VEL,
        codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=v_m_s, w_rad_s=w_rad_s)),
    )
    print(f"cmd_vel v={v_m_s:+.3f} m/s w={w_rad_s:+.3f} rad/s accepted (PID mode)")
    if watch_s > 0:
        status(client, None, watch_s)
    _command(
        client,
        codec.MsgId.SET_MODE,
        codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.IDLE))),
    )
    print("returned to IDLE")
    return 0


def estop(client: LinkClient) -> int:
    """ESTOP (§5.2): accepted in every mode; the MCU latch is the truth."""
    _command(client, codec.MsgId.ESTOP)
    print("ESTOP asserted: motors cut, latch set (STATUS.flags ESTOP_LATCHED)")
    _await_status(client)
    return 0


def estop_clear(client: LinkClient) -> int:
    """ESTOP_CLEAR with the frozen magic (§4); releases the MCU latch."""
    _command(
        client,
        codec.MsgId.ESTOP_CLEAR,
        codec.estop_clear_encode(codec.EstopClearFields(magic=codec.ESTOP_CLEAR_MAGIC)),
    )
    print("ESTOP latch cleared")
    _await_status(client)
    return 0
