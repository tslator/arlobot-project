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


def test_reset_clears_partial_without_counting() -> None:
    framer = FrameFramer()
    framer.feed(GOOD[:4], 0.0)
    framer.reset()
    assert framer.resync_count == 0
    assert framer.feed(GOOD, 0.0) == [codec.frame_decode(GOOD)]
