"""verbs.py — data-returning one-shot console operations (design §3).

Each function performs one operator action against a HELLO-gated
``LinkClient`` and returns decoded data instead of printing: the CLI
(:mod:`arlobot.cli.verbs`) renders the operator text and owns the
exit-code classes; any future console front end reuses the same logic.
Failures raise :class:`NackRejected` (MCU said NACK) or
:class:`MissingReply` (expected reply missing within its budget); link
faults propagate from the client unchanged. No ``print()`` lives in this
package — incremental output during a stream is delivered through the
optional ``on_frame`` callbacks instead.

This is the one-shot model (drive ``client.poll()`` inline for the
duration of one action); the threaded TUI core is
:class:`~arlobot.console.session.ConsoleSession` and is not used here.
"""

from __future__ import annotations

import time
from collections.abc import Callable
from dataclasses import dataclass

from arlobot.gen import codec
from arlobot.link import LinkClient

# How long a verb waits for one STATUS frame after a mode change, and for
# a PONG after an ACKed PING. Both are generous vs. the frozen budgets
# (protocol §3.2 ACK 100 ms; sim STATUS stream 5 Hz).
_STATUS_LOOKBACK_S = 1.0
_PONG_WAIT_S = 1.0
# Bounded wait so a scripted `status --count N` cannot hang on a quiet link.
_STATUS_COUNT_DEADLINE_S = 10.0

_MODE_ARG = {"idle": codec.Mode.IDLE, "pid": codec.Mode.PID, "raw": codec.Mode.RAW}


class NackRejected(Exception):
    """MCU answered a command with NACK; the renderer maps this to its
    rejection exit class (CLI: 4)."""

    def __init__(self, msg_id: int, nack_code: int | None) -> None:
        super().__init__(f"0x{int(msg_id):02x} rejected: NACK({nack_code})")
        self.msg_id = int(msg_id)
        self.nack_code = nack_code


class MissingReply(Exception):
    """Expected reply never arrived within its budget (CLI exit class 3)."""


@dataclass(frozen=True)
class PingResult:
    """PING/PONG round trip: sent stamp, PONG echo, measured RTT (ms)."""

    t_ms: int
    echoed_ms: int
    rtt_ms: float

    @property
    def matched(self) -> bool:
        return self.t_ms == self.echoed_ms


@dataclass(frozen=True)
class StatusResult:
    """A STATUS stream outcome.

    ``complete`` means the requested ``count`` was reached;
    ``interrupted`` means Ctrl-C ended the stream early (the caller
    decides whether that is a success — the CLI treats it as one).
    """

    frames: tuple[codec.StatusFields, ...]
    interrupted: bool = False
    complete: bool = False


@dataclass(frozen=True)
class ModeResult:
    """SET_MODE accepted; ``status`` is the first STATUS seen after it."""

    mode: int
    status: codec.StatusFields | None


@dataclass(frozen=True)
class CmdResult:
    """CMD_VEL accepted, board returned to IDLE; ``watch`` carries the
    optional live-telemetry stream (None when ``watch_s`` was 0)."""

    watch: StatusResult | None


@dataclass(frozen=True)
class EstopResult:
    """ESTOP/ESTOP_CLEAR accepted; ``status`` is the first STATUS seen."""

    status: codec.StatusFields | None


def _command(client: LinkClient, msg_id: int, body: bytes = b"") -> None:
    """Windowed command; raise :class:`NackRejected` on NACK (§3.1)."""
    result = client.command(msg_id, body)
    if not result.ok:
        raise NackRejected(msg_id, result.nack_code)


def _first_status(
    client: LinkClient, wait_s: float = _STATUS_LOOKBACK_S
) -> codec.StatusFields | None:
    """First STATUS frame seen within ``wait_s`` (best effort)."""
    deadline = time.monotonic() + wait_s
    while time.monotonic() < deadline:
        for frame in client.poll(0.1):
            if frame.msg_id == codec.MsgId.STATUS:
                return codec.status_decode(frame.body)
    return None


def hello_info(client: LinkClient) -> codec.HelloAckFields:
    """The HELLO_ACK from the gate main.py ran (§2); board identity data."""
    ack = client.hello_ack
    if ack is None:
        raise MissingReply("client has no HELLO_ACK (HELLO gate not run)")
    return ack


def run_ping(client: LinkClient) -> PingResult:
    """PING t_ms → PONG echo (§4); report the round-trip time.

    Sent fire-and-forget: the committed sim (session.c) answers PING with
    the PONG echo alone, and the PONG — not an ACK — is the liveness
    answer the operator cares about, so this measures the send→PONG round
    trip. A spec-literal MCU that also ACKs the PING is unaffected: the
    stray ACK simply queues unread. A mismatched echo is returned, not
    raised — the renderer decides whether it is fatal.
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
                return PingResult(
                    t_ms=t_ms,
                    echoed_ms=pong.t_ms,
                    rtt_ms=(time.monotonic() - t0) * 1000.0,
                )
    raise MissingReply("no PONG within 1 s of PING")


def stream_status(
    client: LinkClient,
    count: int | None,
    duration: float | None,
    on_frame: Callable[[codec.StatusFields], None] | None = None,
) -> StatusResult:
    """Collect STATUS frames (§5.1) until ``count``/``duration`` or Ctrl-C.

    ``on_frame`` fires per decoded STATUS as it arrives, so renderers
    stream incrementally. Ctrl-C is captured as ``interrupted`` with
    whatever was seen; a ``count`` the link never delivered within its
    window returns ``complete=False`` (the caller maps that to a link
    abort, not a success).
    """
    if count is not None and duration is None:
        duration = _STATUS_COUNT_DEADLINE_S
    deadline = None if duration is None else time.monotonic() + duration
    frames: list[codec.StatusFields] = []
    try:
        while True:
            for frame in client.poll(0.2):
                if frame.msg_id == codec.MsgId.STATUS:
                    status = codec.status_decode(frame.body)
                    frames.append(status)
                    if on_frame is not None:
                        on_frame(status)
                    if count is not None and len(frames) >= count:
                        return StatusResult(frames=tuple(frames), complete=True)
            if deadline is not None and time.monotonic() >= deadline:
                break
    except KeyboardInterrupt:
        return StatusResult(frames=tuple(frames), interrupted=True)
    return StatusResult(frames=tuple(frames))


def set_mode(client: LinkClient, name: str) -> ModeResult:
    """SET_MODE (§5.2); returns the applied mode plus the first STATUS."""
    mode = int(_MODE_ARG[name])
    _command(
        client,
        codec.MsgId.SET_MODE,
        codec.set_mode_encode(codec.SetModeFields(mode=mode)),
    )
    return ModeResult(mode=mode, status=_first_status(client))


def run_cmd(
    client: LinkClient,
    v_m_s: float,
    w_rad_s: float,
    watch_s: float,
    on_frame: Callable[[codec.StatusFields], None] | None = None,
    on_accepted: Callable[[], None] | None = None,
) -> CmdResult:
    """CMD_VEL in PID mode (§4/§5.2), then return the board to IDLE.

    The one-shot flow always starts from a fresh ``HELLO``, and §2.2
    hands control over with the board forced to IDLE — so PID must be
    entered before the PID-only ``CMD_VEL`` is accepted. The closing
    ``SET_MODE(IDLE)`` is the design §4.2 session-hygiene rule (every
    exit path leaves the board IDLE); ``watch_s`` streams telemetry
    through ``on_frame`` while the command is live. ``on_accepted`` fires
    after CMD_VEL is accepted and before the watch stream, so renderers
    keep the operator-visible ordering without printing here.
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
    if on_accepted is not None:
        on_accepted()
    watch = None
    if watch_s > 0:
        watch = stream_status(client, None, watch_s, on_frame=on_frame)
    _command(
        client,
        codec.MsgId.SET_MODE,
        codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.IDLE))),
    )
    return CmdResult(watch=watch)


def assert_estop(client: LinkClient) -> EstopResult:
    """ESTOP (§5.2): accepted in every mode; the MCU latch is the truth."""
    _command(client, codec.MsgId.ESTOP)
    return EstopResult(status=_first_status(client))


def clear_estop(client: LinkClient) -> EstopResult:
    """ESTOP_CLEAR with the frozen magic (§4); releases the MCU latch."""
    _command(
        client,
        codec.MsgId.ESTOP_CLEAR,
        codec.estop_clear_encode(codec.EstopClearFields(magic=codec.ESTOP_CLEAR_MAGIC)),
    )
    return EstopResult(status=_first_status(client))
