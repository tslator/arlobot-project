/* framing.c — core framing reader (bead workspace-x85.2.1, protocol §1.1–§1.3).
 *
 * See framing.h for the contract. Validation order per closed segment:
 * COBS decode → minimum envelope length → CRC-16/CCITT-FALSE (§1.2);
 * any failure flushes the accumulator and increments resync_count (§1.3).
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

/* Validate one closed segment (enc[0..enc_len), delimiter excluded) and
 * emit it on success. Any failure is a §1.3 resync: flush + resync_count++. */
static void framing_close_segment(arlo_framing_t *r) {
    arlo_frame_t frame;
    size_t raw_len = 0;
    uint16_t crc;
    uint16_t wire;
    int rc;

    if (r->enc_len == 0) {
        /* Empty segment: delimiter flood (§1.3). */
        r->resync_count++;
        return;
    }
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
    /* E1b slot: the 50 ms byte-gap flush (§1.3/§3.2) and delimiter-flood
     * timing rules check (uint32_t)(now_ms - r->last_byte_ms) here before
     * consuming bytes. Intentionally not implemented in E1a. */
    if (len > 0) {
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
            r->resync_count++;
            continue;
        }
        r->enc[r->enc_len++] = b;
    }
}
