/* test_session.c — Unity suite for the core session module (protocol
 * §2/§2.1, §3.3, §3.4, §4 message map).
 *
 * Covers: HELLO happy path (UNSYNC -> READY, HELLO_ACK emitted), the §2
 * major gate (NACK(VERSION_MISMATCH) err 9, session stays UNSYNC), §2.1
 * minor policy (any host minor accepted, including minor > fw minor),
 * HELLO_ACK field values from the init-time identity, pre-HELLO PING
 * answered with PONG (t_ms echo), the pre-HELLO gate NACK(NOT_READY) for a
 * representative command of every §4 class, §3.3 NACK(UNKNOWN_MSG) for
 * unknown ids in both states, dispatcher hand-off (known READY-state
 * commands report UNHANDLED), the §3.4 ACK-scope classifier over every
 * assigned §4 id, and malformed-body rejects.
 * The §3.1/§3.2/§3.4 cases add: command-to-response pairing for every
 * ACKed-class id (session-owned answers plus the pending-slot record the
 * dispatcher's ACK pairs with), in-order responses for back-to-back
 * commands, RAW_MOTOR fire-and-forget (no ACK, pending slot undisturbed,
 * liveness counter observable — decode-gated: only successfully decoded
 * frames feed it, malformed bodies are dropped silently), HELLO freeing
 * the pending slot, NACKs
 * carrying the correct err_code with exactly one response per reject, and
 * never-ACKed classes emitting nothing. A repeated HELLO with no handover
 * hooks installed re-sends HELLO_ACK and frees the slot (hooks are opt-in).
 * The §2.2 handover + BUSY cases add: the repeated-HELLO control handover
 * (ACK-then-act
 * ordering via an event log, window slot freed, decoder-flush and
 * force-IDLE callbacks fired, stub latch/diagnostic-counter state proven to
 * survive), the failed-HELLO complete no-op, and the controlling-client
 * rule — NACK(BUSY err 7) for non-controlling clients until they re-HELLO
 * and transfer control.
 * §2.2 conformance (§8 v0.4): case (c) live-config survival and
 * case (d) in-flight CFG_SAVE ACK ordering are dedicated cases below;
 * (a)/(b) ride on test_handover_ack_then_act plus the modectl suite
 * (test_force_idle, test_latch_blocks_entry), and (e) is
 * test_failed_hello_is_complete_noop.
 * One end-to-end case drives the session through the framing reader.
 *
 * Plan/decision IDs: B2, C1, C7
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arlobot_codec.h"
#include "config.h"
#include "framing.h"
#include "session.h"
#include "unity.h"

/* Identity used by the suite: the sim board_id constant (§2) and a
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

/* ---- §2.2 handover hooks + latch/counter stub state --------------------
 * Safety latches (estop_latched, latched fw_fault, nvm_error) and
 * diagnostic counters (resync_count, FAULT event counters) live outside the
 * session (mode/motor path, E3+). §2.2 forbids a repeated HELLO from
 * clearing them; these stubs stand in for that external state so the tests
 * can prove the handover leaves it untouched. The session's own
 * raw_motor_liveness counter doubles as an in-session diagnostic counter. */
static struct {
    unsigned estop_latched;
    unsigned fw_fault_latched;
    unsigned nvm_error;
    uint32_t resync_count;
    uint32_t fault_event_count;
} stub_latches;

/* Handover hook bookkeeping: call counts plus an event log proving the
 * §2.2 ACK-then-act order — 'A' = frame emitted (sink), 'F' = decoder-flush
 * callback, 'I' = force-IDLE callback. A repeated HELLO must log "AFI". */
static struct {
    unsigned flush_calls;
    unsigned force_idle_calls;
} stub_hooks;
static char evt[32];
static unsigned evt_n;

/* Appends an event char to the evt log (dropped once full); see the
 * "AFI" note above. */
static void evt_push(char c) {
    if (evt_n + 1U < sizeof evt) {
        evt[evt_n++] = c;
        evt[evt_n] = '\0';
    }
}

/* Decoder-flush handover hook stub: counts the call, logs 'F'. */
static void stub_decoder_flush(void *user) {
    (void)user;
    stub_hooks.flush_calls++;
    evt_push('F');
}

/* Force-IDLE handover hook stub: counts the call, logs 'I'. */
static void stub_force_idle(void *user) {
    (void)user;
    stub_hooks.force_idle_calls++;
    evt_push('I');
}

/* Fills stub_latches with distinctive nonzero values so any handover
 * that clears or resets them is visible. */
static void seed_latches(void) {
    stub_latches.estop_latched = 1;
    stub_latches.fw_fault_latched = 1;
    stub_latches.nvm_error = 1;
    stub_latches.resync_count = 7U;
    stub_latches.fault_event_count = 3U;
}

/* Asserts stub_latches still holds the seed_latches() values; where
 * names the case in the resync-count failure message. */
static void expect_latches_untouched(const char *where) {
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_latches.estop_latched, "estop_latched survives");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_latches.fw_fault_latched, "latched fw_fault survives");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_latches.nvm_error, "nvm_error survives");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(7, stub_latches.resync_count, where);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, stub_latches.fault_event_count, "fault counters survive");
}

static const arlo_session_init_t test_id = {
    TEST_BOARD_ID,
    TEST_FW_MAJOR,
    TEST_FW_MINOR,
    TEST_FW_PATCH,
    TEST_CAPS,
    TEST_MAX_SAMPLE_HZ,
    {'c', 'a', 'f', 'e', 'b', 'a', 'b', 'e'},
    TEST_BUILD_DATE,
};

/* Session emit sink: stores each emitted frame's full wire bytes in
 * arrival order; count keeps incrementing past CAP_MAX so overflow is
 * observable, not dropped. Logs 'A' for event-order checks. */
static void sink(void *user, const uint8_t *frame, size_t frame_len) {
    capture *c = (capture *)user;
    evt_push('A'); /* record emission order against the handover hooks */
    if (c->count < CAP_MAX && frame_len <= CAP_WIRE_MAX) {
        unsigned i = c->count;
        c->len[i] = frame_len;
        memcpy(c->wire[i], frame, frame_len);
    }
    c->count++;
}

void setUp(void) {
    memset(&cap, 0, sizeof cap);
    memset(&stub_latches, 0, sizeof stub_latches);
    memset(&stub_hooks, 0, sizeof stub_hooks);
    memset(evt, 0, sizeof evt);
    evt_n = 0;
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
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_OK, arlo_frame_decode(cap.wire[i], cap.len[i], &mid, &seq, body, body_cap, &blen),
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

/* Decode captured frame #i as a NACK and assert its ref_id/ref_seq/
 * err_code. */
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

/* Decode captured frame #i as a PONG echoing t_ms. */
static void expect_pong(unsigned i, uint32_t t_ms) {
    uint8_t body[ARLO_FRAME_MAX_BODY_BYTES];
    arlo_pong_fields_t p;
    size_t blen = 0;
    expect_msg(i, ARLO_MSG_PONG, body, sizeof body, &blen);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_PONG_BODY_BYTES, (unsigned)blen, "PONG body length");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_pong_decode(body, blen, &p), "pong_decode");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(t_ms, p.t_ms, "PONG echoes t_ms");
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

/* Encode a HELLO (host major/minor) and feed it to the session; asserts
 * the session handled it. */
static void handle_hello(uint8_t major, uint8_t minor, uint8_t seq) {
    uint8_t body[ARLO_HELLO_BODY_BYTES];
    size_t n = hello_body(body, sizeof body, major, minor);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_HELLO, seq, body, n),
                                  "HELLO handled");
}

/* Encode a PING(t_ms) and feed it to the session; asserts the session
 * handled it. */
static void handle_ping(uint32_t t_ms, uint8_t seq) {
    arlo_ping_fields_t p;
    uint8_t body[ARLO_PING_BODY_BYTES];
    size_t n = 0;
    p.t_ms = t_ms;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_ping_encode(&p, body, sizeof body, &n),
                                  "ping_encode");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_PING, seq, body, n),
                                  "PING handled");
}

/* HELLO/PING attributed to a specific client id. */
static void handle_hello_from(uint32_t client, uint8_t major, uint8_t minor, uint8_t seq) {
    uint8_t body[ARLO_HELLO_BODY_BYTES];
    size_t n = hello_body(body, sizeof body, major, minor);
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED,
        arlo_session_handle_from(&session, client, ARLO_MSG_HELLO, seq, body, n), "HELLO handled");
}

static void handle_ping_from(uint32_t client, uint32_t t_ms, uint8_t seq) {
    arlo_ping_fields_t p;
    uint8_t body[ARLO_PING_BODY_BYTES];
    size_t n = 0;
    p.t_ms = t_ms;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_ping_encode(&p, body, sizeof body, &n),
                                  "ping_encode");
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED,
        arlo_session_handle_from(&session, client, ARLO_MSG_PING, seq, body, n), "PING handled");
}

/* Assert the window-1 pending slot (§3.1) records this command. */
static void expect_pending(uint8_t msg_id, uint8_t seq) {
    uint8_t pm = 0xFF, ps = 0xFF;
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, arlo_session_pending(&session, &pm, &ps), "pending occupied");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(msg_id, pm, "pending msg_id");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(seq, ps, "pending seq");
}

/* Asserts the window-1 pending slot is empty. */
static void expect_no_pending(void) {
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_session_pending(&session, NULL, NULL), "pending empty");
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
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_hello_ack_decode(body, blen, &a),
                                  "hello_ack_decode");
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
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNSYNC, session.state,
                                  "PING does not ready the link");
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

/* The §2 pre-HELLO gate covers a representative command of every §4
 * class — each known non-session id is NACK(NOT_READY) before HELLO, and
 * the gate rejects before any body decoding (empty bodies here). */
static void test_pre_hello_gate_all_classes(void) {
    static const uint8_t reps[] = {
        ARLO_MSG_RESET,         /* 0x0 System */
        ARLO_MSG_CMD_VEL,       /* 0x1 Control */
        ARLO_MSG_CAL_GET_TABLE, /* 0x3 Calibration */
        ARLO_MSG_RAW_MOTOR,     /* 0x3 Calibration (fire-and-forget) */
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

/* Once READY the same known commands are the dispatcher's — the
 * session hands off (UNHANDLED) and emits nothing extra. (RAW_MOTOR is
 * not in this list: the session consumes it fire-and-forget,
 * see test_raw_motor_fire_and_forget.) */
static void test_ready_commands_unhandled(void) {
    static const uint8_t reps[] = {
        ARLO_MSG_RESET,   ARLO_MSG_SET_MODE,  ARLO_MSG_CAL_GET_TABLE,
        ARLO_MSG_CFG_GET, ARLO_MSG_FAULT_GET,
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
    /* §3.3: unknown ids are NACK(UNKNOWN_MSG) pre-HELLO too —
     * deliberately loud; the dispatcher never sees them. */
    uint8_t junk[] = {0xAA};
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle(&session, 0x7FU, 1, junk, sizeof junk),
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
        ARLO_SESSION_UNHANDLED,
        arlo_session_handle(&session, ARLO_MSG_SET_MODE, 2, body, sizeof body),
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
    /* A repeated successful HELLO re-sends HELLO_ACK and stays READY.
     * No handover hooks are installed here: the §2.2 effects are opt-in
     * callbacks (see the §2.2 handover cases). */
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
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_OK, arlo_frame_encode(wire, sizeof wire, &n, ARLO_MSG_HELLO, 33, hbody, hn),
        "frame_encode");
    arlo_framing_feed(&reader, wire, n, 1000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "HELLO_ACK emitted through the pipeline");
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_OK,
        arlo_frame_decode(cap.wire[0], cap.len[0], &mid, &seq, ack_body, sizeof ack_body, &blen),
        "reply decodes");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_HELLO_ACK, mid, "HELLO_ACK");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_hello_ack_decode(ack_body, blen, &ack),
                                  "hello_ack_decode");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(TEST_BOARD_ID, ack.board_id, "board_id via pipeline");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "READY via pipeline");
}

/* ------------------------------------------ §3.1/§3.4 pairing cases --- */

/* Command-to-response pairing for the session-owned ACKed commands:
 * each HELLO is answered by exactly one HELLO_ACK and each PING by exactly
 * one PONG, in call order, and neither leaves the pending slot occupied
 * (answered inside the same handle call). */
static void test_acked_pairing_session_owned(void) {
    handle_hello(TEST_FW_MAJOR, 0U, 10);
    handle_ping(100U, 11);
    handle_ping(111U, 12);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, cap.count, "exactly one response per command");
    expect_hello_ack(0, TEST_FW_MAJOR, 0U);
    expect_pong(1, 100U);
    expect_pong(2, 111U);
    expect_no_pending();
}

/* Command-to-ACK pairing for every dispatcher-owned ACKed-class id
 * (§3.4): the session hands the command off and records exactly its
 * msg_id+seq in the single pending slot — the dispatcher's ACK/NACK
 * (ref_id/ref_seq) pairs with that record. The session itself emits no
 * ACK for them. */
static void test_acked_pairing_dispatcher(void) {
    static const uint8_t acked[] = {
        ARLO_MSG_RESET,         ARLO_MSG_NVM_ERASE,       ARLO_MSG_CMD_VEL,    ARLO_MSG_SET_MODE,
        ARLO_MSG_ESTOP,         ARLO_MSG_ESTOP_CLEAR,     ARLO_MSG_ODOM_CLEAR, ARLO_MSG_ENC_CLEAR,
        ARLO_MSG_CAL_GET_TABLE, ARLO_MSG_CAL_WRITE_TABLE, ARLO_MSG_CAL_CLEAR,  ARLO_MSG_CFG_GET,
        ARLO_MSG_CFG_SET,       ARLO_MSG_CFG_SAVE,        ARLO_MSG_CFG_LOAD,   ARLO_MSG_CFG_CLEAR,
    };
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    for (unsigned i = 0; i < sizeof acked; i++) {
        char where[48];
        uint8_t seq = (uint8_t)(0x20U + i);
        snprintf(where, sizeof where, "id 0x%02X ACKed", acked[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_ACK_SCOPE_ACKED, arlo_session_ack_scope(acked[i]),
                                      where);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                      arlo_session_handle(&session, acked[i], seq, NULL, 0),
                                      "dispatcher owns the command");
        snprintf(where, sizeof where, "id 0x%02X pending", acked[i]);
        expect_pending(acked[i], seq);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "session emits no ACK itself");
}

/* Back-to-back commands arriving before the previous one is ACKed
 * (window-1 is host-enforced, §3.1): every command is still processed and
 * answered in arrival order — no reordering, no merging, none dropped. */
static void test_back_to_back_in_order(void) {
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    /* A dispatcher command followed by a second one before the first is
     * ACKed: both are handed off in order; the slot moves to the newest
     * in-flight command. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_CMD_VEL, 2, NULL, 0),
                                  "first cmd processed");
    expect_pending(ARLO_MSG_CMD_VEL, 2);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_SET_MODE, 3, NULL, 0),
                                  "second cmd processed in order");
    expect_pending(ARLO_MSG_SET_MODE, 3);
    /* Session-owned commands interleaved between them are answered in
     * arrival order, one response each. */
    handle_ping(7U, 4);
    handle_ping(8U, 5);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, cap.count, "HELLO_ACK + both PONGs, in order");
    expect_hello_ack(0, TEST_FW_MAJOR, 0U);
    expect_pong(1, 7U);
    expect_pong(2, 8U);
}

/* A successful HELLO frees the window slot (§2.2: HELLO_ACK frees
 * the window-1 slot). */
static void test_hello_frees_pending(void) {
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_SET_MODE, 2, NULL, 0),
                                  "command occupies the slot");
    expect_pending(ARLO_MSG_SET_MODE, 2);
    handle_hello(TEST_FW_MAJOR, 1U, 3);
    expect_no_pending();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "two HELLO_ACKs, nothing else");
}

/* RAW_MOTOR (0x34) is fire-and-forget: no ACK, no window or
 * pending interaction — it only feeds the RAW-watchdog liveness counter —
 * and it never disturbs the ordering of the commands around it. */
static void test_raw_motor_fire_and_forget(void) {
    uint8_t pwm[] = {0x01, 0x00, 0x00, 0x02}; /* valid 4-byte RAW_MOTOR body */
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_ACK_SCOPE_NEVER, arlo_session_ack_scope(ARLO_MSG_RAW_MOTOR),
                                  "RAW_MOTOR never ACKed");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_CMD_VEL, 7, NULL, 0),
                                  "command occupies the slot");
    expect_pending(ARLO_MSG_CMD_VEL, 7);
    for (unsigned i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            ARLO_SESSION_HANDLED,
            arlo_session_handle(&session, ARLO_MSG_RAW_MOTOR, (uint8_t)(8 + i), pwm, sizeof pwm),
            "RAW_MOTOR consumed fire-and-forget");
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, arlo_session_raw_motor_liveness(&session),
                                   "liveness counter");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "RAW_MOTOR produced no ACK");
    expect_pending(ARLO_MSG_CMD_VEL, 7); /* slot undisturbed */
    /* Ordering resumes untouched: the next command is answered normally. */
    handle_ping(9U, 20);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "HELLO_ACK then PONG");
    expect_pong(1, 9U);
}

/* The liveness counter starts at 0, is NOT fed by a pre-HELLO
 * RAW_MOTOR (the §2 gate still rejects it with NACK(NOT_READY) — the
 * fire-and-forget rule exempts ACK scope and the window, not the
 * handshake), and counts one per successfully decoded frame. */
static void test_raw_motor_liveness_counter(void) {
    uint8_t pwm[] = {0x00, 0x00, 0x00, 0x00};
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, arlo_session_raw_motor_liveness(&session), "starts at 0");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_RAW_MOTOR, 1, pwm, 4),
                                  "pre-HELLO RAW_MOTOR gated");
    expect_nack(0, ARLO_MSG_RAW_MOTOR, 1, ARLO_NACK_NOT_READY);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, arlo_session_raw_motor_liveness(&session),
                                   "rejected frame does not feed the counter");
    handle_hello(TEST_FW_MAJOR, 0U, 2);
    for (unsigned i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            ARLO_SESSION_HANDLED,
            arlo_session_handle(&session, ARLO_MSG_RAW_MOTOR, (uint8_t)(3 + i), pwm, 4),
            "accepted RAW_MOTOR");
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(5, arlo_session_raw_motor_liveness(&session),
                                   "one increment per successfully decoded frame");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "only the pre-HELLO NACK + HELLO_ACK");
}

/* Liveness contract (mirrors the modectl RAW watchdog): only a
 * successfully decoded RAW_MOTOR frame feeds the counter. A malformed
 * (undecodable) body is consumed silently — B2 forbids any reply — and
 * never feeds it. Out-of-range payloads are clamped by the motor path,
 * not the session: a decodable frame feeds even when out of range. */
static void test_raw_motor_liveness_decode_gated(void) {
    static const struct {
        const uint8_t *body;
        size_t len;
    } malformed[] = {
        {NULL, 0},                                    /* NULL body */
        {(const uint8_t *)"\x01", 1},                 /* truncated */
        {(const uint8_t *)"\x01\x00\x00", 3},         /* truncated */
        {(const uint8_t *)"\x01\x00\x00\x02\x00", 5}, /* too long */
    };
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    for (unsigned i = 0; i < sizeof malformed / sizeof malformed[0]; i++) {
        char where[48];
        snprintf(where, sizeof where, "malformed RAW_MOTOR %u consumed", i);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                      arlo_session_handle(&session, ARLO_MSG_RAW_MOTOR,
                                                          (uint8_t)(2 + i), malformed[i].body,
                                                          malformed[i].len),
                                      where);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "malformed RAW_MOTOR gets no reply");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, arlo_session_raw_motor_liveness(&session),
                                   "malformed frames do not feed the counter");
    /* A successfully decoded frame feeds. */
    arlo_raw_motor_fields_t f;
    uint8_t body[ARLO_RAW_MOTOR_BODY_BYTES];
    size_t n = 0;
    f.pwm_l_us = 1500;
    f.pwm_r_us = -1500;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_raw_motor_encode(&f, body, sizeof body, &n),
                                  "raw_motor_encode");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_RAW_MOTOR, 10, body, n),
                                  "valid RAW_MOTOR handled");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, arlo_session_raw_motor_liveness(&session),
                                   "valid frame feeds the counter");
    /* Out-of-range but decodable: the session gate is decode-only, the
     * clamp policy lives in the motor path, so this still feeds. */
    f.pwm_l_us = 600;
    f.pwm_r_us = -600;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_raw_motor_encode(&f, body, sizeof body, &n),
                                  "raw_motor_encode");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_RAW_MOTOR, 11, body, n),
                                  "out-of-range RAW_MOTOR handled");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, arlo_session_raw_motor_liveness(&session),
                                   "out-of-range decodable frame still feeds");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "still no reply to any RAW_MOTOR");
}

/* Never-ACKed classes produce no ACK and never touch the pending
 * slot (§3.4 classifier). Any real reply they get
 * (e.g. the FAULT frame answering FAULT_GET) is the dispatcher's job. */
static void test_never_acked_emit_nothing(void) {
    static const uint8_t never[] = {
        ARLO_MSG_HELLO_ACK, ARLO_MSG_PONG,         ARLO_MSG_ACK,      ARLO_MSG_NACK,
        ARLO_MSG_STATUS,    ARLO_MSG_ODOM,         ARLO_MSG_ENCODERS, ARLO_MSG_SAMPLE,
        ARLO_MSG_CAL_TABLE, ARLO_MSG_CFG_SNAPSHOT, ARLO_MSG_FAULT,    ARLO_MSG_FAULT_GET,
    };
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    for (unsigned i = 0; i < sizeof never; i++) {
        char where[48];
        snprintf(where, sizeof where, "id 0x%02X never-ACKed", never[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_ACK_SCOPE_NEVER, arlo_session_ack_scope(never[i]),
                                      where);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                      arlo_session_handle(&session, never[i], (uint8_t)i, NULL, 0),
                                      "dispatcher owns it");
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "no ACK or NACK for never-ACKed ids");
    expect_no_pending();
}

/* Every rejection path emits exactly one NACK with the correct
 * err_code and leaves the pending slot empty (a rejected command is not
 * in flight). */
static void test_nack_single_response_err_codes(void) {
    uint8_t short_hello[4] = {TEST_FW_MAJOR, 0, 'x', 'y'};
    /* NACK(BAD_PAYLOAD): malformed HELLO body. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED,
        arlo_session_handle(&session, ARLO_MSG_HELLO, 3, short_hello, sizeof short_hello),
        "handled");
    expect_nack(0, ARLO_MSG_HELLO, 3, ARLO_NACK_BAD_PAYLOAD);
    /* NACK(VERSION_MISMATCH): wrong major. */
    handle_hello((uint8_t)(TEST_FW_MAJOR + 1U), 0U, 4);
    expect_nack(1, ARLO_MSG_HELLO, 4, ARLO_NACK_VERSION_MISMATCH);
    /* NACK(UNKNOWN_MSG): unassigned id. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle(&session, 0x7FU, 5, NULL, 0), "handled");
    expect_nack(2, 0x7FU, 5, ARLO_NACK_UNKNOWN_MSG);
    /* NACK(NOT_READY): known command pre-HELLO. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_SET_MODE, 6, NULL, 0),
                                  "handled");
    expect_nack(3, ARLO_MSG_SET_MODE, 6, ARLO_NACK_NOT_READY);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(4, cap.count, "exactly one NACK per rejection");
    expect_no_pending();
}

/* ------------------------------------ §2.2 handover + BUSY cases --- */

/* §2.2: a repeated successful HELLO is a control handover —
 * ACK-then-act (HELLO_ACK emitted before the flush and force-IDLE hooks),
 * the window slot is freed, both hooks fire exactly once, and safety latch /
 * diagnostic-counter state survives untouched. */
static void test_handover_ack_then_act(void) {
    uint8_t pwm[4] = {0x01, 0x00, 0x00, 0x02};
    uint32_t live_before;
    arlo_session_set_handover_hooks(&session, stub_decoder_flush, NULL, stub_force_idle, NULL);
    seed_latches();
    handle_hello(TEST_FW_MAJOR, 0U, 1); /* first HELLO: establishes, no handover */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, stub_hooks.flush_calls, "first HELLO: no decoder flush");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, stub_hooks.force_idle_calls, "first HELLO: no force-IDLE");
    /* Leave a command in flight and some RAW traffic behind for the
     * handover to clean up / leave alone. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_SET_MODE, 2, NULL, 0),
                                  "command occupies the slot");
    expect_pending(ARLO_MSG_SET_MODE, 2);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_RAW_MOTOR, 3, pwm, 4),
                                  "RAW_MOTOR accepted");
    live_before = arlo_session_raw_motor_liveness(&session);
    evt_n = 0;
    memset(evt, 0, sizeof evt);
    handle_hello(TEST_FW_MAJOR, 1U, 4); /* repeated HELLO: handover */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "HELLO_ACK emitted");
    expect_hello_ack(1, TEST_FW_MAJOR, 1U);
    /* ACK-then-act: HELLO_ACK ('A') precedes the flush ('F') and the
     * force-IDLE ('I'), which fire in that order. */
    TEST_ASSERT_EQUAL_STRING_MESSAGE("AFI", evt, "ACK-then-act: HELLO_ACK, flush, force-IDLE");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_hooks.flush_calls, "decoder flush fired once");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_hooks.force_idle_calls, "force-IDLE fired once");
    expect_no_pending(); /* §2.2: HELLO_ACK frees the window slot */
    /* §2.2: latches and diagnostic counters are never cleared. */
    expect_latches_untouched("resync counter survives");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(live_before, arlo_session_raw_motor_liveness(&session),
                                   "diagnostic counters untouched by the handover");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "stays READY");
}

/* §2.2: a failed HELLO (major mismatch) is a complete no-op — only
 * the NACK, no HELLO_ACK, no hooks, the pending slot and all counters and
 * latches untouched, and control does not transfer. */
static void test_failed_hello_is_complete_noop(void) {
    uint32_t live_before;
    arlo_session_set_handover_hooks(&session, stub_decoder_flush, NULL, stub_force_idle, NULL);
    seed_latches();
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    handle_hello_from(7U, TEST_FW_MAJOR, 2U, 2); /* handover to client 7 */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(7U, arlo_session_controlling_client(&session),
                                   "client 7 controls");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_SET_MODE, 3, NULL, 0),
                                  "command occupies the slot");
    expect_pending(ARLO_MSG_SET_MODE, 3);
    live_before = arlo_session_raw_motor_liveness(&session);
    evt_n = 0;
    memset(evt, 0, sizeof evt);
    handle_hello((uint8_t)(TEST_FW_MAJOR + 1U), 9U, 4); /* major mismatch */
    expect_nack(2, ARLO_MSG_HELLO, 4, ARLO_NACK_VERSION_MISMATCH);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, cap.count, "only the NACK after the HELLO_ACKs");
    /* Event log holds only the NACK emission ('A'): no flush ('F') and no
     * force-IDLE ('I') — and the hook counts still show just the one
     * handover from client 7's HELLO above. */
    TEST_ASSERT_EQUAL_STRING_MESSAGE("A", evt, "failed HELLO fires no hooks");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_hooks.flush_calls, "no extra decoder flush");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_hooks.force_idle_calls, "no extra force-IDLE");
    expect_pending(ARLO_MSG_SET_MODE, 3); /* slot untouched: nothing changed */
    expect_latches_untouched("resync counter survives");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(live_before, arlo_session_raw_motor_liveness(&session),
                                   "diagnostic counters untouched");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(7U, arlo_session_controlling_client(&session),
                                   "control does not transfer on a failed HELLO");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, session.host_minor, "rejected HELLO not recorded");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "stays READY");
}

/* §2.2(c) conformance (§8 v0.4): live config is board state, not session
 * state. Drive a repeated HELLO (handover hooks armed) over a config store
 * whose values were applied as a dispatcher would after CFG_SET, and prove
 * every key — telem.* included — survives the handover unchanged. */
static void test_handover_leaves_live_config_untouched(void) {
    static const struct {
        uint16_t key;
        float value;
    } touched[] = {
        {0x0100U, 3.25f}, /* pid.kp_l */
        {0x0300U, 1.5f},  /* lim.v_max */
        {0x0500U, 3.0f},  /* telem.status_hz */
    };
    arlo_config_t cfg;
    float before[ARLO_CFG_KEY_COUNT];
    arlo_config_init(&cfg);
    for (size_t i = 0; i < sizeof touched / sizeof touched[0]; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_CFG_OK,
                                      arlo_config_set(&cfg, touched[i].key, touched[i].value),
                                      "apply live value");
    }
    for (size_t i = 0; i < (size_t)ARLO_CFG_KEY_COUNT; i++) {
        TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK,
                              arlo_config_get(&cfg, arlo_config_keys[i].key, &before[i]));
    }
    arlo_session_set_handover_hooks(&session, stub_decoder_flush, NULL, stub_force_idle, NULL);
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    handle_hello(TEST_FW_MAJOR, 1U, 2); /* repeated HELLO: handover */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, cap.count, "two HELLO_ACKs, nothing else");
    for (size_t i = 0; i < (size_t)ARLO_CFG_KEY_COUNT; i++) {
        char where[48];
        float now = -1.0f;
        snprintf(where, sizeof where, "key 0x%04X unchanged", arlo_config_keys[i].key);
        TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_get(&cfg, arlo_config_keys[i].key, &now));
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(before[i], now, where);
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_READY, session.state, "stays READY");
}

/* §2.2(d) conformance (§8 v0.4): a CFG_SAVE in flight when a repeated HELLO
 * arrives completes normally and its ACK precedes HELLO_ACK. The 'K' event
 * stands in for the dispatcher finishing the commit and emitting its ACK —
 * dispatcher replies never pass through the session sink — so the log must
 * read "KAFI": commit ACK first, then HELLO_ACK, flush, force-IDLE. That
 * the commit itself is never interrupted mid-write is proven in test_nvram.c
 * (T10-w re-entry during a commit completes with read-back verify). */
static void test_handover_queues_behind_inflight_cfg_save(void) {
    arlo_cfg_save_fields_t save;
    uint8_t body[ARLO_CFG_SAVE_BODY_BYTES];
    size_t n = 0;
    memset(&save, 0, sizeof save);
    save.magic = ARLO_CFG_SAVE_MAGIC;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_save_encode(&save, body, sizeof body, &n));
    arlo_session_set_handover_hooks(&session, stub_decoder_flush, NULL, stub_force_idle, NULL);
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_CFG_SAVE, 2, body, n),
                                  "CFG_SAVE handed to dispatcher");
    expect_pending(ARLO_MSG_CFG_SAVE, 2);
    evt_n = 0;
    memset(evt, 0, sizeof evt);
    memset(&cap, 0, sizeof cap);
    evt_push('K'); /* dispatcher: commit + read-back verify done, ACK emitted */
    handle_hello(TEST_FW_MAJOR, 1U, 3);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("KAFI", evt, "CFG_SAVE ACK precedes HELLO_ACK and the acts");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "only HELLO_ACK from the session");
    expect_hello_ack(0, TEST_FW_MAJOR, 1U);
    expect_no_pending();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_hooks.flush_calls, "decoder flush fired once");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_hooks.force_idle_calls, "force-IDLE fired once");
}

/* Once a client controls, commands from any other client are
 * NACK(BUSY) (err 7) — exactly one response, slot untouched — while the
 * pre-HELLO gate still precedes BUSY in UNSYNC, PING stays answered, a late
 * RAW_MOTOR is silently rejected, and unknown ids keep the §3.3 loud path. */
static void test_non_controlling_client_busy(void) {
    uint8_t pwm[4] = {0x00, 0x00, 0x00, 0x00};
    /* UNSYNC: the pre-HELLO gate precedes the BUSY rule — NOT_READY, not
     * BUSY, even though no client controls yet. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle_from(&session, 2U, ARLO_MSG_SET_MODE, 1, NULL, 0),
        "pre-HELLO gated");
    expect_nack(0, ARLO_MSG_SET_MODE, 1, ARLO_NACK_NOT_READY);
    /* Client 1 completes HELLO and becomes controlling. */
    handle_hello_from(1U, TEST_FW_MAJOR, 0U, 2);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, arlo_session_controlling_client(&session),
                                   "client 1 controls");
    /* A command from client 2 -> NACK(BUSY), not dispatched, slot free. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle_from(&session, 2U, ARLO_MSG_CMD_VEL, 3, NULL, 0),
        "BUSY handled");
    expect_nack(2, ARLO_MSG_CMD_VEL, 3, ARLO_NACK_BUSY);
    expect_no_pending();
    /* PING is link liveness, not control: still answered (§2). */
    handle_ping_from(2U, 55U, 4);
    expect_pong(3, 55U);
    /* A late RAW_MOTOR from a non-controlling client is rejected silently
     * (§2.2 late-RAW rejection: never ACK/NACK): no reply, no liveness. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle_from(&session, 2U, ARLO_MSG_RAW_MOTOR, 5, pwm, 4),
        "late RAW_MOTOR consumed silently");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(4U, cap.count, "no reply to the rejected RAW_MOTOR");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, arlo_session_raw_motor_liveness(&session),
                                   "rejected RAW_MOTOR does not feed liveness");
    /* An unknown id from a non-controlling client keeps the §3.3 loud
     * reject (it is not a command, so BUSY does not apply). */
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle_from(&session, 2U, 0x7FU, 6, NULL, 0),
                                  "unknown handled");
    expect_nack(4, 0x7FU, 6, ARLO_NACK_UNKNOWN_MSG);
    /* The controlling client's commands still pass through untouched. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_UNHANDLED,
        arlo_session_handle_from(&session, 1U, ARLO_MSG_SET_MODE, 7, NULL, 0),
        "controlling client unaffected");
    expect_pending(ARLO_MSG_SET_MODE, 7);
}

/* A non-controlling client re-HELLOs and takes control — the
 * handover effects fire, its commands are dispatched, and the previous
 * controller is now BUSY-gated. */
static void test_rehello_transfers_control(void) {
    arlo_session_set_handover_hooks(&session, stub_decoder_flush, NULL, stub_force_idle, NULL);
    seed_latches();
    handle_hello_from(1U, TEST_FW_MAJOR, 0U, 1); /* client 1 controls */
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle_from(&session, 2U, ARLO_MSG_CMD_VEL, 2, NULL, 0),
        "client 2 blocked");
    expect_nack(1, ARLO_MSG_CMD_VEL, 2, ARLO_NACK_BUSY);
    evt_n = 0;
    memset(evt, 0, sizeof evt);
    handle_hello_from(2U, TEST_FW_MAJOR, 0U, 3); /* client 2 takes control */
    expect_hello_ack(2, TEST_FW_MAJOR, 0U);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("AFI", evt, "transfer is a full §2.2 handover");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_hooks.flush_calls, "decoder flush fired");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, stub_hooks.force_idle_calls, "force-IDLE fired");
    expect_latches_untouched("resync counter survives the transfer");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, arlo_session_controlling_client(&session),
                                   "client 2 now controls");
    /* Client 2's commands are dispatched normally. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_UNHANDLED,
        arlo_session_handle_from(&session, 2U, ARLO_MSG_SET_MODE, 4, NULL, 0),
        "new controller dispatches");
    expect_pending(ARLO_MSG_SET_MODE, 4);
    /* The previous controller is now the non-controlling one: BUSY. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle_from(&session, 1U, ARLO_MSG_CMD_VEL, 5, NULL, 0),
        "old controller BUSY");
    expect_nack(3, ARLO_MSG_CMD_VEL, 5, ARLO_NACK_BUSY);
    expect_pending(ARLO_MSG_SET_MODE, 4); /* the reject did not disturb the slot */
}

/* Client-blind PING liveness (ADR-0041: PING is link liveness, not
 * control). A valid PING from a non-controlling client must take the
 * exact same session path as the controlling client's: HANDLED with a
 * single PONG, no BUSY NACK, no pending slot. That path is what the
 * dispatcher keys on: framing_frame_sink (app.c) forwards every
 * session-handled PING to arlo_modectl_command, which carries no client
 * identity at all — so any PONGed PING feeds the RAW watchdog no matter
 * which client sent it. The sim link is single-client (a newcomer is
 * refused before HELLO), so the second-client feed is pinned here, at
 * the session boundary the forwarding rule reads. */
static void test_ping_client_blind_watchdog_feed(void) {
    uint8_t pwm[4] = {0x2C, 0x01, 0x2C, 0x01};   /* RAW_MOTOR(+300, +300) */
    handle_hello_from(1U, TEST_FW_MAJOR, 0U, 1); /* client 1 controls */
    /* The controlling client's PING: one PONG, nothing else. */
    handle_ping_from(1U, 100U, 2);
    expect_pong(1, 100U);
    expect_no_pending();
    /* A second client's PING: the identical HANDLED + PONG path — the
     * liveness rule is client-blind (§2: PING is not control, so BUSY
     * never applies and the PONG the dispatcher's forwarding condition
     * fires on is emitted). */
    handle_ping_from(2U, 110U, 3);
    expect_pong(2, 110U);
    expect_no_pending();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, cap.count, "HELLO_ACK + two PONGs, nothing else");
    /* Contrast: RAW_MOTOR liveness IS control-gated — the same second
     * client's RAW_MOTOR is consumed silently and feeds nothing
     * (§2.2 late-RAW rejection). Client-blindness is PING-only. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED, arlo_session_handle_from(&session, 2U, ARLO_MSG_RAW_MOTOR, 4, pwm, 4),
        "non-controlling RAW_MOTOR consumed silently");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, cap.count, "no reply to the rejected RAW_MOTOR");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, arlo_session_raw_motor_liveness(&session),
                                   "rejected RAW_MOTOR does not feed liveness");
}

/* §3.4 ACK-scope classifier over every assigned §4 id, plus
 * unassigned ids reporting UNKNOWN (the §3.3 NACK path). */
typedef struct {
    uint8_t msg_id;
    arlo_ack_scope_t scope;
} ack_scope_case;

static const ack_scope_case ack_scope_table[] = {
    /* 0x0 System: ACKed except ACK/NACK/PONG/PING and the HELLO_ACK
     * reply; HELLO is discharged by HELLO_ACK (v0.9) -> SESSION. */
    {ARLO_MSG_HELLO, ARLO_ACK_SCOPE_SESSION},
    {ARLO_MSG_HELLO_ACK, ARLO_ACK_SCOPE_NEVER},
    {ARLO_MSG_PING, ARLO_ACK_SCOPE_NEVER},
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
    /* 0x3 Calibration: commands ACKed; CAL_TABLE reply and RAW_MOTOR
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
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_ACK_SCOPE_UNKNOWN, arlo_session_ack_scope(unassigned[i]),
                                      where);
    }
}

/* §3.4 scope-vs-behavior consistency (amendment v0.9): for every assigned
 * §4 id, the classifier verdict and the observed session behavior must
 * agree with the documented meaning of arlo_ack_scope_t — an ACKED id is
 * handed to the dispatcher and occupies the window slot with exactly
 * (msg_id, seq); the SESSION id (HELLO) is consumed by the session,
 * answered by exactly one HELLO_ACK, and leaves no pending slot (§2.2,
 * §3.1 carve-out); a NEVER id never leaves the pending slot occupied, and
 * PING's only reply is its PONG (§4). The existing exact-emission-count
 * tests remain the ACK-regression guard; this test pins the RULE per id so
 * a refactor cannot silently re-arm the classification/behavior split. */
static void test_ack_scope_behavior_consistency(void) {
    static const uint8_t assigned[] = {
        ARLO_MSG_HELLO,         ARLO_MSG_HELLO_ACK, ARLO_MSG_PING,
        ARLO_MSG_PONG,          ARLO_MSG_ACK,       ARLO_MSG_NACK,
        ARLO_MSG_RESET,         ARLO_MSG_NVM_ERASE, ARLO_MSG_CMD_VEL,
        ARLO_MSG_SET_MODE,      ARLO_MSG_ESTOP,     ARLO_MSG_ESTOP_CLEAR,
        ARLO_MSG_ODOM_CLEAR,    ARLO_MSG_ENC_CLEAR, ARLO_MSG_STATUS,
        ARLO_MSG_ODOM,          ARLO_MSG_ENCODERS,  ARLO_MSG_SAMPLE,
        ARLO_MSG_CAL_GET_TABLE, ARLO_MSG_CAL_TABLE, ARLO_MSG_CAL_WRITE_TABLE,
        ARLO_MSG_CAL_CLEAR,     ARLO_MSG_RAW_MOTOR, ARLO_MSG_CFG_GET,
        ARLO_MSG_CFG_SNAPSHOT,  ARLO_MSG_CFG_SET,   ARLO_MSG_CFG_SAVE,
        ARLO_MSG_CFG_LOAD,      ARLO_MSG_CFG_CLEAR, ARLO_MSG_FAULT,
        ARLO_MSG_FAULT_GET,
    };
    static const uint8_t raw_pwm[] = {0x01, 0x00, 0x00, 0x02}; /* valid body */
    handle_hello(TEST_FW_MAJOR, 0U, 1);
    for (unsigned i = 0; i < sizeof assigned; i++) {
        char where[48];
        const uint8_t id = assigned[i];
        const uint8_t seq = (uint8_t)(0x30U + i);
        const arlo_ack_scope_t scope = arlo_session_ack_scope(id);
        snprintf(where, sizeof where, "id 0x%02X behavior", id);
        /* Start every id from a known-empty slot: a repeated HELLO frees
         * any command in flight (§2.2). */
        handle_hello(TEST_FW_MAJOR, 0U, 0x0FU);
        expect_no_pending();
        switch (scope) {
        case ARLO_ACK_SCOPE_ACKED:
            /* Dispatcher owns it; the slot holds exactly this command. */
            TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_UNHANDLED,
                                          arlo_session_handle(&session, id, seq, NULL, 0), where);
            expect_pending(id, seq);
            break;
        case ARLO_ACK_SCOPE_SESSION: {
            /* HELLO: consumed, answered by exactly one HELLO_ACK, slot
             * stays free. */
            uint8_t body[ARLO_HELLO_BODY_BYTES];
            size_t n = hello_body(body, sizeof body, TEST_FW_MAJOR, 0U);
            const unsigned before = cap.count;
            TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                          arlo_session_handle(&session, id, seq, body, n), where);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(before + 1U, cap.count,
                                           "SESSION id emits exactly HELLO_ACK");
            expect_hello_ack(before, TEST_FW_MAJOR, 0U);
            expect_no_pending();
            break;
        }
        case ARLO_ACK_SCOPE_NEVER:
            if (id == ARLO_MSG_PING) {
                /* PING (v0.9): answered by PONG only, never by ACK. */
                const unsigned before = cap.count;
                handle_ping(0xA500U + i, seq);
                TEST_ASSERT_EQUAL_UINT_MESSAGE(before + 1U, cap.count,
                                               "PING emits exactly one PONG");
                expect_pong(before, 0xA500U + i);
            } else if (id == ARLO_MSG_RAW_MOTOR) {
                TEST_ASSERT_EQUAL_INT_MESSAGE(
                    ARLO_SESSION_HANDLED,
                    arlo_session_handle(&session, id, seq, raw_pwm, sizeof raw_pwm), where);
            } else {
                /* MCU->host response ids and the FAULT class fall through
                 * to the dispatcher with no reply of their own. */
                TEST_ASSERT_EQUAL_INT_MESSAGE(
                    ARLO_SESSION_UNHANDLED, arlo_session_handle(&session, id, seq, NULL, 0), where);
            }
            expect_no_pending();
            break;
        case ARLO_ACK_SCOPE_UNKNOWN:
            /* An assigned id classifying UNKNOWN is a
             * classification/behavior disagreement. */
            TEST_FAIL_MESSAGE(where);
            break;
        }
    }
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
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
    RUN_CASE(test_ack_scope_behavior_consistency);
    RUN_CASE(test_acked_pairing_session_owned);
    RUN_CASE(test_acked_pairing_dispatcher);
    RUN_CASE(test_back_to_back_in_order);
    RUN_CASE(test_hello_frees_pending);
    RUN_CASE(test_raw_motor_fire_and_forget);
    RUN_CASE(test_raw_motor_liveness_counter);
    RUN_CASE(test_raw_motor_liveness_decode_gated);
    RUN_CASE(test_never_acked_emit_nothing);
    RUN_CASE(test_nack_single_response_err_codes);
    RUN_CASE(test_handover_ack_then_act);
    RUN_CASE(test_failed_hello_is_complete_noop);
    RUN_CASE(test_handover_leaves_live_config_untouched);
    RUN_CASE(test_handover_queues_behind_inflight_cfg_save);
    RUN_CASE(test_non_controlling_client_busy);
    RUN_CASE(test_rehello_transfers_control);
    RUN_CASE(test_ping_client_blind_watchdog_feed);
    RUN_CASE(test_end_to_end_via_framing);
    return (int)UNITY_END();
}
