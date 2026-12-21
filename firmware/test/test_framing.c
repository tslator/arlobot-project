/* test_framing.c — Unity suite for the core framing reader (bead
 * workspace-x85.2.1, protocol §1.1–§1.3).
 *
 * Covers: valid frame (incl. empty body), bad CRC, undecodable garbage
 * before a frame, frames split across feeds, the 160-byte max-payload
 * bound (accepted at the bound, resync above it), delimiter flood, and
 * explicit flush. The now_ms feed parameter is exercised but the 50 ms
 * byte-gap/flood timing rules are E1b and are NOT asserted here.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arlobot_codec.h"
#include "framing.h"
#include "unity.h"

static arlo_framing_t reader;

/* Frames captured from the sink, in arrival order. */
#define CAP_MAX 8U
#define CAP_BODY_MAX 256U
typedef struct {
    unsigned count;
    uint8_t msg_id[CAP_MAX];
    uint8_t seq[CAP_MAX];
    size_t body_len[CAP_MAX];
    uint8_t body[CAP_MAX][CAP_BODY_MAX];
} capture;

static capture cap;

void setUp(void) {
    memset(&cap, 0, sizeof cap);
    arlo_framing_init(&reader, NULL, NULL);
}

void tearDown(void) {}

static void sink(void *user, const arlo_frame_t *f) {
    capture *c = (capture *)user;
    if (c->count < CAP_MAX) {
        unsigned i = c->count;
        c->msg_id[i] = f->msg_id;
        c->seq[i] = f->seq;
        c->body_len[i] = f->body_len;
        if (f->body_len > 0 && f->body_len <= CAP_BODY_MAX) {
            memcpy(c->body[i], f->body, f->body_len);
        }
    }
    c->count++;
}

static void reader_with_sink(void) { arlo_framing_init(&reader, sink, &cap); }

/* Encode a frame with the codec (the reference the reader must agree with). */
static size_t build_frame(uint8_t *wire, size_t cap, uint8_t msg_id, uint8_t seq,
                          const uint8_t *body, size_t body_len) {
    size_t n = 0;
    int rc = arlo_frame_encode(wire, cap, &n, msg_id, seq, body, body_len);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, rc, "frame_encode");
    return n;
}

/* Assert frame #i of the capture (callers assert the exact final count
 * when they care about "no more frames"). */
static void expect_frame(unsigned i, uint8_t msg_id, uint8_t seq, const uint8_t *body,
                         size_t body_len) {
    char where[64];
    snprintf(where, sizeof where, "frame %u emitted", i);
    TEST_ASSERT_TRUE_MESSAGE(cap.count > i, where);
    snprintf(where, sizeof where, "frame %u msg_id", i);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(msg_id, cap.msg_id[i], where);
    snprintf(where, sizeof where, "frame %u seq", i);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(seq, cap.seq[i], where);
    snprintf(where, sizeof where, "frame %u body_len", i);
    TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned)body_len, (unsigned)cap.body_len[i], where);
    if (body_len > 0) {
        snprintf(where, sizeof where, "frame %u body", i);
        TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(body, cap.body[i], body_len, where);
    }
}

/* ------------------------------------------------------------- cases --- */

static void test_valid_frame(void) {
    uint8_t body[] = {0x11, 0x22, 0x33, 0x44}; /* PING t_ms = 0x44332211 LE */
    uint8_t wire[64];
    size_t n = build_frame(wire, sizeof wire, ARLO_MSG_PING, 7, body, sizeof body);
    reader_with_sink();
    arlo_framing_feed(&reader, wire, n, 1000U);
    expect_frame(0, ARLO_MSG_PING, 7, body, sizeof body);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, (unsigned)reader.resync_count, "resync_count");
}

static void test_empty_body_frame(void) {
    uint8_t wire[64];
    size_t n = build_frame(wire, sizeof wire, ARLO_MSG_ESTOP, 0, NULL, 0);
    reader_with_sink();
    arlo_framing_feed(&reader, wire, n, 0U);
    expect_frame(0, ARLO_MSG_ESTOP, 0, NULL, 0);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, (unsigned)reader.resync_count, "resync_count");
}

static void test_two_frames_one_feed(void) {
    uint8_t b1[] = {0x06, 0x00}; /* ACK */
    uint8_t b2[] = {0x07, 0x00, 0x02};
    uint8_t wire[128];
    size_t off = build_frame(wire, sizeof wire, ARLO_MSG_ACK, 1, b1, sizeof b1);
    off += build_frame(wire + off, sizeof wire - off, ARLO_MSG_NACK, 2, b2, sizeof b2);
    reader_with_sink();
    arlo_framing_feed(&reader, wire, off, 50U);
    expect_frame(0, ARLO_MSG_ACK, 1, b1, sizeof b1);
    expect_frame(1, ARLO_MSG_NACK, 2, b2, sizeof b2);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "exactly two frames");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, (unsigned)reader.resync_count, "resync_count");
}

static void test_bad_crc(void) {
    uint8_t body[] = {0xAA, 0xBB};
    uint8_t wire[64], good[64];
    size_t n = build_frame(wire, sizeof wire, ARLO_MSG_PING, 3, body, sizeof body);
    size_t gn;
    reader_with_sink();
    wire[n - 2] ^= 0xFFU; /* corrupt the CRC (last two bytes before 0x00) */
    arlo_framing_feed(&reader, wire, n, 100U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "no frame after bad CRC");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, (unsigned)reader.resync_count, "resync after bad CRC");
    /* Resync on the next 0x00: a following valid frame is emitted normally. */
    gn = build_frame(good, sizeof good, ARLO_MSG_PING, 4, body, sizeof body);
    arlo_framing_feed(&reader, good, gn, 150U);
    expect_frame(0, ARLO_MSG_PING, 4, body, sizeof body);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, (unsigned)reader.resync_count, "resync_count stays 1");
}

static void test_garbage_before_frame(void) {
    /* Undecodable COBS garbage (a code byte promising more data than
     * follows) terminated by the delimiter, then a valid frame. */
    static const uint8_t garbage[] = {0x11, 0x22, 0x33, 0x00};
    uint8_t body[] = {0x01, 0x02};
    uint8_t wire[64];
    size_t n = build_frame(wire, sizeof wire, ARLO_MSG_PING, 9, body, sizeof body);
    reader_with_sink();
    arlo_framing_feed(&reader, garbage, sizeof garbage, 0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "no frame from garbage");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, (unsigned)reader.resync_count, "resync on garbage");
    arlo_framing_feed(&reader, wire, n, 5U);
    expect_frame(0, ARLO_MSG_PING, 9, body, sizeof body);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, (unsigned)reader.resync_count, "resync_count stays 1");
}

static void test_garbage_decodes_but_bad_crc(void) {
    /* Well-formed COBS that decodes cleanly but fails the CRC check. */
    static const uint8_t junk[] = {0x05, 0xDE, 0xAD, 0xBE, 0xEF, 0x00};
    reader_with_sink();
    arlo_framing_feed(&reader, junk, sizeof junk, 0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "no frame from junk");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, (unsigned)reader.resync_count, "resync on junk CRC");
}

static void test_split_across_feeds(void) {
    uint8_t body[] = {0x01, 0x02, 0x03, 0x04, 0x05};
    uint8_t wire[64];
    size_t n = build_frame(wire, sizeof wire, ARLO_MSG_CMD_VEL, 200, body, sizeof body);
    size_t i;
    reader_with_sink();
    for (i = 0; i < n; i++) {
        arlo_framing_feed(&reader, &wire[i], 1, (uint32_t)i);
    }
    expect_frame(0, ARLO_MSG_CMD_VEL, 200, body, sizeof body);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, (unsigned)reader.resync_count, "resync_count");
    TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned)(n - 1), (unsigned)reader.last_byte_ms,
                                   "now_ms recorded for E1b");
}

static void test_split_midframe_between_two_frames(void) {
    uint8_t b1[] = {0x01};
    uint8_t b2[] = {0x02, 0x03};
    uint8_t wire[128];
    size_t n1 = build_frame(wire, sizeof wire, ARLO_MSG_SET_MODE, 1, b1, sizeof b1);
    size_t n2 = build_frame(wire + n1, sizeof wire - n1, ARLO_MSG_SET_MODE, 2, b2, sizeof b2);
    size_t cut = n1 + n2 / 2U;
    reader_with_sink();
    arlo_framing_feed(&reader, wire, cut, 0U);
    expect_frame(0, ARLO_MSG_SET_MODE, 1, b1, sizeof b1);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "second frame not yet emitted");
    arlo_framing_feed(&reader, wire + cut, n2 - (cut - n1), 10U);
    expect_frame(1, ARLO_MSG_SET_MODE, 2, b2, sizeof b2);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, (unsigned)reader.resync_count, "resync_count");
}

static void test_max_payload_accepted(void) {
    /* Body exactly at ARLO_FRAME_MAX_BODY_BYTES: payload is exactly the
     * 160-byte §1 bound and must be accepted. */
    uint8_t body[ARLO_FRAME_MAX_BODY_BYTES];
    uint8_t wire[256];
    size_t i, n;
    for (i = 0; i < sizeof body; i++) {
        body[i] = (uint8_t)(i * 3U + 1U);
    }
    n = build_frame(wire, sizeof wire, ARLO_MSG_CAL_TABLE, 255, body, sizeof body);
    reader_with_sink();
    arlo_framing_feed(&reader, wire, n, 0U);
    expect_frame(0, ARLO_MSG_CAL_TABLE, 255, body, sizeof body);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, (unsigned)reader.resync_count, "resync_count");
}

static void test_over_max_payload_resyncs(void) {
    /* Manually build a frame whose payload exceeds the 160-byte bound
     * (arlo_frame_encode refuses those): msg_id | seq | 157 body | crc. */
    uint8_t raw[161];
    uint8_t wire[256];
    uint8_t good[64];
    size_t enc_len, gn, i;
    uint16_t crc;
    raw[0] = ARLO_MSG_PING;
    raw[1] = 1;
    for (i = 2; i < 159; i++) {
        raw[i] = (uint8_t)i;
    }
    crc = arlo_crc16_ccitt_false(raw, 159);
    raw[159] = (uint8_t)(crc & 0xFFU);
    raw[160] = (uint8_t)(crc >> 8);
    enc_len = arlo_cobs_encode(raw, sizeof raw, wire, sizeof wire - 1U);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, (int)enc_len, "cobs_encode");
    wire[enc_len] = ARLO_FRAME_DELIMITER;
    reader_with_sink();
    arlo_framing_feed(&reader, wire, enc_len + 1U, 0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "no frame above the payload bound");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, (unsigned)reader.resync_count, "resync on oversized");
    /* Stream still recovers on the next delimiter. */
    gn = build_frame(good, sizeof good, ARLO_MSG_PING, 2, NULL, 0);
    arlo_framing_feed(&reader, good, gn, 10U);
    expect_frame(0, ARLO_MSG_PING, 2, NULL, 0);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, (unsigned)reader.resync_count, "resync_count stays 1");
}

static void test_runaway_segment_without_delimiter(void) {
    /* A flood of non-delimiter bytes far beyond the bound: one resync, and
     * the reader recovers once a delimiter arrives. */
    uint8_t junk[400];
    uint8_t good[64];
    size_t i, gn;
    for (i = 0; i < sizeof junk; i++) {
        junk[i] = (uint8_t)(i % 255U + 1U); /* never 0x00 */
    }
    reader_with_sink();
    arlo_framing_feed(&reader, junk, sizeof junk, 0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, (unsigned)reader.resync_count, "one resync for the run");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "no frames");
    junk[0] = ARLO_FRAME_DELIMITER; /* resync delimiter */
    arlo_framing_feed(&reader, junk, 1, 5U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, (unsigned)reader.resync_count, "resync delimiter swallowed");
    gn = build_frame(good, sizeof good, ARLO_MSG_PING, 5, NULL, 0);
    arlo_framing_feed(&reader, good, gn, 10U);
    expect_frame(0, ARLO_MSG_PING, 5, NULL, 0);
}

static void test_delimiter_flood(void) {
    uint8_t wire[64];
    size_t n = build_frame(wire, sizeof wire, ARLO_MSG_PING, 1, NULL, 0);
    uint8_t extra = ARLO_FRAME_DELIMITER;
    reader_with_sink();
    arlo_framing_feed(&reader, wire, n, 0U);
    expect_frame(0, ARLO_MSG_PING, 1, NULL, 0);
    arlo_framing_feed(&reader, &extra, 1, 1U); /* empty segment: flood */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, (unsigned)reader.resync_count, "flood resync");
    arlo_framing_feed(&reader, &extra, 1, 2U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, (unsigned)reader.resync_count, "flood resync again");
}

static void test_flush_discards_partial_without_resync(void) {
    uint8_t body[] = {0x0A, 0x0B, 0x0C};
    uint8_t wire[64];
    size_t n = build_frame(wire, sizeof wire, ARLO_MSG_PING, 6, body, sizeof body);
    reader_with_sink();
    arlo_framing_feed(&reader, wire, n / 2U, 0U); /* partial frame */
    arlo_framing_flush(&reader);                  /* §1.3/§2.2 flush */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, (unsigned)reader.resync_count, "flush is not a resync");
    arlo_framing_feed(&reader, wire, n, 10U);
    expect_frame(0, ARLO_MSG_PING, 6, body, sizeof body);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, (unsigned)reader.resync_count, "resync_count stays 0");
}

static void test_now_ms_recorded(void) {
    /* E1a contract: now_ms is accepted and stored for E1b; no timing rule
     * fires yet — a 10 s gap must NOT resync. */
    uint8_t b1[64], b2[64];
    size_t n1 = build_frame(b1, sizeof b1, ARLO_MSG_PING, 1, NULL, 0);
    size_t n2 = build_frame(b2, sizeof b2, ARLO_MSG_PING, 2, NULL, 0);
    reader_with_sink();
    arlo_framing_feed(&reader, b1, n1, 100U);
    arlo_framing_feed(&reader, b2, n2, 10100U); /* 10 s later */
    expect_frame(0, ARLO_MSG_PING, 1, NULL, 0);
    expect_frame(1, ARLO_MSG_PING, 2, NULL, 0);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "exactly two frames");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, (unsigned)reader.resync_count, "no gap resync in E1a");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(10100U, (unsigned)reader.last_byte_ms, "now_ms stored");
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    UNITY_BEGIN();
    RUN_CASE(test_valid_frame);
    RUN_CASE(test_empty_body_frame);
    RUN_CASE(test_two_frames_one_feed);
    RUN_CASE(test_bad_crc);
    RUN_CASE(test_garbage_before_frame);
    RUN_CASE(test_garbage_decodes_but_bad_crc);
    RUN_CASE(test_split_across_feeds);
    RUN_CASE(test_split_midframe_between_two_frames);
    RUN_CASE(test_max_payload_accepted);
    RUN_CASE(test_over_max_payload_resyncs);
    RUN_CASE(test_runaway_segment_without_delimiter);
    RUN_CASE(test_delimiter_flood);
    RUN_CASE(test_flush_discards_partial_without_resync);
    RUN_CASE(test_now_ms_recorded);
    return (int)UNITY_END();
}
