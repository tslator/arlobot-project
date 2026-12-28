"""Experimental, in-memory arbitration model; not a bridge implementation."""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum, auto


class Rejected(RuntimeError):
    """The prototype refused an invalid or unauthorized operation."""


class Phase(Enum):
    UNASSIGNED = auto()
    OWNED = auto()
    DRAINING = auto()
    HELLO = auto()
    VERIFY_IDLE = auto()
    OFFLINE = auto()


@dataclass(frozen=True)
class Exchange:
    token: int
    kind: str
    requester: str
    request_id: str


class Broker:
    """Single-threaded model of control transfer around one in-flight request.

    The caller simulates an ordered MCU stream by delivering each HELLO result
    before subsequently observed STATUS frames. No timing or physical-safety
    claim follows from this model.
    """

    def __init__(self) -> None:
        self.phase = Phase.UNASSIGNED
        self.owner: str | None = None
        self.clients: set[str] = set()
        self.inflight: Exchange | None = None
        self.waiting: str | None = None
        self.estop_waiting: Exchange | None = None
        self.sent: list[Exchange] = []
        self.results: list[tuple[str, str, str]] = []
        self._token = 0

    def connect(self, client: str) -> None:
        if client in self.clients:
            raise Rejected("client already connected")
        self.clients.add(client)

    def _exchange(self, kind: str, requester: str, request_id: str) -> Exchange:
        self._token += 1
        return Exchange(self._token, kind, requester, request_id)

    def _send(self, exchange: Exchange) -> None:
        if self.inflight is not None:
            raise RuntimeError("MCU window is occupied")
        self.inflight = exchange
        self.sent.append(exchange)

    def acquire(self, client: str, *, confirmed: bool) -> None:
        self._require_client(client)
        if not confirmed:
            raise Rejected("acquisition not confirmed")
        if self.phase not in (Phase.UNASSIGNED, Phase.OWNED):
            raise Rejected("acquisition unavailable")
        self.owner = None
        self.waiting = client
        if self.inflight is not None or self.estop_waiting is not None:
            self.phase = Phase.DRAINING
        else:
            self._start_hello()

    def submit(self, client: str, request_id: str) -> None:
        self._require_client(client)
        if self.phase is not Phase.OWNED or self.owner != client:
            raise Rejected("not the owner")
        if self.inflight is not None or self.estop_waiting is not None:
            raise Rejected("MCU window is occupied")
        self._send(self._exchange("command", client, request_id))

    def estop(self, client: str, request_id: str) -> None:
        self._require_client(client)
        if self.phase is Phase.OFFLINE:
            raise Rejected("link unavailable")
        if self.estop_waiting is not None:
            raise Rejected("ESTOP already queued")
        exchange = self._exchange("estop", client, request_id)
        if self.inflight is None:
            self._send(exchange)
        else:
            self.estop_waiting = exchange

    def complete(self, token: int, *, success: bool) -> None:
        exchange = self.inflight
        if exchange is None or exchange.token != token:
            raise Rejected("unexpected MCU response")
        self.inflight = None
        if exchange.kind == "hello":
            if self.phase is Phase.HELLO and self.waiting == exchange.requester:
                if not success:
                    self.results.append((exchange.requester, "acquire", "failed"))
                    self.waiting = None
                    self.phase = Phase.UNASSIGNED
                else:
                    self.phase = Phase.VERIFY_IDLE
        else:
            outcome = "ok" if success else "failed"
            self.results.append((exchange.requester, exchange.request_id, outcome))
        self._advance()

    def status(self, *, idle: bool) -> None:
        if (
            self.phase is Phase.VERIFY_IDLE
            and idle
            and self.inflight is None
            and self.estop_waiting is None
        ):
            assert self.waiting is not None
            self.owner = self.waiting
            self.waiting = None
            self.phase = Phase.OWNED
            self.results.append((self.owner, "acquire", "ok"))

    def disconnect(self, client: str) -> None:
        self._require_client(client)
        self.clients.remove(client)
        if self.owner == client or self.waiting == client:
            self.owner = None
            self.waiting = None
            self.phase = Phase.UNASSIGNED
            self.results.append((client, "control", "revoked"))
        self._advance()

    def link_lost(self) -> None:
        if self.owner is not None:
            self.results.append((self.owner, "control", "link lost"))
        if self.waiting is not None:
            self.results.append((self.waiting, "acquire", "link lost"))
        if self.inflight is not None and self.inflight.kind != "hello":
            self.results.append(
                (self.inflight.requester, self.inflight.request_id, "link lost")
            )
        if self.estop_waiting is not None:
            self.results.append(
                (
                    self.estop_waiting.requester,
                    self.estop_waiting.request_id,
                    "link lost",
                )
            )
        self.owner = self.waiting = None
        self.inflight = self.estop_waiting = None
        self.phase = Phase.OFFLINE

    def reconnect(self) -> None:
        if self.phase is not Phase.OFFLINE:
            raise Rejected("link is already online")
        self.phase = Phase.UNASSIGNED

    def _require_client(self, client: str) -> None:
        if client not in self.clients:
            raise Rejected("client not connected")

    def _start_hello(self) -> None:
        assert self.waiting is not None
        self.phase = Phase.HELLO
        self._send(self._exchange("hello", self.waiting, "acquire"))

    def _advance(self) -> None:
        if self.inflight is not None:
            return
        if self.estop_waiting is not None:
            exchange, self.estop_waiting = self.estop_waiting, None
            self._send(exchange)
        elif self.phase is Phase.DRAINING:
            self._start_hello()
