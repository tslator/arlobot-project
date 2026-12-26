"""test_link_serial.py — pyserial transport semantics per ADR-0026.

No physical CDC device exists in this environment, so the frozen serial
semantics are exercised with pty pairs (os.openpty) and injected fake
serial objects — never fabricated hardware evidence:

* ``flock(LOCK_EX | LOCK_NB)`` ownership: contention → PortBusyError
  ("port busy — use --via-bridge", exit class 5), the opened port is
  closed, and the lock releases with ``close()``; flock conflicts across
  open file descriptions *within one process* (ADR-0026 probe T3);
* connect order: open → flock → HELLO (nothing on the wire until the
  lock is held);
* link loss: any read/write failure or EOF (zero-length read) closes the
  transport and raises LinkLost, with no errno branching;
* ``default_serial_factory`` kwargs (baud 1 Mbps, no flow control) via a
  monkeypatched ``serial`` module;
* ``resolve_by_id_path`` prefers the /dev/serial/by-id symlink;
* ``connect_with_backoff`` re-opens and re-flocks on link loss but treats
  PortBusyError as terminal.
"""

from __future__ import annotations

import errno
import fcntl
import os
import sys
import threading
import tty

import pytest
from arlobot.gen import codec
from arlobot.link import (
    LinkClient,
    LinkLost,
    PortBusyError,
    SerialTransport,
    connect_with_backoff,
)
from arlobot.link import transports as T
from load_timeouts import timeout_scale

PTY_INSTANCES: list[PtySerial] = []

# One load measurement shared by the module: the HELLO exchange in
# TestConnectOrder races a worker thread against the pty peer, and a
# loaded runner can delay that handshake (arlobot-87a). The join window
# is scaled with measured jitter; every other wait here is event-driven
# (blocking pty reads, injected sleeps) and needs no scaling.
SCALE = timeout_scale()


class PtySerial:
    """Minimal pyserial-shaped object over a pty slave (raw mode).

    Raw termios matters: a cooked pty echoes slave writes back to the
    slave reader, which would look like link noise. Real pyserial sets
    raw mode itself.
    """

    def __init__(self, path: str) -> None:
        self.path = path
        self._fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self._fd)
        self.closed = False
        PTY_INSTANCES.append(self)

    def fileno(self) -> int:
        return self._fd

    def write(self, data: bytes) -> int:
        return os.write(self._fd, data)

    def close(self) -> None:
        if not self.closed:
            os.close(self._fd)
            self.closed = True


@pytest.fixture(autouse=True)
def _reset_instances() -> None:
    PTY_INSTANCES.clear()


@pytest.fixture
def pty_pair():
    """(master_fd, slave_path); master is raw for byte-exact traffic."""
    master, slave = os.openpty()
    tty.setraw(master)
    slave_path = os.ttyname(slave)
    os.close(slave)  # factories reopen the path (fresh open file desc)
    yield master, slave_path
    try:
        os.close(master)
    except OSError:
        pass  # tests that simulate unplug already closed the master


def holds_flock(path: str) -> bool:
    """True if some *other* open file description holds an exclusive
    flock on ``path`` (flock conflicts across OFDs, even in-process)."""
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return False
    except OSError as exc:
        assert exc.errno == errno.EWOULDBLOCK
        return True
    finally:
        os.close(fd)


class TestFlockOwnership:
    def test_contention_raises_port_busy(self, pty_pair) -> None:
        _master, slave_path = pty_pair
        holder = os.open(slave_path, os.O_RDWR | os.O_NOCTTY)
        fcntl.flock(holder, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            with pytest.raises(PortBusyError) as excinfo:
                SerialTransport.open(slave_path, serial_factory=PtySerial)
            assert str(excinfo.value) == f"{slave_path}: port busy — use --via-bridge"
            assert excinfo.value.exit_code == 5
        finally:
            os.close(holder)
        # The port we opened is closed on contention (ADR-0026 decision 2).
        assert len(PTY_INSTANCES) == 1
        assert PTY_INSTANCES[0].closed

    def test_lock_held_while_open_released_on_close(self, pty_pair) -> None:
        _master, slave_path = pty_pair
        transport = SerialTransport.open(slave_path, serial_factory=PtySerial)
        assert holds_flock(slave_path)
        transport.close()
        assert not holds_flock(slave_path)

    def test_second_open_same_process_conflicts(self, pty_pair) -> None:
        """ADR-0026 probe T3: flock is per open file description, so a
        second opener in the *same* process is still rejected."""
        _master, slave_path = pty_pair
        first = SerialTransport.open(slave_path, serial_factory=PtySerial)
        with pytest.raises(PortBusyError):
            SerialTransport.open(slave_path, serial_factory=PtySerial)
        first.close()

    def test_message_and_exit_class_are_frozen(self) -> None:
        assert PortBusyError.MESSAGE == "port busy — use --via-bridge"
        assert PortBusyError.exit_code == 5
        assert PortBusyError().exit_code == 5


class TestConnectOrder:
    def test_open_then_flock_then_hello(self, pty_pair) -> None:
        """Nothing reaches the wire until the flock is held, and HELLO is
        only sent by the session layer after ``open`` returns."""
        master, slave_path = pty_pair
        transport = SerialTransport.open(slave_path, serial_factory=PtySerial)
        # Open returned and the lock is held…
        assert holds_flock(slave_path)
        # …yet the peer has seen nothing: HELLO is the session's job.
        client = LinkClient(transport)
        ack_body = codec.hello_ack_encode(
            codec.HelloAckFields(
                major=0,
                minor=6,
                fw_maj=0,
                fw_min=0,
                fw_patch=0,
                board_id=0x51C7_0001,
                caps=0,
                max_sample_hz=100,
                git_hash="sim00000",
                build_date=0,
            )
        )
        ack_wire = codec.frame_encode(int(codec.MsgId.HELLO_ACK), 0, ack_body)

        result: dict[str, object] = {}
        worker = threading.Thread(
            target=lambda: result.update(ack=client.hello()), daemon=True
        )
        worker.start()
        # The peer sees exactly the HELLO frame now (lock already held).
        received = b""
        while b"\x00" not in received:
            chunk = os.read(master, 4096)
            assert chunk
            received += chunk
        frame = codec.frame_decode(received)
        assert frame.msg_id == int(codec.MsgId.HELLO)
        os.write(master, ack_wire)
        worker.join(5.0 * SCALE)
        assert not worker.is_alive()
        assert result["ack"].board_id == 0x51C7_0001
        transport.close()


class TestLinkLoss:
    def test_master_close_is_link_lost(self, pty_pair) -> None:
        """CDC unplug analogue: slave read fails (EIO) → LinkLost."""
        master, slave_path = pty_pair
        transport = SerialTransport.open(slave_path, serial_factory=PtySerial)
        os.close(master)
        with pytest.raises(LinkLost):
            transport.read(0.5)

    def test_eof_zero_read_is_link_lost(self) -> None:
        """A pipe with its write end closed reads b'' — EOF, not timeout."""
        read_fd, write_fd = os.pipe()
        os.close(write_fd)

        class PipeSerial:
            closed = False

            def fileno(self) -> int:
                return read_fd

            def write(self, data: bytes) -> int:
                return len(data)

            def close(self) -> None:
                self.closed = True

        transport = SerialTransport(PipeSerial(), "/dev/fake")
        with pytest.raises(LinkLost):
            transport.read(0.5)

    def test_write_failure_is_link_lost(self, pty_pair) -> None:
        master, slave_path = pty_pair
        transport = SerialTransport.open(slave_path, serial_factory=PtySerial)
        os.close(master)  # slave writes now fail (EIO)
        with pytest.raises(LinkLost):
            transport.write(b"\x01\x02\x03\x00")

    def test_open_failure_is_link_lost(self) -> None:
        def factory(path: str) -> object:
            raise OSError("no such device")

        with pytest.raises(LinkLost, match="cannot open"):
            SerialTransport.open("/dev/nonexistent-tty", serial_factory=factory)

    def test_read_after_close_is_link_lost(self, pty_pair) -> None:
        _master, slave_path = pty_pair
        transport = SerialTransport.open(slave_path, serial_factory=PtySerial)
        transport.close()
        with pytest.raises(LinkLost):
            transport.read(0.1)

    def test_read_timeout_is_not_link_lost(self, pty_pair) -> None:
        from arlobot.link import ReadTimeout

        _master, slave_path = pty_pair
        transport = SerialTransport.open(slave_path, serial_factory=PtySerial)
        with pytest.raises(ReadTimeout):
            transport.read(0.01)
        transport.close()


def test_default_serial_factory_kwargs(monkeypatch) -> None:
    """ADR-0026 decision 3: nominal 1 Mbps, no hardware flow control."""
    import types

    recorded: list[dict] = []

    class FakeSerialClass:
        def __init__(self, **kwargs: object) -> None:
            recorded.append(kwargs)

    fake_module = types.ModuleType("serial")
    fake_module.Serial = FakeSerialClass  # type: ignore[attr-defined]
    monkeypatch.setitem(sys.modules, "serial", fake_module)
    T.default_serial_factory("/dev/ttyACM0")
    assert len(recorded) == 1
    kwargs = recorded[0]
    assert kwargs["baudrate"] == 1_000_000
    assert kwargs["rtscts"] is False
    assert kwargs["dsrdtr"] is False
    assert kwargs["port"] == "/dev/ttyACM0"


class TestResolveById:
    def test_prefers_by_id_symlink(self, tmp_path, monkeypatch) -> None:
        device = tmp_path / "ttyACM0"
        device.write_bytes(b"")
        by_id = tmp_path / "by-id"
        by_id.mkdir()
        link = by_id / "usb-ArloBot_CDC_0001-if00"
        link.symlink_to(device)
        monkeypatch.setattr(T, "BY_ID_DIR", str(by_id))
        assert T.resolve_by_id_path(str(device)) == str(link)

    def test_by_id_path_returned_unchanged(self, tmp_path, monkeypatch) -> None:
        monkeypatch.setattr(T, "BY_ID_DIR", str(tmp_path / "by-id"))
        port = str(tmp_path / "by-id" / "usb-ArloBot_CDC_0001-if00")
        assert T.resolve_by_id_path(port) == port

    def test_missing_dir_returns_port_unchanged(self, tmp_path, monkeypatch) -> None:
        monkeypatch.setattr(T, "BY_ID_DIR", str(tmp_path / "absent"))
        assert T.resolve_by_id_path("/dev/ttyACM0") == "/dev/ttyACM0"


class TestReconnectIntegration:
    def test_reopen_reflock_after_link_loss(self, pty_pair) -> None:
        """ADR-0026: link loss → backoff → re-open → re-flock → re-HELLO."""
        _master, slave_path = pty_pair
        attempts: list[int] = []
        slept: list[float] = []

        def flaky_factory(path: str) -> object:
            obj = PtySerial(path)
            attempts.append(len(attempts))
            if len(attempts) < 3:
                obj.close()
                raise OSError("device busy, try again")
            return obj

        def connect_fn() -> LinkClient:
            transport = SerialTransport.open(slave_path, serial_factory=flaky_factory)
            return LinkClient(transport)

        client = connect_with_backoff(connect_fn, sleep=slept.append)
        assert slept == [0.5, 1.0]  # ADR-0020 schedule
        assert holds_flock(slave_path)  # the surviving session holds the lock
        client.close()
        assert not holds_flock(slave_path)

    def test_port_busy_never_retried(self, pty_pair) -> None:
        _master, slave_path = pty_pair
        holder = os.open(slave_path, os.O_RDWR | os.O_NOCTTY)
        fcntl.flock(holder, fcntl.LOCK_EX | fcntl.LOCK_NB)
        slept: list[float] = []
        opens = {"n": 0}

        def counting_factory(path: str) -> object:
            opens["n"] += 1
            return PtySerial(path)

        def connect_fn() -> LinkClient:
            return SerialTransport.open(slave_path, serial_factory=counting_factory)  # type: ignore[return-value]

        try:
            with pytest.raises(PortBusyError):
                connect_with_backoff(connect_fn, sleep=slept.append)
        finally:
            os.close(holder)
        assert slept == []
        assert opens["n"] == 1  # one attempt, terminal (ADR-0026 decision 2)
