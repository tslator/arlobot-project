/* test_session.c — Unity suite for the core session module (bead
 * workspace-x85.3.1, protocol §2/§2.1, §3.4, §4 0x0 System class).
 *
 * Covers: HELLO happy path (UNSYNC -> READY, HELLO_ACK emitted), the §2
 * major gate (NACK(VERSION_MISMATCH) err 9, session stays UNSYNC), §2.1
 * minor policy (any host minor accepted, including minor > fw minor),
 * HELLO_ACK field values from the init-time identity, pre-HELLO PING
 * answered with PONG (t_ms echo), pre-HELLO NACK(NOT_READY) for other
 * known commands, dispatcher hand-off (unknown ids and READY-state
 * commands report UNHANDLED), malformed-body rejects, and a repeated
 * HELLO re-sending HELLO_ACK (first-HELLO scope; §2.2 handover is E2d).
 * One end-to-end case drives the session through the framing reader.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arlobot_codec.h"
#include "framing.h"
#include "session.h"
#include "unity.h"

/* Identity used by the suite: the sim board_id constant (§2, C1) and a
 * representative firmware version. */
#define TEST_BOARD_ID 0x51C70001U
#define TEST_FW_MAJOR 0U
#define TEST_FW_MINOR 3U
#define TEST_FW_PATCH 7U
#define TEST_CAPS (ARLO_CAP_SIM | ARLO_CAP_CAL_TABLES_PRESENT)
#define TEST_MAX_SAMPLE_HZ 100U
#define TEST_BUILD_DATE 20261221U

static arlo_session_t session;
static arlo_framing_t reader;

/* Frames emitted by the session sink, in order, as full wire frames. */
#define CAP_MAX 8U
#define CAP_WIRE_MAX (ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U)
typedef struct {
    unsigned count;
    size_t len[CAP_MAX];
    uint8_t wire[CAP_MAX][CAP_WIRE_MAX];
} capture;

static capture cap;

static const arlo_session_init_t test_id = {
    TEST_BOARD_ID, TEST_FW_MAJOR,  TEST_FW_MINOR, TEST_FW_PATCH,
    TEST_CAPS,     TEST_MAX_SAMPLE_HZ,
    {'c', 'a', 'f', 'e', 'b', 'a', 'b', 'e'}, TEST_BUILD_DATE,
};

static void sink(void *user, const uint8_t *frame, size_t frame_len) {
    capture *c = (capture *)user;
    if (c->count < CAP_MAX && frame_len <= CAP_WIRE_MAX) {
        unsigned i = c->count;
        c->len[i] = frame_len;
        memcpy(c->wire[i], frame, frame_len);
    }
    c->count++;
}

void setUp(void) {
    memset(&cap, 0, sizeof cap);
    arlo_session_init(&session, &test_id, sink, &cap);
}

void tearDown(void) {}

/* Decode captured frame #i and assert its envelope. */
static void expect_msg(unsigned i, uint8_t msg_id, uint8_t *body, size_t body_cap,
                       size_t *body_len_out) {
    char where[64];
    uint8_t mid = 0, seq = 0;
    size_t blen = 0;
    snprintf(where, sizeof where, "frame %u emitted", i);
    TEST_ASSERT_TRUE_MESSAGE(cap.count > i, where);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK,
                                  arlo_frame_decode(cap.wire[i], cap.len[i], &mid, &seq, body,
                                                    body_cap, &blen),
                                  "captured frame decodes");
    snprintf(where, sizeof where, "frame %u msg_id", i);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(msg_id, mid, where);
    /* Emitted MCU frames carry envelope seq 0 (session.h). */
    snprintf(where, sizeof where, "frame %u seq", i);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, seq, where);
    if (body_len_out != NULL) {
        *body_len_out = blen;
    }
}

static void expect_nack(unsigned i, uint8_t ref_id, uint8_t ref_seq, uint8_t err_code) {
    uint8_t body[ARLO_FRAME_MAX_BODY_BYTES];
    arlo_nack_fields_t n;
    size_t blen = 0;
    expect_msg(i, ARLO_MSG_NACK, body, sizeof body, &blen);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_NACK_BODY_BYTES, (unsigned)blen, "NACK body length");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_nack_decode(body, blen, &n), "nack_decode");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ref_id, n.ref_id, "NACK ref_id");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ref_seq, n.ref_seq, "NACK ref_seq");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(err_code, n.err_code, "NACK err_code");
}

/* Encode a HELLO body with the codec. */
static size_t hello_body(uint8_t *body, size_t cap, uint8_t major, uint8_t minor) {
    arlo_hello_fields_t h;
    size_t n = 0;
    memset(&h, 0, sizeof h);
    h.major = major;
    h.minor = minor;
    memcpy(h.host_id, "pytest", 6);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_hello_encode(&h, body, cap, &n), "hello_encode");
    return n;
}

static void handle_hello(uint8_t major, uint8_t minor, uint8_t seq) {
    uint8_t body[ARLO_HELLO_BODY_BYTES];
    size_t n = hello_body(body, sizeof body, major, minor);
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle(&session, ARLO_MSG_HELLO, seq, body, n),
        "HELLO handled");
}

static void handle_ping(uint32_t t_ms, uint8_t seq) {
    arlo_ping_fields_t p;
    uint8_t body[ARLO_PING_BODY_BYTES];
    size_t n = 0;
    p.t_ms = t_ms;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_ping_encode(&p, body, sizeof body, &n),
                                  "ping_encode");
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle(&session, ARLO_MSG_PING, seq, body, n),
        "PING handled");
}

/* Assert the HELLO_ACK in captured frame #i echoes host major/minor and
 * carries the init-time identity. */
static void expect_hello_ack(unsigned i, uint8_t host_major, uint8_t host_minor) {
    uint8_t body[ARLO_FRAME_MAX_BODY_BYTES];
    arlo_hello_ack_fields_t a;
    size_t blen = 0;
    expect_msg(i, ARLO_MSG_HELLO_ACK, body, sizeof body, &blen);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_HELLO_ACK_BODY_BYTES, (unsigned)blen,
                                   "HELLO_ACK body length");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_hello_ack_decode(body, blen, &a), "hello_ack_decode");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(host_major, a.major, "HELLO_ACK echoes host major");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(host_minor, a.minor, "HELLO_ACK echoes host minor");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(TEST_FW_MAJOR, a.fw_maj, "fw_maj");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(TEST_FW_MINOR, a.fw_min, "fw_min");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(TEST_FW_PATCH, a.fw_patch, "fw_patch");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(TEST_BOARD_ID, a.board_id, "board_id");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(TEST_CAPS, a.caps, "caps");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(TEST_MAX_SAMPLE_HZ, a.max_sample_hz, "max_sample_hz");
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(test_id.git_hash, a.git_hash, sizeof a.git_hash, "git_hash");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(TEST_BUILD_DATE, a.build_date, "build_date");
}

/* ------------------------------------------------------------- cases --- */

static void test_hello_happy_path(void) {
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNSYNC, session.state, "starts UNSYNC");
    handle_hello(TEST_FW_MAJOR, 1U, 5);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "READY after HELLO");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "exactly one reply");
    expect_hello_ack(0, TEST_FW_MAJOR, 1U);
}

static void test_major_mismatch_stays_unsync(void) {
    /* Any major != fw major is rejected (§2), below or above. */
    handle_hello((uint8_t)(TEST_FW_MAJOR + 1U), 9U, 11);
    expect_nack(0, ARLO_MSG_HELLO, 11, ARLO_NACK_VERSION_MISMATCH);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "only the NACK");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNSYNC, session.state, "stays UNSYNC");
    /* The pre-HELLO rule keeps applying after a rejected HELLO. */
    handle_ping(1U, 12);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "PING still answered pre-HELLO");
    /* A later HELLO with the right major still succeeds. */
    handle_hello(TEST_FW_MAJOR, 0U, 13);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "READY after valid HELLO");
    expect_hello_ack(2, TEST_FW_MAJOR, 0U);
}

static void test_minor_high_accepted(void) {
    /* §2.1: host minor > fw minor is accepted — additive compatibility is
     * bounded by the unknown-ID NACK (§3.3), not by the handshake. */
    handle_hello(TEST_FW_MAJOR, (uint8_t)(TEST_FW_MINOR + 5U), 3);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "minor-high accepted");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "HELLO_ACK, not NACK");
    expect_hello_ack(0, TEST_FW_MAJOR, (uint8_t)(TEST_FW_MINOR + 5U));
}

static void test_hello_ack_field_values(void) {
    /* Full field-by-field check of HELLO_ACK against the init params,
     * including the exact 24-byte body and the host-version echo. */
    uint8_t body[ARLO_FRAME_MAX_BODY_BYTES];
    size_t blen = 0;
    handle_hello(TEST_FW_MAJOR, 2U, 77);
    expect_msg(0, ARLO_MSG_HELLO_ACK, body, sizeof body, &blen);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(24U, (unsigned)blen, "§4 HELLO_ACK body is 24 bytes");
    expect_hello_ack(0, TEST_FW_MAJOR, 2U);
}

static void test_ping_pre_hello_pong(void) {
    /* §2: PING is accepted before HELLO; PONG echoes t_ms (§4) and is
     * never ACKed (§3.4). */
    handle_ping(0xDEADBEEFU, 9);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "exactly one reply");
    uint8_t body[ARLO_FRAME_MAX_BODY_BYTES];
    arlo_pong_fields_t pong;
    size_t blen = 0;
    expect_msg(0, ARLO_MSG_PONG, body, sizeof body, &blen);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_PONG_BODY_BYTES, (unsigned)blen, "PONG body length");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_pong_decode(body, blen, &pong), "pong_decode");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0xDEADBEEFU, pong.t_ms, "PONG echoes t_ms");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNSYNC, session.state, "PING does not ready the link");
}

static void test_ping_after_ready(void) {
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    handle_ping(42U, 2);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "HELLO_ACK then PONG");
    uint8_t body[ARLO_FRAME_MAX_BODY_BYTES];
    arlo_pong_fields_t pong;
    size_t blen = 0;
    expect_msg(1, ARLO_MSG_PONG, body, sizeof body, &blen);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_pong_decode(body, blen, &pong), "pong_decode");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(42U, pong.t_ms, "PONG echoes t_ms");
}

static void test_not_ready_pre_hello(void) {
    /* §2: known non-session commands before HELLO -> NACK(NOT_READY). */
    uint8_t body[ARLO_SET_MODE_BODY_BYTES] = {ARLO_MODE_IDLE};
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED,
        arlo_session_handle(&session, ARLO_MSG_SET_MODE, 4, body, sizeof body), "handled");
    expect_nack(0, ARLO_MSG_SET_MODE, 4, ARLO_NACK_NOT_READY);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "only the NACK");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNSYNC, session.state, "stays UNSYNC");
}

static void test_unknown_msg_unhandled(void) {
    /* §3.3 NACK(UNKNOWN_MSG) is the dispatcher's job: the session reports
     * UNHANDLED and emits nothing. */
    uint8_t junk[] = {0xAA};
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_UNHANDLED, arlo_session_handle(&session, 0x7FU, 1, junk, sizeof junk),
        "unknown id unhandled");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "no reply from the session");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNSYNC, session.state, "state untouched");
}

static void test_known_command_unhandled_when_ready(void) {
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    uint8_t body[ARLO_SET_MODE_BODY_BYTES] = {ARLO_MODE_PID};
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_UNHANDLED, arlo_session_handle(&session, ARLO_MSG_SET_MODE, 2, body,
                                                    sizeof body),
        "dispatcher owns commands once READY");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "no extra reply (HELLO_ACK only)");
}

static void test_bad_hello_payload(void) {
    /* Truncated HELLO body -> NACK(BAD_PAYLOAD), state untouched. */
    uint8_t body[4] = {TEST_FW_MAJOR, 0, 'x', 'y'};
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle(&session, ARLO_MSG_HELLO, 6, body, sizeof body),
        "handled");
    expect_nack(0, ARLO_MSG_HELLO, 6, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNSYNC, session.state, "stays UNSYNC");
}

static void test_repeat_hello_reacks(void) {
    /* First-HELLO scope (E2d adds the §2.2 handover side effects): a
     * repeated successful HELLO re-sends HELLO_ACK and stays READY. */
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    handle_hello(TEST_FW_MAJOR, 4U, 2);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "second HELLO_ACK");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "stays READY");
    expect_hello_ack(1, TEST_FW_MAJOR, 4U);
}

/* End-to-end: framing reader -> session, wire bytes in, wire bytes out. */
static void framing_to_session(void *user, const arlo_frame_t *f) {
    (void)user;
    (void)arlo_session_handle(&session, f->msg_id, f->seq, f->body, f->body_len);
}

static void test_end_to_end_via_framing(void) {
    uint8_t hbody[ARLO_HELLO_ACK_BODY_BYTES];
    uint8_t wire[64];
    size_t hn = hello_body(hbody, sizeof hbody, TEST_FW_MAJOR, 1U);
    size_t n = 0;
    arlo_hello_ack_fields_t ack;
    uint8_t mid, seq;
    uint8_t ack_body[ARLO_HELLO_ACK_BODY_BYTES];
    size_t blen = 0;
    arlo_framing_init(&reader, framing_to_session, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK,
                                  arlo_frame_encode(wire, sizeof wire, &n, ARLO_MSG_HELLO, 33,
                                                    hbody, hn),
                                  "frame_encode");
    arlo_framing_feed(&reader, wire, n, 1000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "HELLO_ACK emitted through the pipeline");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK,
                                  arlo_frame_decode(cap.wire[0], cap.len[0], &mid, &seq, ack_body,
                                                    sizeof ack_body, &blen),
                                  "reply decodes");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_HELLO_ACK, mid, "HELLO_ACK");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_hello_ack_decode(ack_body, blen, &ack),
                                  "hello_ack_decode");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(TEST_BOARD_ID, ack.board_id, "board_id via pipeline");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "READY via pipeline");
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    UNITY_BEGIN();
    RUN_CASE(test_hello_happy_path);
    RUN_CASE(test_major_mismatch_stays_unsync);
    RUN_CASE(test_minor_high_accepted);
    RUN_CASE(test_hello_ack_field_values);
    RUN_CASE(test_ping_pre_hello_pong);
    RUN_CASE(test_ping_after_ready);
    RUN_CASE(test_not_ready_pre_hello);
    RUN_CASE(test_unknown_msg_unhandled);
    RUN_CASE(test_known_command_unhandled_when_ready);
    RUN_CASE(test_bad_hello_payload);
    RUN_CASE(test_repeat_hello_reacks);
    RUN_CASE(test_end_to_end_via_framing);
    return (int)UNITY_END();
}
