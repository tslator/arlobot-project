"""supervisor.py — the bridge link supervisor (design §3, protocol §2/§3.2).

Owns the whole link lifecycle, ROS-free (the B2 node drives :meth:`step`
from its executor and implements the sink):

* **connect**: ``flock`` (inside the serial link_factory) → ``HELLO`` →
  B6 telemetry floor. ``PortBusyError`` is **terminal** — it propagates
  so the entry point exits non-zero (v0.6 §2, ADR-0020 decision 1);
  never retried here.
* **supervise**: poll telemetry, publish through the sink, and enforce
  the 500 ms link-loss detector (§3.2) — only telemetry whose body
  decodes cleanly counts as liveness evidence. Muted-STATUS nuance (B6):
  if STATUS goes silent while the bridge's own commands are still ACKed,
  re-raise ``telem.status_hz`` before declaring loss.
* **fail-safe**: one STALE state (design §3): zero ``cmd_vel`` once,
  ``status.stale=true`` at >= 1 Hz, stop ``odom``, ignore ``cmd_vel``
  input. No ``cmd_vel`` buffer exists anywhere — the no-replay rule
  [E134] is structural, not a policy flag.
* **reconnect**: bounded backoff 0.5 s → 1 s → 2 s, cap 5 s (frozen
  schedule from :func:`arlobot.link.backoff_delays`), timer-based so the
  loop never blocks in sleep; on return re-``flock`` + re-``HELLO`` +
  B6 re-apply (§3.2 v0.6). The repeated ``HELLO`` lands the board IDLE
  (§2.2) — motion never auto-resumes.

Single-threaded, clock injected (design §5): one ``step()`` does one
bounded iteration — control/ACK first, telemetry next, relay last
(overload rule R9).
"""

from __future__ import annotations

import time
from collections.abc import Callable
from enum import Enum, auto

from arlobot.gen import codec
from arlobot.link import (
    LinkClient,
    LinkError,
    LinkFaultError,
    LinkLost,
    PortBusyError,
    Transport,
    TransportError,
    VersionMismatchError,
    backoff_delays,
)

from .b6 import B6Session, apply_b6, reraise_b6, restore_b6
from .relay import RelayServer
from .sink import BridgeSink, NullSink

# §3.2 host link-loss detector: no telemetry for 500 ms.
LINK_LOSS_S = codec.TIMING_HOST_LINK_LOSS_MS / 1000.0

# plan §7.1: while stale the bridge keeps publishing ``status`` at >= 1 Hz.
STALE_STATUS_PERIOD_S = 1.0

# Telemetry class (0x2x, §4): any of these refreshes the loss detector,
# but only once its body decodes cleanly with its codec decoder — a
# CRC-valid frame with a malformed body is not usable telemetry and is
# not liveness evidence, so a stream of malformed frames cannot mask
# link loss. STATUS/ODOM decode results are published; ENCODERS/SAMPLE
# bodies are decoded and discarded purely as validation.
_TELEMETRY_IDS = frozenset(
    {
        int(codec.MsgId.STATUS),
        int(codec.MsgId.ODOM),
        int(codec.MsgId.ENCODERS),
        int(codec.MsgId.SAMPLE),
    }
)


class LinkState(Enum):
    """The bridge-local state pair (design §3): LINK_UP / STALE."""

    LINK_UP = auto()
    STALE = auto()


class _RelayTee(Transport):
    """Transport wrapper mirroring every raw byte read off the link to the
    relay ([E110]). Session-blind: bytes are forwarded unparsed; the
    console client's frames and the bridge's own ACKs all pass through
    exactly as the MCU sent them."""

    def __init__(self, inner: Transport, relay: RelayServer | None) -> None:
        self._inner = inner
        self._relay = relay

    def read(self, timeout: float) -> bytes:
        data = self._inner.read(timeout)
        if self._relay is not None and data:
            self._relay.broadcast(data)
        return data

    def write(self, data: bytes) -> None:
        self._inner.write(data)

    def close(self) -> None:
        self._inner.close()


class BridgeSupervisor:
    """Link supervisor: flock → HELLO → B6 → supervise → reconnect."""

    def __init__(
        self,
        link_factory: Callable[[], Transport],
        *,
        sink: BridgeSink | None = None,
        relay: RelayServer | None = None,
        clock: Callable[[], float] = time.monotonic,
        sleep: Callable[[float], None] = time.sleep,
        poll_timeout: float = 0.02,
        log: Callable[[str], None] = lambda message: None,
    ) -> None:
        self._link_factory = link_factory
        self._sink: BridgeSink = sink if sink is not None else NullSink()
        self._relay = relay
        self._clock = clock
        self._sleep = sleep
        self._poll_timeout = poll_timeout
        self._log = log
        self._client: LinkClient | None = None
        self._transport: Transport | None = None
        self._b6: B6Session | None = None
        self.state = LinkState.STALE
        # Whether the sink has been told "stale" and not yet told back.
        # The initial STALE is a not-yet-started state, not an episode,
        # so the first connect must not emit a stale=False edge.
        self._stale_reported = False
        self._ever_connected = False
        self._last_telemetry = 0.0
        self._last_command_acked: float | None = None
        self._muted_reraised = False
        self._pending_cmd: tuple[float, float] | None = None
        self._last_status: codec.StatusFields | None = None
        self._backoff = backoff_delays()
        self._next_attempt: float | None = None
        self._next_stale_status = 0.0

    # -- public surface (used by the B2 node and tests) ------------------

    @property
    def is_stale(self) -> bool:
        return self.state is LinkState.STALE

    def connect_once(self) -> None:
        """One full connect: link_factory (``flock`` for serial) → HELLO →
        B6. Raises :class:`PortBusyError` / :class:`VersionMismatchError`
        terminally (v0.6 §2); on any failure nothing is left open."""
        transport = self._link_factory()
        try:
            tee = _RelayTee(transport, self._relay)
            client = LinkClient(tee, clock=self._clock)
            client.hello()
            b6 = apply_b6(client)
        except Exception:
            try:
                transport.close()
            except Exception:  # noqa: BLE001, S110 — best-effort cleanup
                pass
            raise
        self._transport = tee
        self._client = client
        self._b6 = b6
        self._enter_link_up()

    def submit_cmd_vel(self, v_m_s: float, w_rad_s: float) -> None:
        """ROS ``cmd_vel`` infeed (design §3 command infeed): forwarded
        while LINK_UP, **ignored while stale** (plan §7.1). Latest-value
        slot only — nothing is ever buffered, so nothing can be replayed
        across a reconnect [E134]."""
        if self.state is not LinkState.LINK_UP:
            return
        self._pending_cmd = (float(v_m_s), float(w_rad_s))

    def step(self) -> None:
        """One bounded loop iteration (the 200 ms C15 budget is the B2
        node's responsibility; the core does no unbounded blocking)."""
        now = self._clock()
        if self.state is LinkState.STALE:
            if self._ever_connected:
                self._stale_heartbeat(now)
            self._reconnect_attempt(now)
            return
        self._forward_pending_cmd()
        if self.state is LinkState.STALE:
            return
        self._pump_link(now)
        if self.state is LinkState.STALE:
            return
        self._check_link_loss(now)
        if self.state is LinkState.LINK_UP and self._relay is not None:
            assert self._transport is not None
            try:
                self._relay.service(self._transport.write)
            except LinkLost:
                self.enter_stale("link loss during relay pump")

    def run(self, *, max_steps: int | None = None) -> None:
        """Standalone loop (the B2 node calls :meth:`step` instead)."""
        steps = 0
        while True:
            self.step()
            if self.state is LinkState.STALE:
                self._sleep(0.005)  # never busy-spin between reconnects
            steps += 1
            if max_steps is not None and steps >= max_steps:
                return

    def shutdown(self) -> None:
        """Normal teardown: B6 restore under the ownership guard (v0.6),
        then close (releasing the ``flock``)."""
        if self._client is not None and self._b6 is not None:
            try:
                restore_b6(self._client, self._b6, self._log)
            except (TransportError, LinkError):
                # Link died mid-teardown: abnormal teardown is accepted
                # (v0.6) — the raised live rate persists until board reset.
                self._log("b6: teardown restore skipped (link gone)")
        self._close_session()
        self.state = LinkState.STALE

    def enter_stale(self, reason: str = "") -> None:
        """The single fail-safe path (design §3): every trigger — link
        loss, deadline violation, relay write failure — lands here, and
        the observable representation is always identical [E136]."""
        if self.state is LinkState.STALE:
            return
        self.state = LinkState.STALE
        self._close_session()
        self._pending_cmd = None  # structurally no replay [E134]
        self._log(f"bridge: STALE ({reason or 'unspecified'})")
        self._sink.zero_cmd_vel()  # once per episode (plan §7.1)
        self._sink.set_stale(True)
        self._stale_reported = True
        self._backoff = backoff_delays()
        self._next_attempt = self._clock() + next(self._backoff)
        self._next_stale_status = self._clock() + STALE_STATUS_PERIOD_S

    # -- internals -------------------------------------------------------

    def _enter_link_up(self) -> None:
        self.state = LinkState.LINK_UP
        self._ever_connected = True
        now = self._clock()
        self._last_telemetry = now
        self._last_command_acked = None
        self._muted_reraised = False
        self._pending_cmd = None
        self._backoff = backoff_delays()
        self._next_attempt = None
        if self._stale_reported:
            self._sink.set_stale(False)
            self._stale_reported = False

    def _close_session(self) -> None:
        if self._client is not None:
            try:
                self._client.close()  # closes the fd → releases flock
            except Exception:  # noqa: BLE001, S110 — deliberate swallow
                pass
        self._client = None
        self._transport = None
        self._b6 = None

    def _pump_link(self, now: float) -> None:
        assert self._client is not None
        try:
            frames = self._client.poll(self._poll_timeout)
        except (LinkLost, LinkFaultError) as exc:
            self.enter_stale(f"link fault: {exc}")
            return
        for frame in frames:
            if frame.msg_id not in _TELEMETRY_IDS:
                continue
            # Liveness is earned by a clean decode, not by arrival: a
            # CRC-valid frame whose body fails to decode is skipped and
            # never refreshes the detector (see _TELEMETRY_IDS).
            try:
                if frame.msg_id == int(codec.MsgId.STATUS):
                    status = codec.status_decode(frame.body)
                elif frame.msg_id == int(codec.MsgId.ODOM):
                    odom = codec.odom_decode(frame.body)
                elif frame.msg_id == int(codec.MsgId.ENCODERS):
                    codec.encoders_decode(frame.body)  # validation only
                else:  # SAMPLE
                    codec.sample_decode(frame.body)  # validation only
            except codec.CodecError:
                # CRC-valid but body-invalid: not a ROS-side concern
                # (plan §7.1); the decoder already counted any resync.
                continue
            self._last_telemetry = now
            self._muted_reraised = False
            if frame.msg_id == int(codec.MsgId.STATUS):
                self._last_status = status
                self._sink.publish_status(status, stale=False)
            elif frame.msg_id == int(codec.MsgId.ODOM):
                self._sink.publish_odom(odom)

    def _forward_pending_cmd(self) -> None:
        if self._pending_cmd is None or self._client is None:
            return
        v_m_s, w_rad_s = self._pending_cmd
        self._pending_cmd = None
        body = codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=v_m_s, w_rad_s=w_rad_s))
        try:
            result = self._client.command(int(codec.MsgId.CMD_VEL), body)
        except (LinkLost, LinkFaultError) as exc:
            self.enter_stale(f"link fault during cmd_vel: {exc}")
            return
        if result.ok:
            self._last_command_acked = self._clock()

    def _check_link_loss(self, now: float) -> None:
        if now - self._last_telemetry <= LINK_LOSS_S:
            return
        if (
            not self._muted_reraised
            and self._last_command_acked is not None
            and self._last_command_acked > self._last_telemetry
            and self._client is not None
        ):
            # B6 (§3.2): STATUS silent while our commands are still ACKed
            # is a muted heartbeat, not a dead link — re-raise the floor
            # first and give it one more window before declaring loss.
            self._muted_reraised = True
            self._last_telemetry = now
            self._log("bridge: STATUS muted with live ACKs — re-raising telem floor")
            try:
                reraise_b6(self._client)
            except (TransportError, LinkError) as exc:
                self.enter_stale(f"link fault during B6 re-raise: {exc}")
            return
        self.enter_stale(f"no telemetry for {LINK_LOSS_S * 1000:.0f} ms")

    def _stale_heartbeat(self, now: float) -> None:
        if now >= self._next_stale_status:
            # plan §7.1: status keeps flowing at >= 1 Hz with stale=true.
            self._sink.publish_status(self._last_status, stale=True)
            self._next_stale_status = now + STALE_STATUS_PERIOD_S

    def _reconnect_attempt(self, now: float) -> None:
        if self._next_attempt is None or now < self._next_attempt:
            return
        self._next_attempt = None
        try:
            self.connect_once()
        except (PortBusyError, VersionMismatchError):
            # Terminal by v0.6 §2 / ADR-0026 decision 2: another owner
            # took the port, or the firmware major changed. The entry
            # point exits non-zero; a supervisor never retries silently.
            raise
        except (TransportError, LinkError) as exc:
            delay = next(self._backoff)
            self._log(f"bridge: reconnect failed ({exc}) — retry in {delay:.1f} s")
            self._next_attempt = self._clock() + delay
