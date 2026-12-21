/* framing.h — core framing reader (bead workspace-x85.2.1, protocol §1.1–§1.3).
 *
 * Pure-C11 byte-feed reader: bytes arrive via arlo_framing_feed(), are
 * accumulated until the 0x00 delimiter, COBS-decoded (arlo_cobs_decode),
 * CRC-16/CCITT-FALSE verified (arlo_crc16_ccitt_false), and complete frames
 * are emitted to a caller-supplied callback (§1.1/§1.2).
 *
 * Desync (§1.3): on CRC failure, undecodable garbage, an over-long segment
 * (payload above the §1 160-byte bound), or an empty segment (delimiter
 * flood), the reader flushes its accumulator, increments resync_count, and
 * resyncs on the next 0x00. The reader does NOT judge msg_id validity —
 * unknown ids are the dispatcher's NACK(UNKNOWN_MSG) job (§3.3).
 *
 * now_ms is accepted and recorded on every feed so the E1b follow-up bead can
 * add the 50 ms byte-gap flush and flood rules without an API change; that
 * logic is deliberately NOT implemented here.
 *
 * No libc beyond stdint/stddef/string. No ports/ dependency: time is a
 * parameter, not a port call.
 */
#ifndef ARLOBOT_FRAMING_H
#define ARLOBOT_FRAMING_H

#include <stddef.h>
#include <stdint.h>

#include "arlobot_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One fully validated frame (§1.1/§1.2): msg_id, seq, and the body bytes
 * between seq and crc16. body points into the reader's internal decode
 * buffer and is valid only for the duration of the sink callback; copy it
 * if it must outlive the call. */
typedef struct arlo_frame {
    uint8_t msg_id;
    uint8_t seq;
    const uint8_t *body;
    size_t body_len;
} arlo_frame_t;

/* Frame sink. Called once per validated frame, from inside
 * arlo_framing_feed(). */
typedef void (*arlo_frame_sink)(void *user, const arlo_frame_t *frame);

/* Framing reader state. Exposed so callers can embed or statically
 * allocate it; treat the fields as internal. */
typedef struct arlo_framing {
    /* COBS-encoded bytes accumulated since the last 0x00. A well-formed
     * segment is at most 161 bytes (160-byte payload + COBS code byte);
     * one byte of slack so an over-long segment is caught by the bound
     * check rather than silently decoded. */
    uint8_t enc[ARLO_FRAME_MAX_PAYLOAD_BYTES + 2U];
    size_t enc_len;
    /* Decoded payload scratch (§1.2 envelope + CRC, pre-COBS). */
    uint8_t raw[ARLO_FRAME_MAX_PAYLOAD_BYTES];
    /* Set while discarding bytes until the next delimiter after an
     * over-long segment flushed the accumulator. */
    int discarding;
    /* Decoder resync events since init (§1.3; STATUS.resync_count source). */
    uint32_t resync_count;
    /* now_ms of the most recent feed with at least one byte; E1b slot for
     * the 50 ms byte-gap flush (wrap-safe delta math when added). */
    uint32_t last_byte_ms;
    int have_last_byte;
    arlo_frame_sink sink;
    void *user;
} arlo_framing_t;

/* Initialize (or reset) a reader. sink may be NULL to run the reader as a
 * pure validator/counter with no frame delivery. */
void arlo_framing_init(arlo_framing_t *r, arlo_frame_sink sink, void *user);

/* Flush the decoder: discard any partial frame without counting a resync
 * (the §1.3 flush primitive; also the §2.2 repeated-HELLO decoder flush). */
void arlo_framing_flush(arlo_framing_t *r);

/* Feed len bytes of link RX. now_ms is the caller's millisecond clock at
 * the moment of the feed (recorded for E1b; no timing rules applied yet).
 * Each validated frame in the byte stream is emitted to the sink in
 * arrival order. */
void arlo_framing_feed(arlo_framing_t *r, const uint8_t *data, size_t len, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_FRAMING_H */
