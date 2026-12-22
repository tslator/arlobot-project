"""test_bridge_flock.py — ``flock`` port ownership (protocol §2, ADR-0020/0026).

No physical CDC device exists here, so ownership is exercised on pty
pairs (the same technique as ``test_link_serial.py``) — never fabricated
hardware evidence:

* while the bridge session is open, a second opener of the same node
  gets ``EWOULDBLOCK`` on ``flock(LOCK_EX | LOCK_NB)``; the lock
  releases when the bridge closes (shutdown);
* ``flock`` acquisition failure at startup is **terminal** (v0.6 §2):
  ``python -m arlobot.bridge`` exits non-zero (class 5) with the frozen
  "port busy — use --via-bridge" diagnostic and never retries.

The MCU side of the pty is served by a live twin thread (the same
auto-ACK logic as the scripted fake): pyserial flushes the input buffer
on open, so static preloading cannot survive the port open.
"""

from __future__ import annotations

import errno
import fcntl
import os
import select
import socket
import subprocess
import sys
import threading
import time
import tty

import pytest
from arlobot.bridge import BridgeSupervisor, LinkState
from arlobot.link import FrameFramer, PortBusyError, SerialTransport
from bridge_fakes import FakeTransport


class PtySerial:
    """pty pair standing in for a CDC device node."""

    def __init__(self) -> None:
        self.master, slave = os.openpty()
        tty.setraw(self.master)
        self.path = os.ttyname(slave)
        # Keep the slave open: with no writer, master writes fail.
        self.slave = slave
        tty.setraw(slave)  # raw line discipline before any frame bytes land

    def serve_twin(self) -> tuple[threading.Event, FakeTransport]:
        """Answer the bridge's frames on the master side (MCU twin).

        Runs until the returned stop event is set; every request frame
        gets the scripted fake's auto-reply (HELLO_ACK, CFG_SNAPSHOT +
        ACK, plain ACK), byte-for-byte on the wire.
        """
        twin = FakeTransport()
        framer = FrameFramer()
        stop = threading.Event()

        def serve() -> None:
            while not stop.is_set():
                ready, _, _ = select.select([self.master], [], [], 0.05)
                if not ready:
                    continue
                try:
                    data = os.read(self.master, 65536)
                except OSError:
                    return
                if not data:
                    continue
                for frame in framer.feed(data, time.monotonic()):
                    twin.respond(frame)
                while twin.pending:
                    os.write(self.master, twin.pending.popleft())

        threading.Thread(target=serve, daemon=True).start()
        return stop, twin

    def try_flock(self) -> int | None:
        """flock(LOCK_EX|LOCK_NB) from a second opener; errno or None."""
        fd = os.open(self.path, os.O_RDWR | os.O_NOCTTY)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return None  # acquired: bridge was NOT holding it
        except OSError as exc:
            os.close(fd)
            return exc.errno

    def close(self) -> None:
        os.close(self.slave)
        os.close(self.master)


@pytest.fixture
def pty_serial() -> PtySerial:
    pty = PtySerial()
    yield pty
    pty.close()


def open_serial(pty: PtySerial) -> SerialTransport:
    return SerialTransport.open(pty.path)


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = int(s.getsockname()[1])
    s.close()
    return port


class TestFlockHold:
    def test_bridge_holds_flock_while_connected(self, pty_serial: PtySerial) -> None:
        stop, _twin = pty_serial.serve_twin()
        sup = BridgeSupervisor(lambda: open_serial(pty_serial))
        sup.connect_once()
        try:
            assert sup.state is LinkState.LINK_UP
            assert pty_serial.try_flock() == errno.EWOULDBLOCK
        finally:
            sup.shutdown()
            stop.set()
        assert pty_serial.try_flock() is None  # released with the fd

    def test_busy_port_raises_port_busy_from_the_factory(
        self, pty_serial: PtySerial
    ) -> None:
        # Pre-hold the lock like a running bridge would; a fresh
        # supervisor's connect must surface PortBusyError (terminal).
        holder = os.open(pty_serial.path, os.O_RDWR | os.O_NOCTTY)
        fcntl.flock(holder, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            sup = BridgeSupervisor(lambda: open_serial(pty_serial))
            with pytest.raises(PortBusyError, match="port busy — use --via-bridge"):
                sup.connect_once()
            assert sup.state is LinkState.STALE  # never half-connected
        finally:
            os.close(holder)  # flock dies with the fd


class TestTerminalExit:
    def run_cli(self, port: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [
                sys.executable,
                "-m",
                "arlobot.bridge",
                "--port",
                port,
                "--relay",
                f"127.0.0.1:{free_port()}",  # ephemeral: never clash with 7777
            ],
            check=False,
            capture_output=True,
            text=True,
            timeout=30,
        )

    def test_cli_exits_nonzero_when_port_busy(self, pty_serial: PtySerial) -> None:
        holder = os.open(pty_serial.path, os.O_RDWR | os.O_NOCTTY)
        fcntl.flock(holder, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            proc = self.run_cli(pty_serial.path)
        finally:
            os.close(holder)
        assert proc.returncode == 5  # EXIT_PORT_BUSY class (ADR-0026)
        assert "port busy — use --via-bridge" in proc.stderr

    def test_cli_exits_nonzero_on_link_refused(self, pty_serial: PtySerial) -> None:
        # Nobody answers HELLO (silent pty): startup link failure is a
        # non-zero exit too — the bridge never starts half-alive.
        proc = self.run_cli(pty_serial.path)
        assert proc.returncode == 1
        assert "cannot open link" in proc.stderr
