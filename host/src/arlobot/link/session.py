"""session.py — the window-1 session client (design §3/§4.2, protocol §2–§3).

``LinkClient`` is the single place where the HELLO gate, the free-running
``seq`` counter, window-1 dispatch, and the frozen ACK timeouts/retries
(protocol §3.1–§3.2) exist; CLI, cal, and bridge all drive it. It is
transport-agnostic (any :class:`~arlobot.link.transports.Transport`) and
single-threaded: telemetry received while awaiting an ACK is queued for
the caller instead of being dropped.

Reliability rules implemented here (frozen values from the codec):

* window = 1: one outstanding ACKed command; ``command`` blocks until
  ACK/NACK (§3.1);
* ACK timeout 100 ms, 500 ms for ``CFG_SAVE``/``CAL_WRITE_TABLE`` (§3.2,
  amendment v0.1);
* ≤ 3 retries of the identical frame (idempotent commands, §3.1), then
  :class:`LinkFaultError`;
* ``HELLO`` major-version mismatch is a refusal on both sides (§2):
  ``NACK(VERSION_MISMATCH)`` or a HELLO_ACK echoing a different major
  raises :class:`VersionMismatchError`;
* link loss (transport ``LinkLost``) propagates immediately — reconnect
  is :func:`connect_with_backoff`'s job (ADR-0020/ADR-0026).
"""

from __future__ import annotations

import time
from collections import deque
from collections.abc import Callable, Iterator
from dataclasses import dataclass

from arlobot.gen import codec
from arlobot.gen.codec import Frame, HelloAckFields

from .framing import FrameFramer
from .transports import PortBusyError, ReadTimeout, Transport, TransportError

# Protocol version this client announces in HELLO. The frozen spec is v0
# at amendment v0.6; the sim reports fw 0.0 and echoes the host's pair.
PROTOCOL_MAJOR = 0
PROTOCOL_MINOR = 6

# HELLO's char host_id[16] is exactly 16 ASCII bytes (codec §4).
DEFAULT_HOST_ID = "arlobot-host-001"

# §3.2: 500 ms ACK budget covers exactly these two NVRAM-commit commands.
_SLOW_ACK_MSG_IDS = frozenset({codec.MsgId.CFG_SAVE, codec.MsgId.CAL_WRITE_TABLE})

# Minimum per-read budget handed to the transport in ``poll`` (see the
# floor comment there): keeps TCP sockets out of non-blocking mode.
_MIN_READ_S = 0.001

# ADR-0020 reconnect backoff: 0.5 s → 1 s → 2 s, capped at 5 s.
BACKOFF_FIRST_S = 0.5
BACKOFF_CAP_S = 5.0


class LinkError(Exception):
    """Base class for session-layer failures."""


class VersionMismatchError(LinkError):
    """HELLO refused on protocol major mismatch (§2); session unestablished."""


class LinkFaultError(LinkError):
    """Command retries exhausted (§3.2: "≤ 3, then report link fault")."""


class AckTimeoutError(LinkFaultError):
    """No ACK/NACK arrived within the retry budget (§3.2).

    A subclass of :class:`LinkFaultError` so existing fault handling is
    unchanged; callers that trade retries for latency (teleop ``CMD_VEL``)
    catch this to treat a single missed ACK as a drop rather than a fault.
    """


@dataclass(frozen=True)
class CommandResult:
    """Outcome of one windowed command exchange (§3.1)."""

    msg_id: int
    seq: int
    nack_code: int | None = None

    @property
    def ok(self) -> bool:
        return self.nack_code is None


class LinkClient:
    """Window-1 session client over any byte-stream transport.

    ``clock`` is injected for deterministic tests (design §3 testability
    rule). Telemetry and other unsolicited frames
    observed while waiting for an ACK are queued and returned by
    :meth:`poll`.
    """

    def __init__(
        self,
        transport: Transport,
        *,
        host_id: str = DEFAULT_HOST_ID,
        protocol_major: int = PROTOCOL_MAJOR,
        protocol_minor: int = PROTOCOL_MINOR,
        clock: Callable[[], float] = time.monotonic,
    ) -> None:
        if len(host_id) != 16:
            raise ValueError("host_id must be exactly 16 ASCII characters")
        self._transport = transport
        self._host_id = host_id
        self._major = protocol_major
        self._minor = protocol_minor
        self._clock = clock
        self._framer = FrameFramer()
        self._rx: deque[Frame] = deque()
        self._seq = 0
        self.hello_ack: HelloAckFields | None = None

    @property
    def seq(self) -> int:
        """Next free-running command seq (§1.2: wraps, never reset)."""
        return self._seq

    @property
    def resync_count(self) -> int:
        return self._framer.resync_count

    def hello(self) -> HelloAckFields:
        """Run the HELLO handshake; refuse on major mismatch (§2).

        Raises :class:`VersionMismatchError` on ``NACK(VERSION_MISMATCH)``
        or a HELLO_ACK echoing a different major, :class:`LinkFaultError`
        if retries are exhausted, and propagates :class:`LinkLost`.
        """
        body = codec.hello_encode(
            codec.HelloFields(
                major=self._major, minor=self._minor, host_id=self._host_id
            )
        )
        result, ack_frame = self._exchange(
            codec.MsgId.HELLO, body, expect=codec.MsgId.HELLO_ACK
        )
        if not result.ok:
            if result.nack_code == int(codec.NackCode.VERSION_MISMATCH):
                raise VersionMismatchError(
                    "peer NACK(VERSION_MISMATCH): major refused (§2)"
                )
            raise LinkError(f"HELLO rejected with NACK(err {result.nack_code})")
        assert ack_frame is not None  # expect= guarantees a HELLO_ACK frame
        ack = codec.hello_ack_decode(ack_frame.body)
        if ack.major != self._major:
            raise VersionMismatchError(
                f"peer protocol major {ack.major} refused (host is {self._major})"
            )
        self.hello_ack = ack
        return ack

    def command(
        self, msg_id: int, body: bytes = b"", *, retries: int | None = None
    ) -> CommandResult:
        """Send one ACKed command under window-1 and await ACK/NACK.

        Retries the identical frame ≤ 3 times on timeout (§3.1/§3.2),
        then raises :class:`AckTimeoutError`. A ``NACK`` is a result, not
        an exception: check :attr:`CommandResult.ok`.

        ``retries`` overrides the frozen ≤ 3 budget for callers that
        prefer latency over redundancy (never above 3, which §3.2 caps);
        a stale setpoint is worth fewer attempts than a config write.
        """
        slow = msg_id in _SLOW_ACK_MSG_IDS
        result, _frame = self._exchange(msg_id, body, slow=slow, retries=retries)
        return result

    def send_unacked(self, msg_id: int, body: bytes = b"") -> int:
        """Fire-and-forget send for the ACK-exempt set (§3.4: RAW_MOTOR,
        FAULT_GET, PING). Bypasses the window; returns the seq used."""
        seq = self._next_seq()
        self._transport.write(codec.frame_encode(msg_id, seq, body))
        return seq

    def poll(self, timeout: float = 0.0) -> list[Frame]:
        """Pump the link for up to ``timeout`` s; return queued frames.

        Collects telemetry (and any stale ACK/NACK) outside a command
        exchange. Raises :class:`LinkLost` on transport failure.
        """
        deadline = self._clock() + timeout
        while True:
            self._framer.flush_if_gap(self._clock())
            # Floor the per-read budget: a 0.0 timeout would put a TCP
            # socket in non-blocking mode, where a deadline crossed
            # between iterations surfaces EAGAIN as spurious link loss
            # under load (arlobot-7gi). 1 ms drains whatever is already
            # buffered, which is all a past-deadline read can yield.
            try:
                data = self._transport.read(max(_MIN_READ_S, deadline - self._clock()))
            except ReadTimeout:
                break
            self._dispatch(self._framer.feed(data, self._clock()))
            if self._clock() >= deadline:
                break
        frames = list(self._rx)
        self._rx.clear()
        return frames

    def close(self) -> None:
        self._transport.close()

    def __enter__(  # noqa: PYI034 — Self needs py3.11 (ADR-0014 floor)
        self,
    ) -> LinkClient:
        return self

    def __exit__(self, *exc: object) -> None:
        self.close()

    # -- internals -------------------------------------------------------

    def _next_seq(self) -> int:
        seq = self._seq
        self._seq = (self._seq + 1) & 0xFF
        return seq

    def _exchange(
        self,
        msg_id: int,
        body: bytes,
        *,
        expect: int | None = None,
        slow: bool = False,
        retries: int | None = None,
    ) -> tuple[CommandResult, Frame | None]:
        """Window-1 send + await; returns (result, expected frame or None).

        ``expect=None`` completes on the matching ACK/NACK; ``expect``
        set (HELLO) completes on that msg id. ``retries`` (never above
        the frozen §3.2 cap) overrides the retry budget for latency-
        sensitive callers; ``None`` keeps the frozen default.
        """
        timeout = (
            codec.TIMING_ACK_EXPECTED_SLOW_MS if slow else codec.TIMING_ACK_EXPECTED_MS
        ) / 1000.0
        attempts = 1 + min(
            codec.TIMING_COMMAND_RETRIES if retries is None else retries,
            codec.TIMING_COMMAND_RETRIES,
        )
        seq = self._next_seq()
        frame = codec.frame_encode(msg_id, seq, body)
        for _attempt in range(attempts):
            self._transport.write(frame)
            outcome = self._await_ack(msg_id, seq, timeout, expect)
            if outcome is not None:
                return outcome
        raise AckTimeoutError(
            f"msg 0x{msg_id:02x} seq {seq}: no ACK after {attempts - 1} retries"
        )

    def _await_ack(
        self, msg_id: int, seq: int, timeout: float, expect: int | None
    ) -> tuple[CommandResult, Frame | None] | None:
        """Await the response to one send; None on ACK timeout (retry)."""
        deadline = self._clock() + timeout
        while True:
            self._framer.flush_if_gap(self._clock())
            remaining = deadline - self._clock()
            if remaining <= 0:
                return None
            try:
                data = self._transport.read(remaining)
            except ReadTimeout:
                return None
            # Consume every frame in this read: the first match settles
            # the exchange, but frames coalesced after it in the same
            # transport read are queued for ``poll`` rather than dropped.
            outcome: tuple[CommandResult, Frame | None] | None = None
            for frame in self._framer.feed(data, self._clock()):
                if outcome is not None:
                    self._rx.append(frame)
                    continue
                if expect is not None and frame.msg_id == expect:
                    outcome = (CommandResult(msg_id=msg_id, seq=seq), frame)
                    continue
                verdict = self._match(frame, msg_id, seq)
                if verdict is None:
                    self._rx.append(frame)
                    continue
                _, err = verdict
                outcome = (CommandResult(msg_id=msg_id, seq=seq, nack_code=err), None)
            if outcome is not None:
                return outcome

    @staticmethod
    def _match(frame: Frame, msg_id: int, seq: int) -> tuple[bool, int | None] | None:
        """(nacked, err_code) if ``frame`` answers (msg_id, seq); else None."""
        try:
            if frame.msg_id == codec.MsgId.ACK:
                ref = codec.ack_decode(frame.body)
                if ref.ref_id == msg_id and ref.ref_seq == seq:
                    return False, None
            elif frame.msg_id == codec.MsgId.NACK:
                ref = codec.nack_decode(frame.body)
                if ref.ref_id == msg_id and ref.ref_seq == seq:
                    return True, int(ref.err_code)
        except codec.CodecError:
            return None
        return None

    def _dispatch(self, frames: list[Frame]) -> None:
        self._rx.extend(frames)


def backoff_delays() -> Iterator[float]:
    """ADR-0020 reconnect backoff: 0.5 s → 1 s → 2 s, capped at 5 s."""
    delay = BACKOFF_FIRST_S
    while True:
        yield delay
        delay = min(delay * 2, BACKOFF_CAP_S)


def connect_with_backoff(
    connect_fn: Callable[[], LinkClient],
    *,
    sleep: Callable[[float], None] = time.sleep,
    max_attempts: int | None = None,
) -> LinkClient:
    """Run ``connect_fn`` (open transport + ``HELLO``) with the frozen
    reconnect policy (protocol §3.2 v0.6, ADR-0020/ADR-0026).

    On link loss or transport failure: sleep the backoff (0.5 s → 1 s →
    2 s, cap 5 s), then re-open, re-``flock``, re-``HELLO`` — a fresh
    session, never a resumption. ``PortBusyError`` is terminal (ADR-0026
    decision 2) and propagates immediately without sleeping.
    """
    delays = backoff_delays()
    attempt = 0
    while True:
        attempt += 1
        try:
            return connect_fn()
        except PortBusyError:
            raise
        except (TransportError, LinkFaultError):
            if max_attempts is not None and attempt >= max_attempts:
                raise
            sleep(next(delays))
