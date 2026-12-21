/* test_modectl.c — Unity suite for the core mode FSM module (bead
 * workspace-x85.4.1, protocol §5.2/§5.3, safety-v0 §3/§8).
 *
 * Covers the full §5.2 transition matrix (IDLE->PID, IDLE->RAW,
 * PID/RAW->IDLE, idempotent same-mode SET_MODE, the rejected direct
 * PID<->RAW swap, malformed/unknown mode values -> BAD_PAYLOAD), the
 * WRONG_MODE gating of control messages in IDLE (CMD_VEL, ODOM_CLEAR,
 * ENC_CLEAR) and of CMD_VEL in RAW, each latch blocking PID and RAW
 * entry with its own NACK code (ESTOP_ACTIVE 4 / NVM_ERROR 6 / FW_FAULT
 * 11) plus the blocking precedence, ESTOP accepted from every state
 * (relay cut + PWM center + latch, active modes drops to IDLE), the
 * IDLE-latch case (ESTOP in IDLE latches and blocks the next entry),
 * ESTOP_CLEAR magic accept/reject (wrong magic and wrong length keep the
 * latch), ACK-then-act ordering against the mode hooks, the NOT_CONTROL
 * classification of System/Config/Calibration ids, force-IDLE semantics,
 * the tick(now_ms) entry point, and null-argument safety.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arlobot_codec.h"
#include "modectl.h"
#include "unity.h"

static arlo_modectl_t mc;

/* Frames emitted by the modectl sink, in order, as full wire frames. */
#define CAP_MAX 8U
#define CAP_WIRE_MAX (ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U)
typedef struct {
    unsigned count;
    size_t len[CAP_MAX];
    uint8_t wire[CAP_MAX][CAP_WIRE_MAX];
} capture;

static capture cap;

/* Event log proving ACK-then-act order and hook firing: 'A' = frame
 * emitted (sink), 'P'/'R' = entry hook for PID/RAW, 'x' = exit hook. */
static char evt[32];
static unsigned evt_n;

static void evt_push(char c) {
    if (evt_n + 1U < sizeof evt) {
        evt[evt_n++] = c;
        evt[evt_n] = '\0';
    }
}

static void sink(void *user, const uint8_t *frame, size_t frame_len) {
    capture *c = (capture *)user;
    evt_push('A');
    if (c->count < CAP_MAX && frame_len <= CAP_WIRE_MAX) {
        unsigned i = c->count;
        c->len[i] = frame_len;
        memcpy(c->wire[i], frame, frame_len);
    }
    c->count++;
}

static void hook_entry(void *user, uint8_t mode) {
    (void)user;
    evt_push(mode == ARLO_MODE_PID ? 'P' : (mode == ARLO_MODE_RAW ? 'R' : 'i'));
}

static void hook_exit(void *user, uint8_t mode) {
    (void)user;
    (void)mode;
    evt_push('x');
}

void setUp(void) {
    memset(&cap, 0, sizeof cap);
    memset(evt, 0, sizeof evt);
    evt_n = 0;
    arlo_modectl_init(&mc, sink, &cap);
}

void tearDown(void) {}

/* ---- helpers ------------------------------------------------------------- */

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
    /* Emitted MCU frames carry envelope seq 0 (modectl.h). */
    snprintf(where, sizeof where, "frame %u seq", i);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, seq, where);
    if (body_len_out != NULL) {
        *body_len_out = blen;
    }
}

static void expect_ack(unsigned i, uint8_t ref_id, uint8_t ref_seq) {
    uint8_t body[ARLO_FRAME_MAX_BODY_BYTES];
    arlo_ack_fields_t a;
    size_t blen = 0;
    expect_msg(i, ARLO_MSG_ACK, body, sizeof body, &blen);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_ACK_BODY_BYTES, (unsigned)blen, "ACK body length");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_ack_decode(body, blen, &a), "ack_decode");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ref_id, a.ref_id, "ACK ref_id");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ref_seq, a.ref_seq, "ACK ref_seq");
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

/* Exactly one response was emitted for the last command. */
static void expect_single(const char *what) {
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, what);
}

static void expect_idle_outputs(const char *where) {
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_IDLE, mc.mode, where);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.relay_on, "relay off in IDLE");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "PWM centered in IDLE");
}

/* Send SET_MODE(mode) with seq and return the module result. */
static arlo_modectl_result_t send_set_mode(uint8_t mode, uint8_t seq) {
    arlo_set_mode_fields_t f;
    uint8_t body[ARLO_SET_MODE_BODY_BYTES];
    size_t n = 0;
    f.mode = mode;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_set_mode_encode(&f, body, sizeof body, &n),
                                  "set_mode_encode");
    return arlo_modectl_command(&mc, ARLO_MSG_SET_MODE, seq, body, n);
}

/* Send SET_MODE with a raw (possibly malformed) body. */
static arlo_modectl_result_t send_set_mode_raw(const uint8_t *body, size_t len, uint8_t seq) {
    return arlo_modectl_command(&mc, ARLO_MSG_SET_MODE, seq, body, len);
}

static arlo_modectl_result_t send_estop(uint8_t seq) {
    return arlo_modectl_command(&mc, ARLO_MSG_ESTOP, seq, NULL, 0);
}

static arlo_modectl_result_t send_estop_clear(uint32_t magic, uint8_t seq) {
    arlo_estop_clear_fields_t f;
    uint8_t body[ARLO_ESTOP_CLEAR_BODY_BYTES];
    size_t n = 0;
    f.magic = magic;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_estop_clear_encode(&f, body, sizeof body, &n),
                                  "estop_clear_encode");
    return arlo_modectl_command(&mc, ARLO_MSG_ESTOP_CLEAR, seq, body, n);
}

static arlo_modectl_result_t send_cmd_vel(float v, float w, uint8_t seq) {
    arlo_cmd_vel_fields_t f;
    uint8_t body[ARLO_CMD_VEL_BODY_BYTES];
    size_t n = 0;
    f.v_m_s = v;
    f.w_rad_s = w;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_cmd_vel_encode(&f, body, sizeof body, &n),
                                  "cmd_vel_encode");
    return arlo_modectl_command(&mc, ARLO_MSG_CMD_VEL, seq, body, n);
}

/* Enter an active mode through the protocol path (asserts the entry ACK). */
static void enter_mode(uint8_t mode) {
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(mode, 10), "SET_MODE");
    expect_ack(0, ARLO_MSG_SET_MODE, 10);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(mode, mc.mode, "mode entered");
}

/* Put the FSM into PID or RAW (via SET_MODE) for ESTOP-from-mode cases. */
static void latch_estop_via_command(void) {
    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_estop(20), "ESTOP");
    expect_ack(0, ARLO_MSG_ESTOP, 20);
}

/* ---- tests --------------------------------------------------------------- */

static void test_init_state(void) {
    /* IDLE-safe boot state (safety-v0 §3): IDLE, relay off, PWM centered,
     * no latches. */
    expect_idle_outputs("init");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.estop_latched, "no estop latch at init");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.nvm_error, "no nvm_error at init");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.fw_fault, "no fw_fault at init");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "init emits nothing");
}

static void test_idle_to_pid(void) {
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_PID, 1),
                                  "SET_MODE(PID)");
    expect_single("one response");
    expect_ack(0, ARLO_MSG_SET_MODE, 1);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "mode PID");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.relay_on, "relay closes on entry");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "PWM centered at entry (settle hold)");
    /* ACK-then-act: the ACK precedes the entry hook. */
    TEST_ASSERT_EQUAL_STRING_MESSAGE("AP", evt, "ACK emitted before the entry hook");
}

static void test_idle_to_raw(void) {
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_RAW, 2),
                                  "SET_MODE(RAW)");
    expect_single("one response");
    expect_ack(0, ARLO_MSG_SET_MODE, 2);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "mode RAW");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.relay_on, "relay closes on entry");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "PWM centered at entry");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("AR", evt, "ACK emitted before the entry hook");
}

static void test_active_to_idle(void) {
    const uint8_t active[2] = {ARLO_MODE_PID, ARLO_MODE_RAW};
    unsigned k;
    for (k = 0; k < 2U; k++) {
        setUp();
        arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
        enter_mode(active[k]);
        memset(&cap, 0, sizeof cap);
        evt_n = 0;
        evt[0] = '\0';
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_IDLE, 3),
                                      "SET_MODE(IDLE)");
        expect_single("one response");
        expect_ack(0, ARLO_MSG_SET_MODE, 3);
        expect_idle_outputs("back in IDLE");
        TEST_ASSERT_EQUAL_STRING_MESSAGE("Ax", evt, "ACK emitted before the exit hook");
    }
}

static void test_set_mode_same_noop(void) {
    /* SET_MODE to the current mode is an idempotent ACK: no hooks, no
     * relay change, no latch check. */
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_IDLE, 1),
                                  "SET_MODE(IDLE) in IDLE");
    expect_ack(0, ARLO_MSG_SET_MODE, 1);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "no extra frames");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("A", evt, "no hooks fire");

    enter_mode(ARLO_MODE_PID);
    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
    /* A latch set while in PID does not affect a same-mode re-request:
     * no entry occurs. */
    arlo_modectl_set_estop_latched(&mc, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_PID, 2),
                                  "SET_MODE(PID) in PID");
    expect_ack(0, ARLO_MSG_SET_MODE, 2);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "still PID");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.relay_on, "relay untouched");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("A", evt, "no hooks fire");
}

static void test_active_swap_rejected(void) {
    /* Direct PID <-> RAW is not a §5.2 diagram transition: WRONG_MODE,
     * state untouched, and it must route through IDLE. */
    setUp();
    enter_mode(ARLO_MODE_PID);
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_set_mode(ARLO_MODE_RAW, 4),
                                  "PID -> RAW rejected");
    expect_single("one response");
    expect_nack(0, ARLO_MSG_SET_MODE, 4, ARLO_NACK_WRONG_MODE);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "still PID");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.relay_on, "relay stays on");

    setUp();
    enter_mode(ARLO_MODE_RAW);
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_set_mode(ARLO_MODE_PID, 5),
                                  "RAW -> PID rejected");
    expect_nack(0, ARLO_MSG_SET_MODE, 5, ARLO_NACK_WRONG_MODE);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "still RAW");
}

static void test_set_mode_bad_payload(void) {
    /* Unknown mode values and malformed bodies: NACK(BAD_PAYLOAD), no
     * state change. */
    const uint8_t bad_modes[] = {3, 4, 255};
    unsigned i;
    for (i = 0; i < sizeof bad_modes; i++) {
        setUp();
        memset(&cap, 0, sizeof cap);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_set_mode(bad_modes[i], 7),
                                      "bad mode value");
        expect_single("one response");
        expect_nack(0, ARLO_MSG_SET_MODE, 7, ARLO_NACK_BAD_PAYLOAD);
        expect_idle_outputs("stays IDLE");
    }
    /* Wrong body lengths: 0 and 2 bytes. */
    {
        const uint8_t two[2] = {1, 0};
        setUp();
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_set_mode_raw(NULL, 0, 8),
                                      "empty SET_MODE body");
        expect_nack(0, ARLO_MSG_SET_MODE, 8, ARLO_NACK_BAD_PAYLOAD);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_set_mode_raw(two, 2, 9),
                                      "over-long SET_MODE body");
        expect_nack(1, ARLO_MSG_SET_MODE, 9, ARLO_NACK_BAD_PAYLOAD);
        expect_idle_outputs("stays IDLE");
    }
}

static void test_control_in_idle_wrong_mode(void) {
    /* Control-class messages other than SET_MODE/ESTOP/ESTOP_CLEAR are
     * NACK(WRONG_MODE) in IDLE (§5.2), each with exactly one response. */
    arlo_modectl_result_t r;
    memset(&cap, 0, sizeof cap);
    r = send_cmd_vel(0.5f, 0.1f, 11);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, r, "CMD_VEL in IDLE");
    expect_nack(0, ARLO_MSG_CMD_VEL, 11, ARLO_NACK_WRONG_MODE);

    memset(&cap, 0, sizeof cap);
    r = arlo_modectl_command(&mc, ARLO_MSG_ODOM_CLEAR, 12, NULL, 0);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, r, "ODOM_CLEAR in IDLE");
    expect_nack(0, ARLO_MSG_ODOM_CLEAR, 12, ARLO_NACK_WRONG_MODE);

    memset(&cap, 0, sizeof cap);
    r = arlo_modectl_command(&mc, ARLO_MSG_ENC_CLEAR, 13, NULL, 0);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, r, "ENC_CLEAR in IDLE");
    expect_nack(0, ARLO_MSG_ENC_CLEAR, 13, ARLO_NACK_WRONG_MODE);

    expect_idle_outputs("IDLE untouched");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.estop_latched, "no latch side effects");
}

static void test_latch_blocks_entry(void) {
    /* Each latch blocks PID and RAW entry with its own NACK code
     * (§5.2): ESTOP_ACTIVE 4, NVM_ERROR 6, FW_FAULT 11. Clearing the
     * latch unblocks entry. */
    struct {
        void (*set)(arlo_modectl_t *, unsigned);
        uint8_t err;
        const char *name;
    } latches[3];
    unsigned li, mi;
    const uint8_t targets[2] = {ARLO_MODE_PID, ARLO_MODE_RAW};
    const uint8_t errs[3] = {ARLO_NACK_ESTOP_ACTIVE, ARLO_NACK_NVM_ERROR, ARLO_NACK_FW_FAULT};
    latches[0].set = arlo_modectl_set_estop_latched;
    latches[0].name = "estop_latched";
    latches[1].set = arlo_modectl_set_nvm_error;
    latches[1].name = "nvm_error";
    latches[2].set = arlo_modectl_set_fw_fault;
    latches[2].name = "fw_fault";
    for (li = 0; li < 3U; li++) {
        for (mi = 0; mi < 2U; mi++) {
            char where[64];
            setUp();
            latches[li].set(&mc, 1);
            memset(&cap, 0, sizeof cap);
            TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_set_mode(targets[mi], 30),
                                          "latched entry rejected");
            expect_single("one response");
            expect_nack(0, ARLO_MSG_SET_MODE, 30, errs[li]);
            expect_idle_outputs("stays IDLE");
            snprintf(where, sizeof where, "%s stays latched", latches[li].name);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.estop_latched * (li == 0) +
                                               mc.nvm_error * (li == 1) + mc.fw_fault * (li == 2),
                                           where);
            /* Clearing the latch unblocks entry again. */
            latches[li].set(&mc, 0);
            memset(&cap, 0, sizeof cap);
            TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(targets[mi], 31),
                                          "entry after clear");
            expect_ack(0, ARLO_MSG_SET_MODE, 31);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(targets[mi], mc.mode, "mode entered");
        }
    }
}

static void test_latch_priority(void) {
    /* Several latches at once: the §5.2 enumeration order decides —
     * ESTOP_ACTIVE > NVM_ERROR > FW_FAULT. */
    arlo_modectl_set_fw_fault(&mc, 1);
    arlo_modectl_set_nvm_error(&mc, 1);
    send_set_mode(ARLO_MODE_PID, 40);
    expect_nack(0, ARLO_MSG_SET_MODE, 40, ARLO_NACK_NVM_ERROR);

    memset(&cap, 0, sizeof cap);
    arlo_modectl_set_estop_latched(&mc, 1);
    send_set_mode(ARLO_MODE_RAW, 41);
    expect_nack(0, ARLO_MSG_SET_MODE, 41, ARLO_NACK_ESTOP_ACTIVE);

    /* ESTOP_CLEAR releases only the estop latch: NVM_ERROR still blocks. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED,
                                  send_estop_clear(ARLO_ESTOP_CLEAR_MAGIC, 42), "clear");
    expect_ack(0, ARLO_MSG_ESTOP_CLEAR, 42);
    memset(&cap, 0, sizeof cap);
    send_set_mode(ARLO_MODE_PID, 43);
    expect_nack(0, ARLO_MSG_SET_MODE, 43, ARLO_NACK_NVM_ERROR);
}

static void test_estop_from_active_modes(void) {
    /* ESTOP in PID and in RAW: ACK, latch, relay cut, PWM center, drop
     * to IDLE (§5.2, safety-v0 §8). */
    const uint8_t active[2] = {ARLO_MODE_PID, ARLO_MODE_RAW};
    unsigned k;
    for (k = 0; k < 2U; k++) {
        setUp();
        arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
        enter_mode(active[k]);
        latch_estop_via_command();
        expect_single("one response");
        expect_idle_outputs("ESTOP drops to IDLE");
        TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.estop_latched, "ESTOP latches");
        TEST_ASSERT_EQUAL_STRING_MESSAGE("Ax", evt, "ACK before the exit hook");
        /* The latch blocks re-entry until the magic clear. */
        memset(&cap, 0, sizeof cap);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_set_mode(active[k], 50),
                                      "re-entry blocked");
        expect_nack(0, ARLO_MSG_SET_MODE, 50, ARLO_NACK_ESTOP_ACTIVE);
    }
}

static void test_estop_in_idle_latches(void) {
    /* §5.2 v0.2 / safety-v0 §8: ESTOP is accepted in IDLE too and still
     * latches — it blocks the next surprise mode entry. */
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_estop(60), "ESTOP in IDLE");
    expect_single("one response");
    expect_ack(0, ARLO_MSG_ESTOP, 60);
    expect_idle_outputs("stays IDLE");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.estop_latched, "IDLE ESTOP latches");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("A", evt, "no hooks fire from IDLE");

    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_set_mode(ARLO_MODE_PID, 61),
                                  "surprise entry blocked");
    expect_nack(0, ARLO_MSG_SET_MODE, 61, ARLO_NACK_ESTOP_ACTIVE);

    /* ESTOP again while already latched: still ACKed, still latched. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_estop(62), "repeat ESTOP");
    expect_ack(0, ARLO_MSG_ESTOP, 62);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.estop_latched, "still latched");
}

static void test_estop_bad_payload(void) {
    /* ESTOP has an empty body (§4): a non-empty body is BAD_PAYLOAD and
     * must NOT latch. */
    const uint8_t junk[2] = {0x01, 0x02};
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED,
                                  arlo_modectl_command(&mc, ARLO_MSG_ESTOP, 70, junk, 2),
                                  "ESTOP with body");
    expect_single("one response");
    expect_nack(0, ARLO_MSG_ESTOP, 70, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.estop_latched, "no latch on reject");
    expect_idle_outputs("state untouched");
}

static void test_estop_clear_magic(void) {
    /* ESTOP_CLEAR accepts only the §4 magic 0x53544F50 ("STOP"); wrong
     * magic or wrong length is BAD_PAYLOAD and keeps the latch. */
    const uint32_t wrong_magics[] = {0x00000000U, 0x53544F51U, 0xDEADBEEFU, 0x504F5453U};
    unsigned i;
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0x53544F50U, ARLO_ESTOP_CLEAR_MAGIC,
                                   "codec magic matches §4");
    latch_estop_via_command();
    for (i = 0; i < 4U; i++) {
        memset(&cap, 0, sizeof cap);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_estop_clear(wrong_magics[i], 80),
                                      "wrong magic rejected");
        expect_single("one response");
        expect_nack(0, ARLO_MSG_ESTOP_CLEAR, 80, ARLO_NACK_BAD_PAYLOAD);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.estop_latched, "latch survives wrong magic");
    }
    /* Wrong body length. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED,
                                  arlo_modectl_command(&mc, ARLO_MSG_ESTOP_CLEAR, 81, NULL, 0),
                                  "empty body rejected");
    expect_nack(0, ARLO_MSG_ESTOP_CLEAR, 81, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.estop_latched, "latch survives");

    /* Correct magic releases the latch and unblocks entry. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED,
                                  send_estop_clear(ARLO_ESTOP_CLEAR_MAGIC, 82), "magic accepted");
    expect_single("one response");
    expect_ack(0, ARLO_MSG_ESTOP_CLEAR, 82);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.estop_latched, "latch released");
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_PID, 83),
                                  "entry unblocked");
    expect_ack(0, ARLO_MSG_SET_MODE, 83);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "PID entered after clear");
}

static void test_estop_clear_in_active_mode(void) {
    /* ESTOP_CLEAR is accepted in every mode and touches only the latch:
     * it never changes the mode or the relay (safety-v0 §8: release does
     * not imply intent to move). */
    enter_mode(ARLO_MODE_PID);
    /* Simulate the latched state while driving (setter stands in for the
     * real source until the wiring beads). */
    arlo_modectl_set_estop_latched(&mc, 1);
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED,
                                  send_estop_clear(ARLO_ESTOP_CLEAR_MAGIC, 90), "clear in PID");
    expect_single("one response");
    expect_ack(0, ARLO_MSG_ESTOP_CLEAR, 90);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.estop_latched, "latch released");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "mode unchanged");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.relay_on, "relay unchanged");

    /* Clearing when not latched is an idempotent ACK no-op. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED,
                                  send_estop_clear(ARLO_ESTOP_CLEAR_MAGIC, 91), "redundant clear");
    expect_ack(0, ARLO_MSG_ESTOP_CLEAR, 91);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "no extra frames");
}

static void test_cmd_vel_gating(void) {
    /* CMD_VEL is PID-only (§4): accepted in PID (ACK, dispatcher applies
     * the setpoint), WRONG_MODE in IDLE and RAW; malformed body in PID
     * is BAD_PAYLOAD. */
    arlo_modectl_result_t r;
    r = send_cmd_vel(0.5f, 0.1f, 100);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, r, "IDLE: WRONG_MODE");
    expect_nack(0, ARLO_MSG_CMD_VEL, 100, ARLO_NACK_WRONG_MODE);

    enter_mode(ARLO_MODE_PID);
    memset(&cap, 0, sizeof cap);
    r = send_cmd_vel(0.5f, -0.1f, 101);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_ACCEPTED, r, "PID: accepted");
    expect_single("one response");
    expect_ack(0, ARLO_MSG_CMD_VEL, 101);

    /* Malformed body in PID: BAD_PAYLOAD (E3c adds the NaN/inf guard). */
    memset(&cap, 0, sizeof cap);
    r = arlo_modectl_command(&mc, ARLO_MSG_CMD_VEL, 102, NULL, 0);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, r, "short body");
    expect_nack(0, ARLO_MSG_CMD_VEL, 102, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "still PID");

    setUp();
    enter_mode(ARLO_MODE_RAW);
    memset(&cap, 0, sizeof cap);
    r = send_cmd_vel(0.5f, 0.1f, 103);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, r, "RAW: WRONG_MODE");
    expect_nack(0, ARLO_MSG_CMD_VEL, 103, ARLO_NACK_WRONG_MODE);
}

static void test_odom_enc_clear_in_active(void) {
    /* ODOM_CLEAR/ENC_CLEAR pass the mode gate in the active modes and
     * report ACCEPTED (the odom/encoder paths own the effect). */
    const uint8_t active[2] = {ARLO_MODE_PID, ARLO_MODE_RAW};
    const uint8_t ids[2] = {ARLO_MSG_ODOM_CLEAR, ARLO_MSG_ENC_CLEAR};
    unsigned k, j;
    for (k = 0; k < 2U; k++) {
        for (j = 0; j < 2U; j++) {
            setUp();
            enter_mode(active[k]);
            memset(&cap, 0, sizeof cap);
            TEST_ASSERT_EQUAL_INT_MESSAGE(
                ARLO_MODECTL_ACCEPTED, arlo_modectl_command(&mc, ids[j], 110, NULL, 0),
                "clear accepted");
            expect_single("one response");
            expect_ack(0, ids[j], 110);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(active[k], mc.mode, "mode unchanged");
        }
    }
}

static void test_not_control_classes(void) {
    /* System/Config/Calibration ids are NOT_CONTROL in every mode:
     * modectl emits nothing and changes nothing (IDLE accepts
     * System/Config per §5.2; RAW_MOTOR is the session's, B2). */
    const uint8_t ids[] = {ARLO_MSG_HELLO,  ARLO_MSG_PING,      ARLO_MSG_RESET,
                           ARLO_MSG_CFG_GET, ARLO_MSG_CFG_SET,  ARLO_MSG_CFG_SAVE,
                           ARLO_MSG_CAL_GET_TABLE, ARLO_MSG_RAW_MOTOR, ARLO_MSG_FAULT_GET};
    unsigned i;
    for (i = 0; i < sizeof ids; i++) {
        memset(&cap, 0, sizeof cap);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL,
                                      arlo_modectl_command(&mc, ids[i], 120, NULL, 0),
                                      "not control-class");
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "emits nothing");
        expect_idle_outputs("state untouched");
    }
    /* Same verdict from an active mode. */
    enter_mode(ARLO_MODE_PID);
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL,
                                  arlo_modectl_command(&mc, ARLO_MSG_CFG_SET, 121, NULL, 0),
                                  "config in PID");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "emits nothing");
}

static void test_force_idle(void) {
    /* §2.2 handover contract: applies only from PID/RAW, emits nothing,
     * never touches latches. */
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    arlo_modectl_force_idle(&mc);
    expect_idle_outputs("IDLE no-op");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "emits nothing");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", evt, "no hooks from IDLE");

    enter_mode(ARLO_MODE_RAW);
    arlo_modectl_set_estop_latched(&mc, 1);
    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
    arlo_modectl_force_idle(&mc);
    expect_idle_outputs("forced to IDLE");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "emits nothing");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("x", evt, "exit hook fired");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.estop_latched, "latches untouched");
}

static void test_tick_records_clock(void) {
    /* tick(now_ms) is the E3b/E3c watchdog/timeout entry point; this
     * bead records the clock and changes nothing else. */
    enter_mode(ARLO_MODE_PID);
    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
    arlo_modectl_tick(&mc, 12345U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(12345U, mc.last_tick_ms, "clock recorded");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "mode unchanged");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "emits nothing");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", evt, "no hooks");
    /* Wrap-safe storage: a wrapped value is simply stored. */
    arlo_modectl_tick(&mc, 7U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(7U, mc.last_tick_ms, "wrapped clock stored");
}

static void test_null_safety(void) {
    /* Null arguments are safe no-ops. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL,
                                  arlo_modectl_command(NULL, ARLO_MSG_SET_MODE, 0, NULL, 0),
                                  "null module");
    arlo_modectl_init(NULL, NULL, NULL);
    arlo_modectl_set_mode_hooks(NULL, NULL, NULL, NULL, NULL);
    arlo_modectl_set_estop_latched(NULL, 1);
    arlo_modectl_set_nvm_error(NULL, 1);
    arlo_modectl_set_fw_fault(NULL, 1);
    arlo_modectl_force_idle(NULL);
    arlo_modectl_tick(NULL, 1U);
    /* A NULL sink runs modectl as a pure state machine. */
    arlo_modectl_init(&mc, NULL, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_PID, 5),
                                  "works without a sink");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "state still advances");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "nothing captured");
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    UNITY_BEGIN();
    RUN_CASE(test_init_state);
    RUN_CASE(test_idle_to_pid);
    RUN_CASE(test_idle_to_raw);
    RUN_CASE(test_active_to_idle);
    RUN_CASE(test_set_mode_same_noop);
    RUN_CASE(test_active_swap_rejected);
    RUN_CASE(test_set_mode_bad_payload);
    RUN_CASE(test_control_in_idle_wrong_mode);
    RUN_CASE(test_latch_blocks_entry);
    RUN_CASE(test_latch_priority);
    RUN_CASE(test_estop_from_active_modes);
    RUN_CASE(test_estop_in_idle_latches);
    RUN_CASE(test_estop_bad_payload);
    RUN_CASE(test_estop_clear_magic);
    RUN_CASE(test_estop_clear_in_active_mode);
    RUN_CASE(test_cmd_vel_gating);
    RUN_CASE(test_odom_enc_clear_in_active);
    RUN_CASE(test_not_control_classes);
    RUN_CASE(test_force_idle);
    RUN_CASE(test_tick_records_clock);
    RUN_CASE(test_null_safety);
    return (int)UNITY_END();
}
