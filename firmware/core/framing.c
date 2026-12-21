/* framing.c — core framing reader (beads workspace-x85.2.1 + workspace-x85.2.2,
 * protocol §1.1–§1.3).
 *
 * See framing.h for the contract. Validation order per closed segment:
 * COBS decode → minimum envelope length → CRC-16/CCITT-FALSE (§1.2);
 * any failure flushes the accumulator and increments resync_count (§1.3).
 * Empty segments are handled by the delimiter-flood rule in the feed loop
 * (ARLO_FRAMING_FLOOD_THRESHOLD), and a byte gap over
 * ARLO_FRAMING_GAP_TIMEOUT_MS flushes a partial frame before the new byte
 * is accepted (§1.3).
 */
#include "framing.h"

#include <string.h>

void arlo_framing_init(arlo_framing_t *r, arlo_frame_sink sink, void *user) {
    if (r == NULL) {
        return;
    }
    memset(r, 0, sizeof *r);
    r->sink = sink;
    r->user = user;
}

void arlo_framing_flush(arlo_framing_t *r) {
    if (r == NULL) {
        return;
    }
    r->enc_len = 0;
    r->discarding = 0;
}

/* Validate one closed non-empty segment (enc[0..enc_len), delimiter
 * excluded) and emit it on success. Any failure is a §1.3 resync: flush +
 * resync_count++. */
static void framing_close_segment(arlo_framing_t *r) {
    arlo_frame_t frame;
    size_t raw_len = 0;
    uint16_t crc;
    uint16_t wire;
    int rc;

    /* A non-empty segment breaks any delimiter-flood run. */
    r->empty_run = 0;
    rc = arlo_cobs_decode(r->enc, r->enc_len, r->raw, sizeof r->raw, &raw_len);
    if (rc != ARLO_OK || raw_len < 4U) {
        /* Undecodable garbage or short of the minimum envelope (§1.2). */
        arlo_framing_flush(r);
        r->resync_count++;
        return;
    }
    crc = arlo_crc16_ccitt_false(r->raw, raw_len - 2U);
    wire = (uint16_t)((uint16_t)r->raw[raw_len - 2U] | ((uint16_t)r->raw[raw_len - 1U] << 8));
    if (crc != wire) {
        arlo_framing_flush(r);
        r->resync_count++;
        return;
    }
    frame.msg_id = r->raw[0];
    frame.seq = r->raw[1];
    frame.body = r->raw + 2;
    frame.body_len = raw_len - 4U;
    arlo_framing_flush(r);
    if (r->sink != NULL) {
        r->sink(r->user, &frame);
    }
}

void arlo_framing_feed(arlo_framing_t *r, const uint8_t *data, size_t len, uint32_t now_ms) {
    size_t i;
    if (r == NULL || data == NULL) {
        return;
    }
    if (len > 0) {
        /* §1.3 byte-gap rule: a feed arriving more than
         * ARLO_FRAMING_GAP_TIMEOUT_MS after the previous byte, with a
         * partial frame in progress, flushes it and counts exactly one
         * resync before the new byte is accepted. Wrap-safe unsigned
         * delta. A gap with no partial frame in progress is an idle link:
         * nothing to flush, no resync. */
        if (r->have_last_byte && r->enc_len > 0U &&
            (uint32_t)(now_ms - r->last_byte_ms) > ARLO_FRAMING_GAP_TIMEOUT_MS) {
            arlo_framing_flush(r);
            r->empty_run = 0;
            r->resync_count++;
        }
        r->last_byte_ms = now_ms;
        r->have_last_byte = 1;
    }
    for (i = 0; i < len; i++) {
        uint8_t b = data[i];
        if (b == ARLO_FRAME_DELIMITER) {
            if (r->discarding) {
                /* Bytes after an over-long-segment flush: swallow until the
                 * delimiter that resyncs the stream (§1.3). */
                r->discarding = 0;
            } else if (r->enc_len == 0U) {
                /* Empty segment: delimiter flood (§1.3). A run of
                 * ARLO_FRAMING_FLOOD_THRESHOLD empty segments counts as
                 * exactly one resync; further delimiters in the same run
                 * add none, and a shorter run counts none. */
                r->empty_run++;
                if (r->empty_run == ARLO_FRAMING_FLOOD_THRESHOLD) {
                    r->resync_count++;
                }
            } else {
                framing_close_segment(r);
            }
            continue;
        }
        if (r->discarding) {
            continue;
        }
        if (r->enc_len >= sizeof r->enc) {
            /* Segment exceeds the §1 max-payload bound: flush, count the
             * resync, swallow the rest until the next delimiter. */
            arlo_framing_flush(r);
            r->discarding = 1;
            r->empty_run = 0;
            r->resync_count++;
            continue;
        }
        r->empty_run = 0;
        r->enc[r->enc_len++] = b;
    }
}
