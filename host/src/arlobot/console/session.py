"""session.py — the console session core (framework-agnostic, no Textual).

``ConsoleSession`` owns a transport plus a :class:`~arlobot.link.LinkClient`
and presents the three things a console UI needs:

* **one reader thread** that exclusively owns the ``LinkClient`` (the
  client is documented single-threaded, so no other thread may touch it):
  each iteration drains the command paths first, else runs
  ``client.poll()`` and feeds decoded STATUS/PONG/telemetry into the
  shared :class:`~arlobot.console.telemetry.TelemetryStore`;
* **command paths** serialized through the reader (window-1 is then
  structural): ordinary commands ride a FIFO; ``ESTOP`` uses a
  single priority slot checked *before* the FIFO every iteration, so it
  preemns queued work; ``CMD_VEL`` uses a single latest-value slot
  overwritten in place — teleop is state, not a stream of events, so
  intermediates are dropped rather than replayed; ``submit_priority``
  adds a bounded ACKed-command path drained ahead of the FIFO, so a
  caller (the TUI quit stop pair) can hand a command to the reader and
  await its ACK without touching the client from its own thread;
* **a ConsoleEvent stream** via callbacks (see
  :mod:`arlobot.console.events`): connected / disconnected / link-lost /
  status-updated / command-result.

``clock`` is injected per the existing link convention (design §3
testability rule); tests drive a fake clock and the fake transport's
scripted-peer replies with no sleeps. ``connect()`` runs the HELLO
gate before the reader starts; ``shutdown()`` sets the stop event,
purges every pending session-bound command (FIFO, priority slot,
priority queue, CMD_VEL slot — a pending ``submit_priority`` handle
settles with an error like any other queued work), joins the thread,
and closes the transport cleanly
even if the reader is parked inside a ``poll`` (the poll timeout
bounds the wait, and the reader's teardown closes the transport on
every exit path). The same purge runs at link-death detection, so a
command queued in one HELLO session — e.g. a mode change followed by
motion — can never execute in the next one.
"""

from __future__ import annotations

import queue
import threading
import time
from collections import deque
from collections.abc import Callable
from dataclasses import dataclass

from arlobot.gen import codec
from arlobot.gen.codec import Frame
from arlobot.link import (
    AckTimeoutError,
    CommandResult,
    LinkClient,
    LinkFaultError,
    LinkLost,
    Transport,
    TransportError,
)

from .events import ConsoleEvent, ConsoleEventKind, EventRegistry
from .telemetry import TelemetryStore, is_telemetry

# Per-poll budget for the reader thread: bounds shutdown latency and the
# staleness of the store without busy-spinning a real transport.
DEFAULT_POLL_TIMEOUT_S = 0.02

#: Consecutive un-ACKed ``CMD_VEL`` sends that count as link death.
#: Teleop sends with ``retries=0`` (see :meth:`ConsoleSession._execute`),
#: so this is ~5 x the frozen 100 ms ACK budget — the same half-second
#: silence §3.2 treats as link loss, reached through the command path
#: instead of the starved poll path.
CMD_VEL_ACK_TIMEOUT_LIMIT = 5


class ConsoleNotConnectedError(RuntimeError):
    """A console command was submitted without an established session."""


@dataclass(frozen=True)
class _Command:
    """One queued request as the reader thread sees it."""

    msg_id: int
    body: bytes
    is_ping: bool = False
    ack: "PriorityAck | None" = None


class PriorityAck:
    """Awaitable outcome of one :meth:`ConsoleSession.submit_priority` command.

    The reader thread settles the handle through the normal ``_execute``
    path — success publishes the ordinary COMMAND_RESULT *and* resolves
    the handle; an ACK timeout settles the handle with the link's own
    exception without declaring link death (the submitter decides what a
    missed stop means); a genuine link fault or a purge settles it with
    that error. :meth:`wait` bounds the caller's wall-clock wait so a
    dead link can never hang a quit path.
    """

    def __init__(self) -> None:
        self._done = threading.Event()
        self._result: CommandResult | None = None
        self._error: BaseException | None = None

    def wait(self, timeout: float) -> CommandResult:
        """Block until the reader reports the outcome (wall-clock bound).

        Returns the :class:`~arlobot.link.CommandResult` (a NACK is a
        result, not an exception, mirroring ``LinkClient.command``).
        Raises whatever the link raised, a
        :class:`ConsoleNotConnectedError` when the command was purged
        before it could run, or :class:`AckTimeoutError` when ``timeout``
        elapsed first — the command may still land after that.
        """
        if not self._done.wait(timeout):
            raise AckTimeoutError(f"no ACK within {timeout:.3f}s")
        if self._error is not None:
            raise self._error
        assert self._result is not None
        return self._result

    def _set_result(self, result: CommandResult) -> None:
        self._result = result
        self._done.set()

    def _set_error(self, error: BaseException) -> None:
        self._error = error
        self._done.set()


class ConsoleSession:
    """Transport + LinkClient owner with a single reader thread.

    ``transport_factory`` opens the link (same contract as the bridge's
    ``link_factory``); ``clock`` is injected for deterministic tests.
    All public methods are thread-safe.
    """

    def __init__(
        self,
        transport_factory: Callable[[], Transport],
        *,
        clock: Callable[[], float] = time.monotonic,
        poll_timeout: float = DEFAULT_POLL_TIMEOUT_S,
        host_id: str | None = None,
        store: TelemetryStore | None = None,
        join_timeout: float = 5.0,
        on_error: Callable[[BaseException], None] = lambda exc: None,
    ) -> None:
        self._transport_factory = transport_factory
        self._clock = clock
        self._poll_timeout = poll_timeout
        self._host_id = host_id
        self._join_timeout = join_timeout
        self.store = store if store is not None else TelemetryStore()
        self.events = EventRegistry(on_error=on_error)
        self._client: LinkClient | None = None
        self._transport: Transport | None = None
        self._thread: threading.Thread | None = None
        self._stop = threading.Event()
        self._fifo: queue.Queue[_Command] = queue.Queue()
        self._slot_lock = threading.Lock()
        self._priority: _Command | None = None  # ESTOP: one slot, latest wins
        # submit_priority queue: drained FIFO, ahead of the CMD_VEL slot
        # and the ordinary FIFO, so a handed-off stop preempts queued work.
        self._priority_q: deque[_Command] = deque()
        self._cmd_vel: _Command | None = None  # teleop: latest value only
        self._cmd_vel_drops = 0  # intermediates overwritten before send
        self._cmd_vel_ack_timeouts = 0  # consecutive CMD_VEL sends with no ACK
        self._ping_sent_at: float | None = None
        self._close_lock = threading.Lock()
        self._transport_closed = True
        self._link_died = False

    # -- public surface ------------------------------------------------------

    @property
    def hello_ack(self) -> codec.HelloAckFields | None:
        return self._client.hello_ack if self._client is not None else None

    @property
    def connected(self) -> bool:
        return self._thread is not None and self._thread.is_alive()

    def subscribe(
        self, callback: Callable[[ConsoleEvent], None]
    ) -> Callable[[ConsoleEvent], None]:
        """Register an event callback (runs on the reader thread)."""
        return self.events.subscribe(callback)

    def unsubscribe(self, callback: Callable[[ConsoleEvent], None]) -> None:
        self.events.unsubscribe(callback)

    def connect(self) -> codec.HelloAckFields:
        """Open the transport, run the HELLO gate, start the reader.

        Raises whatever ``transport_factory`` / ``hello()`` raise
        (:class:`PortBusyError`, :class:`VersionMismatchError`, …); on
        any failure nothing is left open and no thread is started.
        """
        if self._client is not None:
            raise RuntimeError("ConsoleSession already connected")
        transport = self._transport_factory()
        try:
            kwargs: dict = {"clock": self._clock}
            if self._host_id is not None:
                kwargs["host_id"] = self._host_id
            client = LinkClient(transport, **kwargs)
            ack = client.hello()
        except Exception:
            try:
                transport.close()
            except Exception:  # noqa: BLE001, S110 — best-effort cleanup
                pass
            raise
        self._transport = transport
        self._client = client
        self._transport_closed = False
        self._link_died = False
        self._stop.clear()
        self.store.note_link_up(self._clock())
        self._thread = threading.Thread(
            target=self._run, name="console-reader", daemon=True
        )
        self._thread.start()
        self.events.publish(ConsoleEvent(ConsoleEventKind.CONNECTED, ack))
        return ack

    def submit(self, msg_id: int, body: bytes = b"") -> None:
        """Queue an ordinary ACKed command on the FIFO (window-1 order)."""
        self._require_client()
        self._fifo.put(_Command(int(msg_id), bytes(body)))

    def submit_priority(self, msg_id: int, body: bytes = b"") -> PriorityAck:
        """Queue an ACKed command ahead of the ordinary FIFO and await-ably
        execute it on the reader thread; returns the ACK handle.

        This is the thread-safe way for a UI thread to hand a command to
        the link without touching the (single-threaded) ``LinkClient``
        itself: the reader runs it through the normal ``_execute`` path
        with the frozen ACK budget, and the returned
        :class:`PriorityAck` resolves with the result (or the link's
        error). Drain order: ESTOP slot → priority queue → CMD_VEL slot
        → FIFO, so a stop pair submitted here preempts queued work but
        never outranks an ESTOP. Like every pending command, an item
        still queued when ``shutdown()`` or a link death purges the
        session settles its handle with an error rather than hanging
        the waiter.
        """
        self._require_client()
        ack = PriorityAck()
        with self._slot_lock:
            self._priority_q.append(_Command(int(msg_id), bytes(body), ack=ack))
        return ack

    def send_estop(self) -> None:
        """Put ESTOP in the priority slot (checked before the FIFO).

        One slot, latest wins: a second ESTOP before the first is sent
        is a no-op in effect, so the slot can never grow.
        """
        self._require_client()
        with self._slot_lock:
            self._priority = _Command(int(codec.MsgId.ESTOP), b"")

    def send_cmd_vel(self, v_m_s: float, w_rad_s: float) -> None:
        """Overwrite the latest-value ``CMD_VEL`` slot (teleop is state).

        Intermediates are dropped by design: the reader always sends the
        freshest velocity, never a replayed queue.
        """
        self._require_client()
        body = codec.cmd_vel_encode(
            codec.CmdVelFields(v_m_s=float(v_m_s), w_rad_s=float(w_rad_s))
        )
        with self._slot_lock:
            if self._cmd_vel is not None:
                self._cmd_vel_drops += 1  # overwritten before the reader took it
            self._cmd_vel = _Command(int(codec.MsgId.CMD_VEL), body)

    @property
    def cmd_vel_drops(self) -> int:
        """How many ``CMD_VEL`` the session dropped: intermediates the
        latest-value slot overwrote before the reader took them, plus
        sends the robot never ACKed (see :meth:`_execute`)."""
        with self._slot_lock:
            return self._cmd_vel_drops

    def ping(self) -> None:
        """Queue a fire-and-forget PING; the reader records the PONG RTT
        in the store when the echo arrives (mirrors ``arlo ping``)."""
        self._require_client()
        self._fifo.put(_Command(int(codec.MsgId.PING), b"", is_ping=True))

    def shutdown(self) -> bool:
        """Stop the reader, purge pending commands, join, close transport.

        Idempotent. Returns ``True`` when the reader stopped (or was
        never running) and ``False`` when it was still alive after
        ``join_timeout`` — the caller cannot assume a clean stop, and
        the closed transport bounds whatever the parked reader does
        when it finally wakes. Pending commands are purged *before*
        the join so even an unstoppable reader cannot execute them
        after this call: the FIFO, both slots, and the priority queue
        (a submit_priority handle still queued settles with an error),
        so a caller that wants its priority commands delivered must
        await its handles *before* calling this.
        """
        self._stop.set()
        self._purge_pending()
        stopped = True
        thread = self._thread
        if thread is not None:
            thread.join(self._join_timeout)
            stopped = not thread.is_alive()
            self._thread = None
        self._close_transport()
        if self._client is not None and not self._link_died:
            self._client = None
            self.events.publish(ConsoleEvent(ConsoleEventKind.DISCONNECTED, "shutdown"))
        else:
            self._client = None
        return stopped

    # -- reader thread ---------------------------------------------------------

    def _run(self) -> None:
        """The one reader loop: commands first, else poll + ingest."""
        assert self._client is not None
        # Hold a local reference: shutdown() may clear ``self._client``
        # after a join timeout while this thread is mid-command, and the
        # reader must finish its current iteration on its own client.
        client = self._client
        try:
            while not self._stop.is_set():
                command = self._take_command()
                try:
                    if command is not None:
                        if not self._execute(client, command):
                            return  # link died; disconnected already published
                        # Telemetry that arrived during the command's
                        # ACK wait sits in the client's queue; drain it
                        # after every command. A held teleop key refills
                        # the CMD_VEL slot faster than the loop cycles,
                        # so polling only in the idle gaps starves STATUS
                        # ingestion (frozen v_meas readout) and the
                        # store's link-loss check (bead arlobot-yoqe).
                        frames = client.poll(0.0)
                    else:
                        frames = client.poll(self._poll_timeout)
                except (LinkLost, LinkFaultError, TransportError) as exc:
                    self._die(f"link fault: {exc}")
                    return
                now = self._clock()
                for frame in frames:
                    self._ingest(frame, now)
                if self.store.check_link_loss(now):
                    self.events.publish(ConsoleEvent(ConsoleEventKind.LINK_LOST))
        finally:
            self._close_transport()

    def _take_command(self) -> _Command | None:
        """Priority slot → priority queue → CMD_VEL slot → FIFO (never more than one)."""
        with self._slot_lock:
            command, self._priority = self._priority, None
            if command is None and self._priority_q:
                command = self._priority_q.popleft()
            if command is None:
                command, self._cmd_vel = self._cmd_vel, None
        if command is not None:
            return command
        try:
            return self._fifo.get_nowait()
        except queue.Empty:
            return None

    def _execute(self, client: LinkClient, command: _Command) -> bool:
        """Run one command on the (thread-owned) client; False = link died."""
        result: CommandResult
        try:
            if command.is_ping:
                # Fire-and-forget like ``arlo ping``: the committed sim
                # answers PING with the PONG echo alone, and the PONG —
                # not an ACK — is the liveness answer.
                self._ping_sent_at = self._clock()
                t_ms = int(self._clock() * 1000.0) & 0xFFFFFFFF
                client.send_unacked(
                    command.msg_id, codec.ping_encode(codec.PingFields(t_ms=t_ms))
                )
                return True
            if command.ack is None and command.msg_id == int(codec.MsgId.CMD_VEL):
                # Teleop is state, not a stream: a slow ACK must never
                # burn the full retry budget here, because a held key
                # refills the slot faster than a stalled link drains it
                # and the blocked reader starves the poll (and the
                # link-loss check) behind it. One attempt; a single
                # timeout is just another drop, and only sustained
                # silence — CMD_VEL_ACK_TIMEOUT_LIMIT in a row — is a
                # fault. The MCU's own CMD_VEL timeout covers the robot.
                # A *priority* CMD_VEL (a quit-path stop) is a one-shot
                # event, not teleop state: it takes the full-budget
                # branch below so its ACK contract matches the other
                # stop command's.
                try:
                    result = client.command(command.msg_id, command.body, retries=0)
                except AckTimeoutError:
                    self._cmd_vel_ack_timeouts += 1
                    with self._slot_lock:
                        self._cmd_vel_drops += 1
                    if self._cmd_vel_ack_timeouts >= CMD_VEL_ACK_TIMEOUT_LIMIT:
                        self._die(
                            f"no ACK for {self._cmd_vel_ack_timeouts} "
                            "consecutive CMD_VEL"
                        )
                        return False
                    return True
            else:
                result = client.command(command.msg_id, command.body)
        except AckTimeoutError as exc:
            if command.ack is not None:
                # A priority stop that earns no ACK is reported to its
                # waiter, not declared link death: the quit path hands
                # off the zero/IDLE pair one at a time and each command
                # gets its own frozen budget, exactly as when the UI
                # thread called ``client.command`` directly.
                command.ack._set_error(exc)
                return True
            self._die(f"link fault during command 0x{command.msg_id:02x}: {exc}")
            return False
        except (LinkLost, LinkFaultError, TransportError) as exc:
            if command.ack is not None:
                command.ack._set_error(exc)
            self._die(f"link fault during command 0x{command.msg_id:02x}: {exc}")
            return False
        self._cmd_vel_ack_timeouts = 0
        self.events.publish(ConsoleEvent(ConsoleEventKind.COMMAND_RESULT, result))
        if command.ack is not None:
            command.ack._set_result(result)
        return True

    def _ingest(self, frame: Frame, now: float) -> None:
        """Feed one polled frame into the store and the event stream."""
        try:
            if frame.msg_id == int(codec.MsgId.STATUS):
                fields = codec.status_decode(frame.body)
                self.store.record_status(fields, now)
                self.events.publish(
                    ConsoleEvent(ConsoleEventKind.STATUS_UPDATED, fields)
                )
            elif frame.msg_id == int(codec.MsgId.PONG):
                sent_at = self._ping_sent_at
                self._ping_sent_at = None
                if sent_at is not None:
                    self.store.record_pong_rtt(now - sent_at, now)
            elif is_telemetry(frame.msg_id):
                self.store.record_telemetry(now)
        except codec.CodecError:
            return  # CRC-valid but body-invalid: skip the frame

    def _die(self, reason: str) -> None:
        """Link death observed by the reader: flag loss once, purge any
        commands still queued for this (now dead) session, announce,
        and let the ``finally`` in :meth:`_run` close the transport."""
        self._link_died = True
        self._purge_pending()
        self.store.note_link_down()
        self.events.publish(ConsoleEvent(ConsoleEventKind.DISCONNECTED, reason))

    def _purge_pending(self) -> None:
        """Discard every pending session-bound command so nothing queued
        in this session can execute after a reconnect (bead
        arlobot-47w9.1): drain the FIFO, clear the ESTOP priority and
        CMD_VEL latest-value slots, settle every queued priority handle
        with an error (its waiter must learn the command died, not wait
        out its own budget), and reset the per-session counters that a
        stale command could corrupt (the CMD_VEL ACK streak and the
        in-flight PING stamp). ``cmd_vel_drops`` is deliberately
        *not* reset: it is a cumulative diagnostic for the TUI, not
        pending state."""
        while True:
            try:
                self._fifo.get_nowait()
            except queue.Empty:
                break
        with self._slot_lock:
            self._priority = None
            self._cmd_vel = None
            purged = list(self._priority_q)
            self._priority_q.clear()
        for command in purged:
            if command.ack is not None:
                command.ack._set_error(
                    ConsoleNotConnectedError(
                        "priority command purged before it could run"
                    )
                )
        self._cmd_vel_ack_timeouts = 0
        self._ping_sent_at = None

    # -- internals ---------------------------------------------------------

    def _require_client(self) -> None:
        if self._client is None:
            raise ConsoleNotConnectedError("ConsoleSession is not connected")

    def _close_transport(self) -> None:
        with self._close_lock:
            if self._transport_closed:
                return
            self._transport_closed = True
        try:
            if self._transport is not None:
                self._transport.close()
        except Exception:  # noqa: BLE001, S110 — deliberate swallow
            pass
