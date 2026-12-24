"""Verb implementations: thin CLI adapters over the console core verbs.

Every verb runs after the ``HELLO`` gate (protocol §2), calls a
data-returning function from :mod:`arlobot.console.verbs`, and renders
the result through :mod:`arlobot.cli.format`. Failures raise
:class:`NackRejection` (MCU said NACK → exit class 4) or :class:`NoReply`
(expected reply missing → exit class 3); link faults propagate from the
client (also class 3). All link interaction lives in the console core;
this module owns only the operator text and the CLI exit-code classes.
"""

from __future__ import annotations

from collections.abc import Callable

from arlobot.console import verbs as core
from arlobot.gen import codec
from arlobot.link import LinkClient

from .format import format_hello_ack, format_status, mode_name, nack_name


class NackRejection(Exception):
    """MCU answered a command with NACK (exit class 4, cal §9)."""

    def __init__(self, msg_id: int, nack_code: int | None) -> None:
        super().__init__(
            f"{codec.MsgId(msg_id).name} rejected: NACK({nack_name(nack_code)})"
        )


class NoReply(Exception):
    """Expected reply never arrived within its budget (exit class 3)."""


def _run(fn: Callable, *args, **kwargs):
    """Call a console verb, translating its errors to the CLI classes so
    main.py's exit-code mapping stays untouched."""
    try:
        return fn(*args, **kwargs)
    except core.NackRejected as exc:
        raise NackRejection(exc.msg_id, exc.nack_code) from exc
    except core.MissingReply as exc:
        raise NoReply(str(exc)) from exc


def _print_status(status: codec.StatusFields) -> None:
    print(format_status(status))


def hello(client: LinkClient) -> int:
    """HELLO handshake; print the board identity from HELLO_ACK (§2)."""
    print(format_hello_ack(_run(core.hello_info, client)))
    return 0


def ping(client: LinkClient) -> int:
    """PING/PONG round trip (§4); report the RTT, flag an echo mismatch.

    A mismatched PONG echo prints first, then aborts (exit class 3) —
    the operator sees exactly what came back before the failure line.
    """
    result = _run(core.run_ping, client)
    echo = "" if result.matched else f" MISMATCH sent {result.t_ms}"
    print(f"pong t_ms={result.echoed_ms}{echo} rtt={result.rtt_ms:.1f} ms")
    if not result.matched:
        raise NoReply(f"PONG echoed {result.echoed_ms}, sent {result.t_ms}")
    return 0


def status(client: LinkClient, count: int | None, duration: float | None) -> int:
    """Stream STATUS frames (§5.1) until ``--count``/``--duration`` or Ctrl-C.

    With neither flag the stream runs until interrupted (exit 0). A
    ``--count`` the link never delivers within its window is a link abort
    (exit class 3), not a success.
    """
    result = _run(core.stream_status, client, count, duration, on_frame=_print_status)
    seen = len(result.frames)
    if result.interrupted:
        print(f"status: interrupted after {seen} frame(s)")
        return 0
    if count is not None and not result.complete:
        raise NoReply(f"status: only {seen} of {count} STATUS frames received")
    if count is None:
        print(f"status: {seen} frame(s) in {duration:.1f} s")
    return 0


def mode(client: LinkClient, name: str) -> int:
    """SET_MODE (§5.2); print the acceptance line, then the first STATUS."""
    result = _run(core.set_mode, client, name)
    print(f"set_mode({mode_name(result.mode)}) accepted")
    if result.status is not None:
        print(format_status(result.status))
    return 0


def cmd(client: LinkClient, v_m_s: float, w_rad_s: float, watch_s: float) -> int:
    """CMD_VEL in PID mode (§4/§5.2), then return the board to IDLE.

    The console core owns the mode dance and the ``--watch`` stream
    (design §4.2 session hygiene); this renders the acceptance line the
    moment CMD_VEL is accepted, the watch summary afterwards, and the
    IDLE confirmation.
    """

    def _accepted() -> None:
        print(f"cmd_vel v={v_m_s:+.3f} m/s w={w_rad_s:+.3f} rad/s accepted (PID mode)")

    result = _run(
        core.run_cmd,
        client,
        v_m_s,
        w_rad_s,
        watch_s,
        on_frame=_print_status,
        on_accepted=_accepted,
    )
    if result.watch is not None:
        seen = len(result.watch.frames)
        if result.watch.interrupted:
            print(f"status: interrupted after {seen} frame(s)")
        else:
            print(f"status: {seen} frame(s) in {watch_s:.1f} s")
    print("returned to IDLE")
    return 0


def estop(client: LinkClient) -> int:
    """ESTOP (§5.2): accepted in every mode; the MCU latch is the truth."""
    result = _run(core.assert_estop, client)
    print("ESTOP asserted: motors cut, latch set (STATUS.flags ESTOP_LATCHED)")
    if result.status is not None:
        print(format_status(result.status))
    return 0


def estop_clear(client: LinkClient) -> int:
    """ESTOP_CLEAR with the frozen magic (§4); releases the MCU latch."""
    result = _run(core.clear_estop, client)
    print("ESTOP latch cleared")
    if result.status is not None:
        print(format_status(result.status))
    return 0
