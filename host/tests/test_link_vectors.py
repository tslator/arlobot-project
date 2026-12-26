"""test_link_vectors.py — golden protocol vectors replayed over a LIVE
loopback TCP socket (repo-plan-v0 §7 H0 acceptance).

The D1 corpus (protocol/vectors/) is replayed through the full host link
stack — TcpTransport (TCP_NODELAY, B7) + FrameFramer + LinkClient — with
a scripted fake-MCU peer on 127.0.0.1, not just in-memory codec calls:

* every golden vector frame, sent by the peer, must decode on the client
  side to exactly the vector's msg_id/seq/body (both directions);
* every host-direction frame the client writes must hit the peer's
  socket byte-identical to hex_wire;
* a full HELLO + windowed-command session runs over the same socket
  using the golden hello_ack vector as the peer's reply;
* decode-side negative vectors must produce no frame and a framer
  resync (§1.3) — except unknown_msg_id, which the framer deliberately
  passes through (§3.3 is an application-level rejection).

Every wall-clock window here is load-scaled (see
:func:`load_timeouts.timeout_scale`): under full-suite load the scripted
peer's answer can exceed the client's frozen 100 ms ACK budget, so the
client legitimately retransmits (§3.1) and the test-side waits need more
patience — the scripted peer skips identical retransmissions instead of
mistaking one for the next command. Scaling only ever *widens* waits;
every assertion still gates the same framing/session semantics.
"""

from __future__ import annotations

import json
import socket
import threading
import time
from collections.abc import Iterator
from pathlib import Path
from typing import Any

import pytest
from arlobot.gen import codec
from arlobot.link import FrameFramer, LinkClient, ReadTimeout, TcpTransport
from load_timeouts import timeout_scale

REPO_ROOT = Path(__file__).resolve().parents[2]
VECTORS = REPO_ROOT / "protocol" / "vectors"

# One load measurement shared by the module (see module docstring).
SCALE = timeout_scale()


def _load(name: str) -> dict[str, Any]:
    return json.loads((VECTORS / name).read_text(encoding="utf-8"))


def _golden_cases() -> list[tuple[str, dict[str, Any]]]:
    """Same corpus as test_vectors.py: index.json files + envelope_edge."""
    index = _load("index.json")
    cases: list[tuple[str, dict[str, Any]]] = []
    for entry in index["files"]:
        name = entry["file"]
        doc = _load(name)
        if name == "envelope_edge.json":
            for group in doc["groups"]:
                for i, case in enumerate(group["cases"]):
                    label = f"envelope_edge:{group['group']}[{i}]:{case['message']}"
                    cases.append((label, case))
        else:
            for i, case in enumerate(doc["vectors"]):
                cases.append((f"{name[:-5]}[{i}]:{case['message']}", case))
    return cases


def _negative_cases() -> list[tuple[str, dict[str, Any]]]:
    doc = _load("negatives.json")
    return [
        (f'{group["class"]}:{case["case"]}', case)
        for group in doc["classes"]
        for case in group["cases"]
        if "hex_body" not in case  # decode-side cases only
    ]


GOLDENS = _golden_cases()
NEGATIVES = _negative_cases()


@pytest.fixture
def link(loopback_peer: tuple[TcpTransport, socket.socket]):
    """(client transport, peer socket) over a live loopback connection."""
    return loopback_peer


@pytest.fixture
def loopback_peer() -> Iterator[tuple[TcpTransport, socket.socket]]:
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    client = TcpTransport.connect("127.0.0.1", srv.getsockname()[1])
    conn, _ = srv.accept()
    conn.settimeout(5.0 * SCALE)
    conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    yield client, conn
    client.close()
    conn.close()
    srv.close()


def read_frames(
    transport: TcpTransport, framer: FrameFramer, n: int = 1, timeout: float = 5.0
) -> list[codec.Frame]:
    """Read until ``n`` frames decode or the (load-scaled) timeout expires."""
    deadline = time.monotonic() + timeout * SCALE
    frames: list[codec.Frame] = []
    while len(frames) < n and time.monotonic() < deadline:
        framer.flush_if_gap(time.monotonic())
        try:
            data = transport.read(0.05)
        except ReadTimeout:
            continue
        frames.extend(framer.feed(data, time.monotonic()))
    return frames


def recv_exactly(sock: socket.socket, n: int) -> bytes:
    data = b""
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        assert chunk, "client closed the socket early"
        data += chunk
    return data


@pytest.mark.parametrize(
    "case", [case for _, case in GOLDENS], ids=[label for label, _ in GOLDENS]
)
def test_golden_vector_replay_both_directions(
    link: tuple[TcpTransport, socket.socket], case: dict[str, Any]
) -> None:
    """One golden vector each way over the live socket, byte-exact."""
    transport, peer = link
    wire = bytes.fromhex(case["hex_wire"])
    payload = bytes.fromhex(case["hex_payload"])
    msg_id = int(codec.MsgId[case["message"]])
    seq = case["seq"]
    body = payload[2:-2]

    # MCU → host: the peer pushes the golden wire bytes; the client's
    # framer must surface exactly the vector's envelope.
    peer.sendall(wire)
    frames = read_frames(transport, FrameFramer())
    assert len(frames) == 1
    assert frames[0].msg_id == msg_id
    assert frames[0].seq == seq
    assert frames[0].body == body

    # host → MCU: the client writes the re-encoded frame; the peer must
    # receive bytes identical to hex_wire.
    transport.write(codec.frame_encode(msg_id, seq, body))
    assert recv_exactly(peer, len(wire)) == wire


def test_session_over_loopback_with_golden_vectors(
    link: tuple[TcpTransport, socket.socket],
) -> None:
    """HELLO gate + windowed command end-to-end over the live socket."""
    transport, peer = link
    hello_vec = _load("hello.json")["vectors"][0]
    hello_ack_vec = _load("hello_ack.json")["vectors"][0]
    # Announce the golden vector's version pair so the golden HELLO_ACK
    # (which echoes major 1) passes the §2 gate.
    client = LinkClient(
        transport,
        protocol_major=int(hello_vec["fields"]["major"]),
        protocol_minor=int(hello_vec["fields"]["minor"]),
    )

    # HELLO: the client sends; we read it on the peer side, check the
    # envelope + version gate, then answer with the golden HELLO_ACK.
    result: dict[str, Any] = {}

    def run_hello() -> None:
        result["ack"] = client.hello()

    worker = threading.Thread(target=run_hello)
    worker.start()
    hello_frame = read_frames_from_peer(peer, int(codec.MsgId.HELLO))
    hello_fields = codec.hello_decode(hello_frame.body)
    assert hello_fields.major == int(hello_vec["fields"]["major"])
    assert hello_fields.minor == int(hello_vec["fields"]["minor"])
    peer.sendall(bytes.fromhex(hello_ack_vec["hex_wire"]))
    worker.join(5.0 * SCALE)
    assert not worker.is_alive()
    ack = result["ack"]
    assert ack.board_id == int(hello_ack_vec["fields"]["board_id"])
    assert client.hello_ack is ack

    # Windowed command: SET_MODE, answered by a plain ACK frame. Any
    # HELLO retransmission still in flight (§3.1 retry while the scripted
    # peer was slow to answer) is skipped, not mistaken for the command.
    worker = threading.Thread(
        target=lambda: result.update(
            cmd=client.command(
                int(codec.MsgId.SET_MODE),
                codec.set_mode_encode(codec.SetModeFields(mode=1)),
            )
        )
    )
    worker.start()
    cmd_frame = read_frames_from_peer(
        peer, int(codec.MsgId.SET_MODE), skip=(int(codec.MsgId.HELLO),)
    )
    peer.sendall(
        codec.frame_encode(
            int(codec.MsgId.ACK),
            0,
            codec.ack_encode(
                codec.AckFields(ref_id=int(codec.MsgId.SET_MODE), ref_seq=cmd_frame.seq)
            ),
        )
    )
    worker.join(5.0 * SCALE)
    assert result["cmd"].ok


def read_frames_from_peer(
    peer: socket.socket, expect: int, skip: tuple[int, ...] = ()
) -> codec.Frame:
    """Decode one frame with msg id ``expect`` arriving on the raw peer
    socket, within a load-scaled window.

    A single recv may coalesce several frames into one chunk (e.g. a HELLO
    retransmission glued to the following command), so every frame the
    framer yields from every chunk is examined until the expected id
    appears — never one frame per recv.

    Frames whose id is in ``skip`` are identical retransmissions of an
    earlier command (§3.1: the client retries on its frozen ACK budget,
    which the scripted peer can exceed under load); they are correct
    protocol behavior and get passed over. Any other unexpected id is
    still a hard failure. A recv timeout just re-checks the deadline; the
    deadline (not the socket timeout) owns the failure, so a slow-but-
    arriving frame still passes and a missing one fails with a clear
    assertion instead of a bare socket.timeout.
    """
    framer = FrameFramer()
    deadline = time.monotonic() + 5.0 * SCALE
    while time.monotonic() < deadline:
        try:
            chunk = peer.recv(4096)
        except TimeoutError:  # socket.timeout is this alias since 3.10
            continue
        assert chunk, "client closed the socket early"
        for frame in framer.feed(chunk, time.monotonic()):
            if frame.msg_id == expect:
                return frame
            if frame.msg_id in skip:
                continue
            raise AssertionError(
                f"unexpected frame 0x{frame.msg_id:02x} from client "
                f"(expected 0x{expect:02x})"
            )
    raise AssertionError(f"no frame 0x{expect:02x} received from the client")


@pytest.mark.parametrize(
    "case", [case for _, case in NEGATIVES], ids=[label for label, _ in NEGATIVES]
)
def test_negative_vectors_resync_over_socket(
    link: tuple[TcpTransport, socket.socket], case: dict[str, Any]
) -> None:
    """Malformed frames over the socket yield no frame and a §1.3 resync."""
    transport, peer = link
    framer = FrameFramer()
    wire = bytes.fromhex(case["hex_wire"])
    peer.sendall(wire)
    frames = read_frames(transport, framer, n=1, timeout=0.3)
    if case["expected_codec_error"]["name"] == "ERR_UNKNOWN_MSG":
        # Deliberate pass-through (§3.3): framing is well-formed.
        assert len(frames) == 1
        return
    assert frames == []
    if framer._block:
        # Truncated frame: no delimiter arrived, so the flush is the
        # byte-gap rule (§1.3) — simulate the gap elapsing.
        assert framer.flush_if_gap(time.monotonic() + 0.06) is True
    assert framer.resync_count >= 1
