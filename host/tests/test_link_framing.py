"""test_link_framing.py — streaming framer: framing + §1.3 desync recovery.

Covers the H0 framing requirement on the decode side: split reads,
multi-frame chunks, CRC corruption, delimiter floods, the 50 ms byte-gap
flush, and the unknown-msg-id pass-through (§3.3 is an application-level
rejection, not a framing desync).
"""

from __future__ import annotations

import pytest
from arlobot.gen import codec
from arlobot.link.framing import BYTE_GAP_FLUSH_S, FrameFramer, encode_frame

GOOD = encode_frame(int(codec.MsgId.SET_MODE), 3, b"\x01")


def test_roundtrip_single_frame() -> None:
    framer = FrameFramer()
    frames = framer.feed(GOOD, 0.0)
    assert len(frames) == 1
    assert frames[0].msg_id == int(codec.MsgId.SET_MODE)
    assert frames[0].seq == 3
    assert frames[0].body == b"\x01"
    assert framer.resync_count == 0


def test_empty_body_frame() -> None:
    framer = FrameFramer()
    frames = framer.feed(encode_frame(int(codec.MsgId.ESTOP), 7), 0.0)
    assert len(frames) == 1
    assert frames[0].body == b""


@pytest.mark.parametrize("split", range(1, len(GOOD)))
def test_frame_split_across_chunks(split: int) -> None:
    """A frame arriving in two chunks reassembles at every split point."""
    framer = FrameFramer()
    assert framer.feed(GOOD[:split], 0.0) == []
    frames = framer.feed(GOOD[split:], 0.01)
    assert len(frames) == 1
    assert frames[0] == codec.frame_decode(GOOD)


def test_multiple_frames_one_chunk() -> None:
    framer = FrameFramer()
    chunk = GOOD + encode_frame(int(codec.MsgId.PING), 4, b"\x01\x02\x03\x04")
    frames = framer.feed(chunk, 0.0)
    assert [f.msg_id for f in frames] == [
        int(codec.MsgId.SET_MODE),
        int(codec.MsgId.PING),
    ]
    assert framer.resync_count == 0


def test_bad_crc_flushes_and_resyncs() -> None:
    corrupt = bytearray(GOOD)
    corrupt[-2] ^= 0x01  # flip a crc bit before the delimiter
    framer = FrameFramer()
    assert framer.feed(bytes(corrupt), 0.0) == []
    assert framer.resync_count == 1
    # Resync on the next delimiter: a good frame after the noise decodes.
    assert len(framer.feed(GOOD, 0.01)) == 1
    assert framer.resync_count == 1


def test_delimiter_flood_resyncs() -> None:
    framer = FrameFramer()
    assert framer.feed(b"\x00\x00\x00", 0.0) == []
    assert framer.resync_count == 3  # one flush per stray delimiter
    assert len(framer.feed(GOOD, 0.0)) == 1
    assert framer.resync_count == 3


def test_garbage_prefix_flushes_at_delimiter() -> None:
    framer = FrameFramer()
    assert framer.feed(b"\xde\xad", 0.0) == []  # no delimiter yet
    assert framer.feed(b"\x00", 0.0) == []  # garbage block → bad COBS/CRC
    assert framer.resync_count == 1
    assert len(framer.feed(GOOD, 0.0)) == 1


def test_partial_frame_then_valid_frame_resyncs() -> None:
    """A sanctioned TX drop can strand a partial frame mid-write (bead
    arlobot-y531.2): the sender wrote part of a frame before the socket
    gated. The partial block merges with whatever follows until the next
    delimiter, so the immediately following frame is consumed as noise
    too; the framer must resync at that delimiter and decode cleanly
    from the next frame on (§1.3 resync)."""
    framer = FrameFramer()
    partial = GOOD[: len(GOOD) // 2]  # cut mid-frame, no delimiter
    assert framer.feed(partial, 0.0) == []
    pong = encode_frame(int(codec.MsgId.PONG), 9, b"\x11\x22\x33\x44")
    assert framer.feed(pong, 0.01) == []  # partial+pong = one bad block
    assert framer.resync_count == 1
    assert len(framer.feed(GOOD, 0.02)) == 1  # clean from here on
    assert framer.resync_count == 1


def test_byte_gap_flush_after_window() -> None:
    framer = FrameFramer()
    assert framer.feed(GOOD[:4], 0.0) == []
    assert framer.flush_if_gap(0.0 + BYTE_GAP_FLUSH_S + 0.001) is True
    assert framer.resync_count == 1
    # The remainder of the flushed frame is noise: no frame ever emerges.
    assert framer.feed(GOOD[4:], 0.06) == []
    assert framer.resync_count >= 1


def test_no_gap_flush_within_window() -> None:
    framer = FrameFramer()
    assert framer.feed(GOOD[:4], 0.0) == []
    assert framer.flush_if_gap(0.0 + BYTE_GAP_FLUSH_S - 0.01) is False
    frames = framer.feed(GOOD[4:], 0.04)
    assert len(frames) == 1
    assert framer.resync_count == 0


def test_gap_only_flushes_partial_blocks() -> None:
    framer = FrameFramer()
    framer.feed(GOOD, 0.0)  # complete frame, empty block
    assert framer.flush_if_gap(10.0) is False
    assert framer.resync_count == 0


def test_unknown_msg_id_passes_through() -> None:
    """§3.3: unknown ids are an application rejection, not a desync."""
    framer = FrameFramer()
    frames = framer.feed(encode_frame(0x7E, 0, b"\x05"), 0.0)
    assert len(frames) == 1
    assert frames[0].msg_id == 0x7E
    assert framer.resync_count == 0


def test_oversized_block_flushes() -> None:
    framer = FrameFramer()
    assert framer.feed(bytes(range(1, 256)) * 6, 0.0) == []
    assert framer.resync_count >= 1
    # The leftover partial is flushed at the next delimiter, then a good
    # frame decodes cleanly.
    assert framer.feed(b"\x00", 0.0) == []
    assert len(framer.feed(GOOD, 0.0)) == 1


def test_over_max_payload_resyncs() -> None:
    """Mirror of firmware test_over_max_payload_resyncs (§1 payload cap).

    A CRC-valid envelope whose payload exceeds the 160-byte §1 bound
    (msg_id | seq | 157 body | crc) must never be delivered as a frame:
    the MCU codec rejects it before the CRC check, so the host must too.
    """
    raw = bytearray([int(codec.MsgId.PING), 1])
    raw.extend(range(2, 159))  # 157-byte body, no zero bytes
    crc = codec.crc16_ccitt_false(bytes(raw))
    raw += crc.to_bytes(2, "little")
    assert len(raw) == codec.FRAME_MAX_PAYLOAD_BYTES + 1
    wire = codec.cobs_encode(bytes(raw)) + b"\x00"
    framer = FrameFramer()
    assert framer.feed(wire, 0.0) == []
    # The host bounded-buffer flush fires one byte before the delimiter,
    # so the terminating delimiter counts as a second §1.3 noise event
    # (the MCU's larger block buffer yields a single resync there).
    assert framer.resync_count >= 1
    # The stream still recovers at the next delimiter.
    resyncs = framer.resync_count
    assert len(framer.feed(GOOD, 0.01)) == 1
    assert framer.resync_count == resyncs


def test_max_payload_accepted() -> None:
    """Mirror of firmware test_max_payload_accepted: exactly 160 B is valid.

    A CRC-valid envelope decoding to exactly the 160-byte §1 bound must
    still be accepted (zero-free body, so the block is exactly 161 B).
    """
    body = bytes((i % 254) + 1 for i in range(codec.FRAME_MAX_BODY_BYTES))
    framer = FrameFramer()
    frames = framer.feed(encode_frame(int(codec.MsgId.SET_MODE), 255, body), 0.0)
    assert len(frames) == 1
    assert frames[0].body == body
    assert framer.resync_count == 0


def test_reset_clears_partial_without_counting() -> None:
    framer = FrameFramer()
    framer.feed(GOOD[:4], 0.0)
    framer.reset()
    assert framer.resync_count == 0
    assert framer.feed(GOOD, 0.0) == [codec.frame_decode(GOOD)]
