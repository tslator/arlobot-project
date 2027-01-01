"""test_bridge_relay.py — the session-blind raw-COBS relay (protocol §2).

The relay is a byte pump: it never parses, filters, or re-frames in
either direction ([E110]). Tests use real loopback sockets against the
RelayServer plus a collector standing in for the link side, including
deliberately invalid "garbage" bytes to prove session-blindness.
"""

from __future__ import annotations

import errno
import socket
import time
from unittest.mock import Mock

import pytest
from arlobot.bridge import relay as relay_module
from arlobot.bridge.relay import MAX_CLIENT_BUFFER, RelayServer
from arlobot.bridge.supervisor import _RelayTee
from arlobot.gen import codec
from bridge_fakes import FakeTransport, status_bytes


def connect_client(port: int) -> socket.socket:
    sock = socket.create_connection(("127.0.0.1", port), timeout=2.0)
    sock.settimeout(2.0)
    return sock


def recv_soon(sock: socket.socket, timeout: float = 1.0) -> bytes:
    sock.settimeout(timeout)
    try:
        return sock.recv(65536)
    except TimeoutError:
        return b""


def wait_for(predicate, timeout: float = 1.0) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(0.005)
    return predicate()


def accept_until(relay: RelayServer, count: int, timeout: float = 1.0) -> bool:
    """Service the relay until ``count`` console clients are registered
    (accept happens inside :meth:`RelayServer.service` — single-threaded
    by design)."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        relay.service()
        if relay.client_count == count:
            return True
        time.sleep(0.005)
    return relay.client_count == count


class TestRelayClientErrors:
    @pytest.mark.parametrize("error", [errno.EAGAIN, errno.EINTR])
    def test_transient_send_preserves_buffer_for_retry(self, error: int) -> None:
        sock = Mock(spec=socket.socket)
        sock.send.side_effect = [OSError(error, "retry"), 2, 1]
        client = relay_module._RelayClient(sock, "test")
        client.queue(b"abc")

        client.flush()
        assert client.out == b"abc"
        assert not client.dropped
        client.flush()
        assert client.out == b""
        assert not client.dropped
        assert sock.send.call_args_list[-1].args == (b"c",)

    @pytest.mark.parametrize("failure", [OSError(errno.ECONNRESET, "reset"), 0])
    def test_failed_or_zero_send_drops_client(self, failure: object) -> None:
        sock = Mock(spec=socket.socket)
        sock.send.side_effect = [failure]
        client = relay_module._RelayClient(sock, "test")
        client.queue(b"abc")

        client.flush()
        assert client.dropped
        assert client.out == b"abc"

    @pytest.mark.parametrize(
        ("error", "dropped"), [(errno.EINTR, False), (errno.ECONNRESET, True)]
    )
    def test_receive_errors_distinguish_retry_and_disconnect(
        self, error: int, dropped: bool
    ) -> None:
        sock = Mock(spec=socket.socket)
        sock.recv.side_effect = OSError(error, "read failed")
        client = relay_module._RelayClient(sock, "test")

        assert client.recv() is None
        assert client.dropped is dropped


class TestSessionBlindPassThrough:
    def test_console_bytes_reach_the_link_verbatim(self) -> None:
        relay = RelayServer("127.0.0.1", 0)
        to_link: list[bytes] = []
        client = connect_client(relay.port)
        try:
            assert accept_until(relay, 1)
            garbage = b"\xde\xad\x00\xbe\xff not a frame at all"
            client.sendall(garbage)
            relay.service(write_to_link=to_link.append)
            assert b"".join(to_link) == garbage  # byte-for-byte, unparsed
        finally:
            client.close()
            relay.close()

    def test_link_bytes_reach_every_console_client_verbatim(self) -> None:
        relay = RelayServer("127.0.0.1", 0)
        a = connect_client(relay.port)
        b = connect_client(relay.port)
        try:
            assert accept_until(relay, 2)
            raw = b"\x11\x00" + status_bytes(3) + b"\x00garbage\x00"
            relay.broadcast(raw)
            relay.service()
            assert recv_soon(a) == raw
            assert recv_soon(b) == raw
        finally:
            a.close()
            b.close()
            relay.close()

    def test_real_frames_pass_through_decodable(self) -> None:
        # A console client can decode what the link sent: the relay did
        # not touch framing (CRC, delimiters, seq all intact).
        relay = RelayServer("127.0.0.1", 0)
        client = connect_client(relay.port)
        try:
            assert accept_until(relay, 1)
            frame = status_bytes(packet_number=42)
            relay.broadcast(frame)
            relay.service()
            got = recv_soon(client)
            assert got == frame
            decoded = codec.frame_decode(got)
            assert decoded.msg_id == int(codec.MsgId.STATUS)
            assert codec.status_decode(decoded.body).packet_number == 42
        finally:
            client.close()
            relay.close()

    def test_console_input_untouched_while_link_down(self) -> None:
        # write_to_link=None (link STALE): console bytes stay in the
        # kernel buffer (the MCU never saw them) and the client lives.
        relay = RelayServer("127.0.0.1", 0)
        client = connect_client(relay.port)
        try:
            assert accept_until(relay, 1)
            client.sendall(b"\x01\x02\x03")
            relay.service(write_to_link=None)
            assert relay.client_count == 1
            # Once the link is back, the buffered bytes flow (the MCU
            # was never told about the gap — session-blind).
            out: list[bytes] = []
            relay.service(write_to_link=out.append)
            assert b"".join(out) == b"\x01\x02\x03"
        finally:
            client.close()
            relay.close()

    def test_closed_console_client_is_reaped(self) -> None:
        relay = RelayServer("127.0.0.1", 0)
        client = connect_client(relay.port)
        assert accept_until(relay, 1)
        client.close()
        assert accept_until(relay, 0)
        relay.close()

    def test_slow_client_dropped_on_buffer_overrun(self) -> None:
        relay = RelayServer("127.0.0.1", 0)
        client = connect_client(relay.port)
        client.settimeout(None)
        assert accept_until(relay, 1)
        # Nobody reads: the outbound buffer blows the cap once…
        relay.broadcast(b"\x5a" * (MAX_CLIENT_BUFFER + 1))
        relay.service()
        assert relay.client_count == 0  # …and the client is disconnected
        relay.close()


class TestClientResourceLimits:
    """Resource caps on the client lifecycle: a connection cap
    (``max_clients`` / ``MAX_CLIENTS``) and a bound on the console bytes
    held while the link is down (``MAX_HELD_BYTES``). Excess is rejected
    or dropped without disrupting established clients."""

    def test_clients_up_to_the_limit_are_all_accepted(self) -> None:
        relay = RelayServer("127.0.0.1", 0, max_clients=3)
        clients = [connect_client(relay.port) for _ in range(3)]
        try:
            assert accept_until(relay, 3)
        finally:
            for client in clients:
                client.close()
            relay.close()

    def test_client_beyond_the_limit_is_rejected(self) -> None:
        relay = RelayServer("127.0.0.1", 0, max_clients=2)
        a = connect_client(relay.port)
        b = connect_client(relay.port)
        assert accept_until(relay, 2)
        excess = connect_client(relay.port)  # connect succeeds: backlog
        try:
            relay.service()  # accept-drain closes the excess immediately
            excess.settimeout(2.0)
            assert excess.recv(16) == b""  # server closed the rejection
            assert relay.client_count == 2  # cap held; a and b untouched
        finally:
            for client in (a, b, excess):
                client.close()
            relay.close()

    def test_established_clients_survive_a_rejection(self) -> None:
        relay = RelayServer("127.0.0.1", 0, max_clients=2)
        a = connect_client(relay.port)
        b = connect_client(relay.port)
        assert accept_until(relay, 2)
        excess = connect_client(relay.port)
        relay.service()  # reject the excess connection
        try:
            assert relay.client_count == 2
            # link -> client still flows for an established client…
            relay.broadcast(b"\xaa\xbb")
            relay.service()
            assert recv_soon(a) == b"\xaa\xbb"
            # …and console -> link still flows, too.
            to_link: list[bytes] = []
            b.sendall(b"\x0c")
            relay.service(write_to_link=to_link.append)
            assert b"".join(to_link) == b"\x0c"
        finally:
            for client in (a, b, excess):
                client.close()
            relay.close()

    def test_slot_freed_after_a_client_disconnects(self) -> None:
        relay = RelayServer("127.0.0.1", 0, max_clients=1)
        first = connect_client(relay.port)
        assert accept_until(relay, 1)
        blocked = connect_client(relay.port)
        relay.service()  # rejected while the single slot is taken
        assert relay.client_count == 1
        first.close()
        assert accept_until(relay, 0)  # closed client is reaped
        replacement = connect_client(relay.port)
        try:
            assert accept_until(relay, 1)  # the freed slot is reusable
        finally:
            for client in (blocked, replacement):
                client.close()
            relay.close()

    def test_held_buffer_overrun_drops_the_offending_client(
        self, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        limit = 1024
        monkeypatch.setattr(relay_module, "MAX_HELD_BYTES", limit)
        relay = RelayServer("127.0.0.1", 0)
        victim = connect_client(relay.port)
        other = connect_client(relay.port)
        assert accept_until(relay, 2)
        victim.sendall(b"\x7f" * (limit + 1))
        # Link down (write_to_link=None): the bytes would be held, but the
        # held bound is exceeded, so the offender is dropped instead.
        assert accept_until(relay, 1)
        assert len(relay._held) <= limit
        # The other client is unaffected: link bytes still reach it.
        relay.broadcast(b"\x21")
        relay.service()
        assert recv_soon(other) == b"\x21"
        for client in (victim, other):
            client.close()
        relay.close()


class TestRelayTee:
    def test_link_reads_are_mirrored_raw(self) -> None:
        relay = RelayServer("127.0.0.1", 0)
        client = connect_client(relay.port)
        try:
            assert accept_until(relay, 1)
            fake = FakeTransport([b"\x00\xff raw bytes \x00", status_bytes(1)])
            tee = _RelayTee(fake, relay)
            assert tee.read(0.0) == b"\x00\xff raw bytes \x00"
            tee.read(0.0)
            relay.service()
            mirrored = recv_soon(client, timeout=1.0)
            assert mirrored.startswith(b"\x00\xff raw bytes \x00")
        finally:
            client.close()
            relay.close()

    def test_writes_pass_through_unmirrored(self) -> None:
        # Host→MCU bytes are the bridge's own session traffic; the tee
        # writes straight through (the console sees MCU replies only).
        relay = RelayServer("127.0.0.1", 0)
        fake = FakeTransport([])
        tee = _RelayTee(fake, relay)
        tee.write(b"\x01\x02")
        assert fake.written == [b"\x01\x02"]
        relay.close()

    def test_tee_without_relay_is_transparent(self) -> None:
        fake = FakeTransport([b"abc"])
        tee = _RelayTee(fake, None)
        assert tee.read(0.0) == b"abc"
        tee.close()
        assert fake.closed
