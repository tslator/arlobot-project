"""transports.py — byte-stream transport bindings for the link (design §3).

One minimal blocking interface — ``read``/``write``/``close`` — with three
bindings: TCP (sim), the bridge relay socket (raw COBS frames, session-
blind), and USB CDC serial via pyserial. Transports never parse protocol
frames (design §3 coupling rule); framing lives in :mod:`.framing`.

Serial semantics are frozen by ADR-0026 and implemented verbatim:

* connect: resolve a replug-stable path (prefer ``/dev/serial/by-id``)
  → open (``rtscts=False``, ``dsrdtr=False``, ``baudrate=1_000_000``)
  → ``flock(LOCK_EX | LOCK_NB)`` on ``Serial.fileno()`` → HELLO (the
  session layer sends HELLO after ``open`` returns);
* ``flock`` contention (``EWOULDBLOCK``) closes the port and raises
  :class:`PortBusyError` ("port busy — use --via-bridge", exit class 5);
  it is terminal — never retried here;
* any read failure, zero-length read (EOF), or write failure is link
  loss: close the fd (the ``flock`` releases with it) and raise
  :class:`LinkLost`. No errno branching (ADR-0026 decision 4).

``pyserial`` is imported lazily inside the default factory so TCP/relay
users never pay the import and tests can inject fake serial objects.
"""

from __future__ import annotations

import errno
import fcntl
import os
import select
import socket
from collections.abc import Callable

# ADR-0026 decision 3: nominal baud (CDC-ignored, protocol §1).
DEFAULT_BAUDRATE = 1_000_000

# udev's replug-stable symlink directory (ADR-0026 decision 3).
BY_ID_DIR = "/dev/serial/by-id"

# cal §9 exit-code class for precondition/port-busy errors.
EXIT_PORT_BUSY = 5


class TransportError(Exception):
    """Base class for transport failures."""


class ReadTimeout(TransportError):
    """No bytes arrived within the read timeout (not a link loss)."""


class LinkLost(TransportError):
    """EOF, device error, or socket failure: the link is gone (ADR-0026)."""


class PortBusyError(TransportError):
    """``flock`` contention on the serial node (protocol §2 [E110]).

    Terminal by ADR-0026 decision 2: the caller reports the frozen
    diagnostic and exits with class 5; no silent retry loop.
    """

    MESSAGE = "port busy — use --via-bridge"
    exit_code = EXIT_PORT_BUSY

    def __init__(self, port: str | None = None) -> None:
        super().__init__(f"{port}: {self.MESSAGE}" if port else self.MESSAGE)
        self.port = port


class Transport:
    """Blocking byte-stream interface (design §3).

    ``read`` returns one non-empty chunk or raises :class:`ReadTimeout`
    (nothing yet) or :class:`LinkLost` (EOF/device failure). ``write``
    sends all bytes or raises :class:`LinkLost`.
    """

    def read(self, timeout: float) -> bytes:
        raise NotImplementedError

    def write(self, data: bytes) -> None:
        raise NotImplementedError

    def close(self) -> None:
        raise NotImplementedError

    def __enter__(  # noqa: PYI034 — Self needs py3.11 (ADR-0014 floor)
        self,
    ) -> Transport:
        return self

    def __exit__(self, *exc: object) -> None:
        self.close()


class TcpTransport(Transport):
    """TCP link transport (sim peer, bridge relay socket).

    Sets ``TCP_NODELAY`` on every link socket before any frame traffic —
    the frozen B7 requirement (protocol §1.3): Nagle batching would
    coalesce small COBS frames past the 50 ms byte-gap window.
    """

    def __init__(self, sock: socket.socket) -> None:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self._sock = sock
        self._closed = False

    @classmethod
    def connect(
        cls, host: str, port: int, connect_timeout: float = 5.0
    ) -> TcpTransport:
        """Connect to ``host:port`` and return the nodelay transport."""
        last_error: OSError | None = None
        for family, stype, proto, _canon, sockaddr in socket.getaddrinfo(
            host, port, type=socket.SOCK_STREAM
        ):
            sock = socket.socket(family, stype, proto)
            try:
                sock.settimeout(connect_timeout)
                sock.connect(sockaddr)
            except OSError as exc:
                last_error = exc
                sock.close()
                continue
            sock.settimeout(None)
            return cls(sock)
        raise LinkLost(f"cannot connect to {host}:{port}: {last_error}")

    @property
    def socket(self) -> socket.socket:
        return self._sock

    def read(self, timeout: float) -> bytes:
        try:
            self._sock.settimeout(timeout)
            data = self._sock.recv(4096)
        except TimeoutError as exc:
            raise ReadTimeout("tcp read timeout") from exc
        except BlockingIOError as exc:
            # EAGAIN: the socket is non-blocking (``settimeout(0.0)``) or
            # reported readability spuriously, so there are simply no
            # bytes yet — timeout semantics, not link loss. The session
            # layer's frozen ACK budgets (protocol §3.2: 100 ms, 500 ms
            # for the NVRAM-commit pair, ≤ 3 retries) govern the retry.
            raise ReadTimeout("tcp read would block") from exc
        except OSError as exc:
            raise LinkLost(f"tcp read failed: {exc}") from exc
        if not data:
            raise LinkLost("tcp peer closed (EOF)")
        return data

    def write(self, data: bytes) -> None:
        try:
            self._sock.sendall(data)
        except OSError as exc:
            raise LinkLost(f"tcp write failed: {exc}") from exc

    def close(self) -> None:
        if not self._closed:
            self._closed = True
            self._sock.close()


def connect_relay(host: str, port: int, connect_timeout: float = 5.0) -> TcpTransport:
    """Connect to the bridge's local relay socket (design §3, [E110]).

    The relay carries raw COBS frames and the MCU stays session-blind,
    so the session client runs its own ``HELLO`` end-to-end over it;
    the transport itself is plain TCP with ``TCP_NODELAY``.
    """
    return TcpTransport.connect(host, port, connect_timeout)


def resolve_by_id_path(port: str) -> str:
    """Prefer the ``/dev/serial/by-id/…`` symlink for ``port`` (ADR-0026).

    Raw ``/dev/ttyACMn`` numbering is not replug-stable; if a by-id
    symlink resolves to the same device node it is used instead. A port
    already under by-id, or with no matching symlink, is returned
    unchanged.
    """
    if port.startswith(BY_ID_DIR):
        return port
    try:
        target = os.path.realpath(port)
        entries = sorted(os.listdir(BY_ID_DIR))
    except OSError:
        return port
    for name in entries:
        candidate = os.path.join(BY_ID_DIR, name)
        try:
            if os.path.realpath(candidate) == target:
                return candidate
        except OSError:
            continue
    return port


def default_serial_factory(path: str) -> object:
    """Open ``path`` with pyserial per ADR-0026 decision 3.

    No hardware flow control, nominal 1 Mbps (CDC-ignored), and never at
    1200 baud (PSoC 5 bootloader trigger). Read/write timeouts are set
    to the session ACK budgets, but the transport reads via ``select``
    so EOF stays distinguishable from a timeout (ADR-0026 probe T6).
    """
    import serial  # lazy: keeps TCP-only use dependency-free until opened

    return serial.Serial(
        port=path,
        baudrate=DEFAULT_BAUDRATE,
        rtscts=False,
        dsrdtr=False,
        timeout=0.100,
        write_timeout=1.0,
    )


def acquire_flock(serial_obj: object, port: str) -> None:
    """Take ``flock(LOCK_EX | LOCK_NB)`` on the serial device fd.

    ``EWOULDBLOCK`` means another link owner holds the port: raise
    :class:`PortBusyError` (the caller closes the port). Any other
    failure is a plain transport error.
    """
    try:
        fcntl.flock(serial_obj.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)  # type: ignore[attr-defined]
    except OSError as exc:
        if exc.errno == errno.EWOULDBLOCK:
            raise PortBusyError(port) from exc
        raise TransportError(f"cannot lock {port}: {exc}") from exc


class SerialTransport(Transport):
    """USB CDC serial transport: pyserial + ``flock`` (ADR-0026).

    ``open`` runs the frozen connect sequence (resolve by-id path →
    pyserial open → ``flock``); the session layer sends ``HELLO`` only
    after it returns. Reads use ``select`` on the device fd so a zero-
    length read is unambiguously EOF (link loss), per ADR-0026 decision
    4; every read/write failure lands on the same link-loss path with
    no errno branching. Closing the transport closes the fd and releases
    the ``flock`` (advisory locks die with the open file description).
    """

    def __init__(self, serial_obj: object, port: str) -> None:
        self._serial = serial_obj
        self.port = port
        self._closed = False

    @classmethod
    def open(
        cls,
        port: str,
        serial_factory: Callable[[str], object] | None = None,
    ) -> SerialTransport:
        """Connect sequence: resolve path → open → ``flock`` (ADR-0026).

        ``serial_factory`` is injectable for tests (pty-backed fakes);
        production uses :func:`default_serial_factory`.
        """
        path = resolve_by_id_path(port)
        factory = serial_factory or default_serial_factory
        try:
            serial_obj = factory(path)
        except Exception as exc:
            raise LinkLost(f"cannot open {path}: {exc}") from exc
        try:
            acquire_flock(serial_obj, path)
        except Exception:
            try:
                serial_obj.close()  # type: ignore[attr-defined]
            except Exception:  # noqa: BLE001, S110 — best-effort cleanup
                pass
            raise
        return cls(serial_obj, path)

    def read(self, timeout: float) -> bytes:
        if self._closed or getattr(self._serial, "closed", False):
            raise LinkLost(f"{self.port}: port closed")
        try:
            fd = self._serial.fileno()  # type: ignore[attr-defined]
            ready, _, _ = select.select([fd], [], [], timeout)
            if not ready:
                raise ReadTimeout(f"{self.port}: read timeout")
            data = os.read(fd, 4096)
        except ReadTimeout:
            raise
        except OSError as exc:
            # Device error or unplug (expected ENXIO on CDC, unverified
            # per ADR-0026): every errno is link loss, no branching.
            raise LinkLost(f"{self.port}: read failed: {exc}") from exc
        if not data:
            raise LinkLost(f"{self.port}: EOF (device gone?)")
        return data

    def write(self, data: bytes) -> None:
        try:
            self._serial.write(data)  # type: ignore[attr-defined]
        except Exception as exc:
            raise LinkLost(f"{self.port}: write failed: {exc}") from exc

    def close(self) -> None:
        self._closed = True
        try:
            self._serial.close()  # type: ignore[attr-defined]
        except Exception:  # noqa: BLE001, S110 — deliberate swallow
            # Close failure must not mask the original link-loss cause;
            # the flock releases with the fd either way.
            pass
