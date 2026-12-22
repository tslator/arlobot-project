"""test_bridge_relay.py — the session-blind raw-COBS relay (protocol §2).

The relay is a byte pump: it never parses, filters, or re-frames in
either direction ([E110]). Tests use real loopback sockets against the
RelayServer plus a collector standing in for the link side, including
deliberately invalid "garbage" bytes to prove session-blindness.
"""

from __future__ import annotations

import socket
import time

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
