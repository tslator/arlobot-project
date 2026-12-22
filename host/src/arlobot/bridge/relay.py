"""relay.py — the bridge's local TCP relay for console clients ([E110]).

Protocol §2: the bridge owns the serial port (``flock``) and relays
**raw COBS frames** to console clients over a local TCP socket; the MCU
stays session-blind. Session-blind is the hard coupling rule (design §3):
the relay is a byte pump — it never parses, filters, or re-frames
anything, in either direction. Console clients run their own ``HELLO``
end-to-end and the MCU's repeated-``HELLO`` handover (§2.2) arbitrates
control between them.

Single-threaded by design (design §5): the supervisor calls
:meth:`RelayServer.service` once per loop iteration; every socket is
non-blocking, so a stalled console client can never block the link loop.
A client whose outbound buffer overruns is dropped (the loop deadline
C15 outranks telemetry relay, R9).
"""

from __future__ import annotations

import errno
import select
import socket
from collections.abc import Callable

# Per-client outbound cap: a console client that cannot drain this fast is
# disconnected rather than growing the bridge's memory without bound.
MAX_CLIENT_BUFFER = 256 * 1024


class _RelayClient:
    """One console connection with a non-blocking outbound buffer."""

    def __init__(self, sock: socket.socket, addr: object) -> None:
        sock.setblocking(False)
        self.sock = sock
        self.addr = addr
        self.out = bytearray()
        self.dropped = False

    def queue(self, data: bytes) -> None:
        self.out.extend(data)
        if len(self.out) > MAX_CLIENT_BUFFER:
            self.dropped = True

    def flush(self) -> None:
        """Push as much of the buffer as the socket accepts (non-blocking)."""
        while self.out:
            try:
                sent = self.sock.send(bytes(self.out))
            except OSError as exc:
                if exc.errno in (errno.EAGAIN, errno.EWOULDBLOCK, errno.EINTR):
                    return
                self.dropped = True
                return
            if sent <= 0:
                self.dropped = True
                return
            del self.out[:sent]

    def recv(self) -> bytes | None:
        """Non-blocking read; b'' means the client closed, None = no data."""
        try:
            return self.sock.recv(4096)
        except OSError as exc:
            if exc.errno in (errno.EAGAIN, errno.EWOULDBLOCK, errno.EINTR):
                return None
            self.dropped = True
            return None

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass


class RelayServer:
    """Local TCP listener pumping raw bytes between console clients and
    the MCU link. Never parses frames (session-blind, protocol §2)."""

    def __init__(
        self,
        host: str = "127.0.0.1",
        port: int = 0,
        log: Callable[[str], None] = lambda message: None,
    ) -> None:
        self._log = log
        self._listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._listener.bind((host, port))
        self._listener.listen(8)
        self._listener.setblocking(False)
        self._clients: list[_RelayClient] = []
        # Console bytes read while the link was down (write_to_link=None):
        # kept verbatim, flushed to the link in order when it returns —
        # the MCU never saw the gap (session-blind).
        self._held = bytearray()
        self._closed = False

    @property
    def port(self) -> int:
        """The bound port (useful with ``port=0`` for tests)."""
        return int(self._listener.getsockname()[1])

    @property
    def client_count(self) -> int:
        return len(self._clients)

    def broadcast(self, data: bytes) -> None:
        """Mirror link bytes to every console client (raw, unparsed)."""
        if not data:
            return
        for client in self._clients:
            client.queue(data)

    def service(self, write_to_link: Callable[[bytes], None] | None = None) -> None:
        """One non-blocking servicing pass: accept new clients, forward
        console bytes to the link (``write_to_link``, raw), and flush
        buffered link bytes to clients. While the link is down
        (``write_to_link=None``) console bytes are held verbatim and
        delivered in order when the link returns — the MCU never saw
        them, so nothing is dropped or reordered."""
        self._accept_pending()
        if self._held and write_to_link is not None:
            # Link is back: deliver what was held while it was down,
            # in order, before anything newer.
            write_to_link(bytes(self._held))
            self._held.clear()
        for client in list(self._clients):
            data = client.recv()
            if data == b"":
                client.dropped = True  # console client closed
            elif data:
                if write_to_link is not None:
                    write_to_link(data)
                else:
                    self._held.extend(data)
            client.flush()
        self._reap()

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        for client in self._clients:
            client.close()
        self._clients.clear()
        self._listener.close()

    def __enter__(  # noqa: PYI034 — Self needs py3.11 (ADR-0014 floor)
        self,
    ) -> RelayServer:
        return self

    def __exit__(self, *exc: object) -> None:
        self.close()

    # -- internals -------------------------------------------------------

    def _accept_pending(self) -> None:
        while True:
            try:
                ready, _, _ = select.select([self._listener], [], [], 0.0)
                if not ready:
                    return
                conn, addr = self._listener.accept()
            except OSError:
                return
            conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self._clients.append(_RelayClient(conn, addr))

    def _reap(self) -> None:
        alive: list[_RelayClient] = []
        for client in self._clients:
            if client.dropped:
                self._log(f"relay: dropped client {client.addr} (closed or overrun)")
                client.close()
            else:
                alive.append(client)
        self._clients = alive
