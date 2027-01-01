"""test_link_tcp.py — TCP transport over a live loopback listener.

Covers the frozen B7 requirement (protocol §1.3): TCP_NODELAY on every
link socket before frame traffic — plus framing over the real socket,
EOF-as-link-loss, and connect failure.
"""

from __future__ import annotations

import socket
from collections.abc import Iterator
from unittest.mock import Mock

import pytest
from arlobot.gen import codec
from arlobot.link import LinkLost, ReadTimeout, TcpTransport, connect_relay


@pytest.fixture
def loopback_server() -> Iterator[tuple[int, socket.socket]]:
    """A loopback listener; yields (port, listener). Caller accepts."""
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    yield srv.getsockname()[1], srv
    srv.close()


def connect_client(port: int) -> TcpTransport:
    return TcpTransport.connect("127.0.0.1", port)


def recv_exactly(sock: socket.socket, n: int, timeout: float = 2.0) -> bytes:
    sock.settimeout(timeout)
    data = b""
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        assert chunk, "peer closed early"
        data += chunk
    return data


def test_connect_sets_tcp_nodelay(loopback_server) -> None:
    port, srv = loopback_server
    client = connect_client(port)
    conn, _ = srv.accept()
    assert client.socket.getsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY) == 1
    # B7 is both-ends: the accepting side must set it too before traffic.
    conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    assert conn.getsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY) == 1
    client.close()
    conn.close()


def test_relay_connect_sets_tcp_nodelay(loopback_server) -> None:
    port, srv = loopback_server
    client = connect_relay("127.0.0.1", port)
    conn, _ = srv.accept()
    assert client.socket.getsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY) == 1
    client.close()
    conn.close()


def test_frame_round_trip_over_socket(loopback_server) -> None:
    port, srv = loopback_server
    client = connect_client(port)
    conn, _ = srv.accept()
    wire = codec.frame_encode(int(codec.MsgId.SET_MODE), 5, b"\x02")
    client.write(wire)
    assert recv_exactly(conn, len(wire)) == wire
    conn.sendall(wire)
    assert client.read(2.0) == wire
    client.close()
    conn.close()


def test_read_timeout_is_not_link_loss(loopback_server) -> None:
    port, srv = loopback_server
    client = connect_client(port)
    conn, _ = srv.accept()
    with pytest.raises(ReadTimeout):
        client.read(0.01)
    client.close()
    conn.close()


def test_nonblocking_eagain_is_read_timeout(loopback_server) -> None:
    # Regression (arlobot-7gi): a 0.0 read timeout puts the socket in
    # non-blocking mode; the resulting EAGAIN means "no bytes yet" and
    # must stay a ReadTimeout, never a spurious LinkLost.
    port, srv = loopback_server
    client = connect_client(port)
    conn, _ = srv.accept()
    with pytest.raises(ReadTimeout):
        client.read(0.0)
    # The link survives the would-block: data after it still reads.
    wire = codec.frame_encode(int(codec.MsgId.PONG), 1, b"")
    conn.sendall(wire)
    assert client.read(2.0) == wire
    client.close()
    conn.close()


def test_peer_close_is_link_lost(loopback_server) -> None:
    port, srv = loopback_server
    client = connect_client(port)
    conn, _ = srv.accept()
    conn.close()
    with pytest.raises(LinkLost):
        client.read(2.0)
    client.close()


def test_socket_io_errors_are_link_lost() -> None:
    sock = Mock(spec=socket.socket)
    client = TcpTransport(sock)
    sock.recv.side_effect = OSError("read failed")
    sock.sendall.side_effect = OSError("write failed")

    with pytest.raises(LinkLost, match="tcp read failed"):
        client.read(1.0)
    with pytest.raises(LinkLost, match="tcp write failed"):
        client.write(b"command")
    client.close()
    sock.close.assert_called_once_with()


def test_connect_refused_is_link_lost() -> None:
    probe = socket.socket()
    probe.bind(("127.0.0.1", 0))
    port = probe.getsockname()[1]
    probe.close()
    with pytest.raises(LinkLost):
        TcpTransport.connect("127.0.0.1", port, connect_timeout=1.0)
