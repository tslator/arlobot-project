/* test_session.c — Unity suite for the core session module (beads
 * workspace-x85.3.1 + workspace-x85.3.2, protocol §2/§2.1, §3.3, §3.4,
 * §4 message map).
 *
 * Covers: HELLO happy path (UNSYNC -> READY, HELLO_ACK emitted), the §2
 * major gate (NACK(VERSION_MISMATCH) err 9, session stays UNSYNC), §2.1
 * minor policy (any host minor accepted, including minor > fw minor),
 * HELLO_ACK field values from the init-time identity, pre-HELLO PING
 * answered with PONG (t_ms echo), the pre-HELLO gate NACK(NOT_READY) for a
 * representative command of every §4 class, §3.3 NACK(UNKNOWN_MSG) for
 * unknown ids in both states, dispatcher hand-off (known READY-state
 * commands report UNHANDLED), the §3.4 ACK-scope classifier over every
 * assigned §4 id, malformed-body rejects, and a repeated HELLO re-sending
 * HELLO_ACK (first-HELLO scope; §2.2 handover is E2d).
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

/* E2b: the §2 pre-HELLO gate covers a representative command of every §4
 * class — each known non-session id is NACK(NOT_READY) before HELLO, and
 * the gate rejects before any body decoding (empty bodies here). */
static void test_pre_hello_gate_all_classes(void) {
    static const uint8_t reps[] = {
        ARLO_MSG_RESET,         /* 0x0 System */
        ARLO_MSG_CMD_VEL,       /* 0x1 Control */
        ARLO_MSG_CAL_GET_TABLE, /* 0x3 Calibration */
        ARLO_MSG_RAW_MOTOR,     /* 0x3 Calibration (B2 fire-and-forget) */
        ARLO_MSG_CFG_GET,       /* 0x4 Config */
        ARLO_MSG_FAULT_GET,     /* 0x5 Fault */
    };
    for (unsigned i = 0; i < sizeof reps; i++) {
        char where[48];
        snprintf(where, sizeof where, "class rep 0x%02X handled", reps[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                      arlo_session_handle(&session, reps[i], (uint8_t)i, NULL, 0),
                                      where);
        expect_nack(i, reps[i], (uint8_t)i, ARLO_NACK_NOT_READY);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNSYNC, session.state, "stays UNSYNC");
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(sizeof reps, cap.count, "one NACK per command");
}

/* E2b: once READY the same known commands are the dispatcher's — the
 * session hands off (UNHANDLED) and emits nothing extra. */
static void test_ready_commands_unhandled(void) {
    static const uint8_t reps[] = {
        ARLO_MSG_RESET,
        ARLO_MSG_SET_MODE,
        ARLO_MSG_CAL_GET_TABLE,
        ARLO_MSG_RAW_MOTOR,
        ARLO_MSG_CFG_GET,
        ARLO_MSG_FAULT_GET,
    };
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    for (unsigned i = 0; i < sizeof reps; i++) {
        char where[48];
        snprintf(where, sizeof where, "ready cmd 0x%02X unhandled", reps[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                      arlo_session_handle(&session, reps[i], (uint8_t)i, NULL, 0),
                                      where);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "no replies (HELLO_ACK only)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "stays READY");
}

static void test_unknown_msg_nack_unsync(void) {
    /* §3.3 (E2b): unknown ids are NACK(UNKNOWN_MSG) pre-HELLO too —
     * deliberately loud; the dispatcher never sees them. */
    uint8_t junk[] = {0xAA};
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle(&session, 0x7FU, 1, junk, sizeof junk),
        "unknown handled");
    expect_nack(0, 0x7FU, 1, ARLO_NACK_UNKNOWN_MSG);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "only the NACK");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNSYNC, session.state, "state untouched");
}

static void test_unknown_msg_nack_ready(void) {
    /* §3.3 in the READY state as well. */
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle(&session, 0x00U, 2, NULL, 0), "unknown handled");
    expect_nack(1, 0x00U, 2, ARLO_NACK_UNKNOWN_MSG);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "HELLO_ACK + NACK");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "state untouched");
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

/* E2b: §3.4 ACK-scope classifier over every assigned §4 id, plus
 * unassigned ids reporting UNKNOWN (the §3.3 NACK path). */
typedef struct {
    uint8_t msg_id;
    arlo_ack_scope_t scope;
} ack_scope_case;

static const ack_scope_case ack_scope_table[] = {
    /* 0x0 System: ACKed except ACK/NACK/PONG and the HELLO_ACK reply. */
    {ARLO_MSG_HELLO, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_HELLO_ACK, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_PING, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_PONG, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_ACK, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_NACK, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_RESET, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_NVM_ERASE, ARLO_ACK_SCOPE_ACKED},
    /* 0x1 Control: all ACKed. */
    {ARLO_MSG_CMD_VEL, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_SET_MODE, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_ESTOP, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_ESTOP_CLEAR, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_ODOM_CLEAR, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_ENC_CLEAR, ARLO_ACK_SCOPE_ACKED},
    /* 0x2 Telemetry: never ACKed. */
    {ARLO_MSG_STATUS, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_ODOM, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_ENCODERS, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_SAMPLE, ARLO_ACK_SCOPE_NEVER},
    /* 0x3 Calibration: commands ACKed; CAL_TABLE reply and RAW_MOTOR (B2)
     * never. */
    {ARLO_MSG_CAL_GET_TABLE, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_CAL_TABLE, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_CAL_WRITE_TABLE, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_CAL_CLEAR, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_RAW_MOTOR, ARLO_ACK_SCOPE_NEVER},
    /* 0x4 Config: commands ACKed; CFG_SNAPSHOT reply never. */
    {ARLO_MSG_CFG_GET, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_CFG_SNAPSHOT, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_CFG_SET, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_CFG_SAVE, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_CFG_LOAD, ARLO_ACK_SCOPE_ACKED},
    {ARLO_MSG_CFG_CLEAR, ARLO_ACK_SCOPE_ACKED},
    /* 0x5 Fault: whole class never ACKed (v0.2). */
    {ARLO_MSG_FAULT, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_FAULT_GET, ARLO_ACK_SCOPE_NEVER},
};

static void test_ack_scope_table(void) {
    for (unsigned i = 0; i < sizeof ack_scope_table / sizeof ack_scope_table[0]; i++) {
        char where[48];
        snprintf(where, sizeof where, "id 0x%02X scope", ack_scope_table[i].msg_id);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ack_scope_table[i].scope,
                                      arlo_session_ack_scope(ack_scope_table[i].msg_id), where);
    }
}

static void test_ack_scope_unknown_ids(void) {
    /* Unassigned §4 space (0x52-0x5F, classes 0x6x-0xFx reserved, and the
     * gaps) classifies UNKNOWN: those ids take the §3.3 NACK path. */
    static const uint8_t unassigned[] = {0x00, 0x05, 0x0A, 0x0F, 0x16, 0x1F, 0x24, 0x2F,
                                         0x35, 0x3F, 0x46, 0x4F, 0x52, 0x5F, 0x60, 0xFF};
    for (unsigned i = 0; i < sizeof unassigned; i++) {
        char where[48];
        snprintf(where, sizeof where, "unassigned 0x%02X UNKNOWN", unassigned[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_ACK_SCOPE_UNKNOWN,
                                      arlo_session_ack_scope(unassigned[i]), where);
    }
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
    RUN_CASE(test_pre_hello_gate_all_classes);
    RUN_CASE(test_ready_commands_unhandled);
    RUN_CASE(test_unknown_msg_nack_unsync);
    RUN_CASE(test_unknown_msg_nack_ready);
    RUN_CASE(test_known_command_unhandled_when_ready);
    RUN_CASE(test_bad_hello_payload);
    RUN_CASE(test_repeat_hello_reacks);
    RUN_CASE(test_ack_scope_table);
    RUN_CASE(test_ack_scope_unknown_ids);
    RUN_CASE(test_end_to_end_via_framing);
    return (int)UNITY_END();
}
