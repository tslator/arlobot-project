"""framing.py — streaming COBS framer over a raw byte stream.

Turns an untrusted byte stream (any ``link.transports`` binding) into
decoded frames per protocol §1.1/§1.2, implementing the §1.3 desync
recovery rule: on CRC failure, delimiter flood, or a byte gap > 50 ms the
partial frame is flushed and the decoder resyncs on the next delimiter.
Resync events are counted (the STATUS ``resync_count`` mirror, §5.1).

The framer deliberately accepts frames with unknown msg ids: §3.3 makes
unknown ids an application-level rejection, not a desync trigger, so the
session layer decides what to do with them.

Pure stdlib, single-threaded, clock injected by the caller (design §7).
"""

from __future__ import annotations

from arlobot.gen import codec
from arlobot.gen.codec import Frame

# §1.3 byte-gap decoder flush, in seconds (codec.TIMING_* is in ms).
BYTE_GAP_FLUSH_S = codec.TIMING_DECODER_BYTE_GAP_FLUSH_MS / 1000.0

# Hard cap on one COBS block: a max-size 160 B payload (§1) COBS-encodes
# to at most 161 bytes + delimiter; anything longer is noise flushed as a
# §1.3 desync rather than buffered without bound.
_MAX_BLOCK_BYTES = codec.FRAME_MAX_PAYLOAD_BYTES + 1


class FrameFramer:
    """Incremental frame decoder for one link direction (§1.1/§1.3).

    Feed every received chunk with :meth:`feed` (passing the caller's
    monotonic clock), call :meth:`flush_if_gap` before each blocking
    read, and consume the returned :class:`~arlobot.gen.codec.Frame`
    list. A decode failure never raises: the partial block is dropped,
    :attr:`resync_count` increments, and decoding resumes at the next
    delimiter.
    """

    def __init__(self) -> None:
        self._block = bytearray()
        self._last_byte_at: float | None = None
        self.resync_count = 0

    def feed(self, data: bytes, now: float) -> list[Frame]:
        """Decode ``data``; return the frames completed by this chunk."""
        frames: list[Frame] = []
        if data:
            self._last_byte_at = now
        for byte in data:
            if byte == codec.FRAME_DELIMITER:
                if not self._block:
                    # Delimiter with no block content: flood/noise (§1.3).
                    self._resync()
                    continue
                frame = self._decode_block(bytes(self._block))
                self._block.clear()
                if frame is not None:
                    frames.append(frame)
            else:
                self._block.append(byte)
                if len(self._block) > _MAX_BLOCK_BYTES:
                    # No plausible frame is this long: treat as noise.
                    self._block.clear()
                    self._resync()
        return frames

    def flush_if_gap(self, now: float) -> bool:
        """Flush a partial frame if the byte gap exceeded §1.3's 50 ms.

        Call before each blocking read with the current monotonic time.
        Returns True if a flush (and resync) happened.
        """
        if (
            self._block
            and self._last_byte_at is not None
            and now - self._last_byte_at > BYTE_GAP_FLUSH_S
        ):
            self._block.clear()
            self._resync()
            return True
        return False

    def reset(self) -> None:
        """Drop any partial frame without counting a resync (link reset)."""
        self._block.clear()
        self._last_byte_at = None

    def _resync(self) -> None:
        self.resync_count += 1

    def _decode_block(self, block: bytes) -> Frame | None:
        """Decode one COBS block (delimiter stripped); None on any failure."""
        try:
            raw = codec.cobs_decode(block)
        except codec.CodecError:
            self._resync()
            return None
        # Envelope floor: msg_id + seq + crc16 (§1.2).
        if len(raw) < 4:
            self._resync()
            return None
        # Normative §1 ceiling, checked before the CRC to match the MCU
        # codec, whose dst_cap=160 rejects an oversized payload before
        # the CRC is ever reached.
        if len(raw) > codec.FRAME_MAX_PAYLOAD_BYTES:
            self._resync()
            return None
        crc = codec.crc16_ccitt_false(raw[:-2])
        wire = int.from_bytes(raw[-2:], "little")
        if crc != wire:
            self._resync()
            return None
        # Unknown msg ids pass through (§3.3 is an application rejection,
        # not a framing desync); the session layer decides.
        return Frame(msg_id=raw[0], seq=raw[1], body=bytes(raw[2:-2]))


def encode_frame(msg_id: int, seq: int, body: bytes = b"") -> bytes:
    """Encode one wire frame (§1.1): COBS envelope + delimiter."""
    return codec.frame_encode(msg_id, seq, body)
