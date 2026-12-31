/* test_modectl.c — Unity suite for the core mode FSM module (protocol
 * §5.2/§5.3, safety-v0 §3/§8).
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
 *
 * The RAW two-step arm + watchdog +
 * settle-hold cases encode the sim cases (safety-v0 §9):
 * arm-then-energize, watchdog expiry at the 200 ms boundary (exactly-once
 * IDLE transition), liveness refresh by RAW_MOTOR/PING, post-expiry
 * RAW_MOTOR rejection + RAW re-entry, the malformed-PING case (a garbage
 * body does not feed the watchdog), and the 500 ms settle hold that
 * blocks then releases off-center PWM, and the RAW PWM clamp (CLAMP
 * policy: out-of-range offsets saturate to ±ARLO_RAW_PWM_MAX_US at
 * ingest, and a clamped frame still energizes and refreshes the
 * watchdog). Sim-level execution of these cases
 * is deferred to the Z1 slice gate. The clamp suite additionally pins
 * the boundary matrix (±500 inclusive, ±501, the int16 extremes
 * +32767/-32768), mixed in/out-of-range channels, clamping on both the
 * immediate-apply and the settle-held pending path (a malformed frame
 * leaves a clamped pending request untouched), persistence of clamped
 * behavior + watchdog liveness when an out-of-range frame lands over an
 * applied output or a pending request, and the armed -> energized
 * transition driven by a clamped-nonzero garbage frame.
 *
 * The PID CMD_VEL 2 s timeout +
 * ramp-to-zero stub cases encode the sim case (§3.2 PID timeout row,
 * §5.2 PID bullet): expiry at the 2000 ms boundary ramps through the
 * injectable limiter stub and auto-exits to IDLE exactly once, CMD_VEL
 * refreshes the timer, no timeout runs in IDLE/RAW or before the first
 * CMD_VEL, a CMD_VEL during the ramp cancels and re-arms, and the
 * no-callback default exits on the spot.
 *
 * The CMD_VEL non-finite guard cases (safety-v0 §7 Amendment C22,
 * protocol Amendment v0.8) pin the adjudicated precedence: raw-bit
 * NaN/±inf bodies — sNaN 0x7FC00001, QNaN 0x7FC00000, +inf 0x7F800000,
 * -inf 0xFF800000, built as explicit little-endian wire bytes and never
 * through a C float — are NACK(BAD_PAYLOAD) with reject_reason NONFINITE
 * in EVERY mode (finiteness precedes the mode gate), while an
 * undecodable body keeps WRONG_MODE outside PID and BAD_PAYLOAD with
 * reject_reason NOT NONFINITE inside PID. Finite edge values
 * (±FLT_MAX, denormals, ±0) stay accepted. Rejected frames never touch
 * the timeout bookkeeping: the ramp starts on the ORIGINAL 2 s deadline
 * despite rejects during the held-open ramp (stub reports not-complete),
 * the NULL-callback companion drops straight to IDLE on that same
 * original deadline, and a flood of rejects across the window neither
 * refreshes nor cancels the timeout (S11).
 *
 * The DbC invariant cases (DBC_INVARIANT, "modectl" labels 100..103)
 * pin the state checks that run at every exit of command/tick/force_idle:
 * one violation case per invariant (mode range, relay-vs-mode, IDLE PWM
 * center, settle-hold zero PWM) driven through the shared
 * dbc_test_handler arm/expect API on directly corrupted state, plus a
 * clean run proving no legal transition — including ESTOP in IDLE and
 * the latch setters that do not force IDLE — trips any check.
 *
 * Spec scenario IDs: S1, S2, S11, S12, S13
 * Plan/decision IDs: B2
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arlobot_codec.h"
#include "dbc_test_handler.h"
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

/* Appends an event char to the evt log above (dropped once full). */
static void evt_push(char c) {
    if (evt_n + 1U < sizeof evt) {
        evt[evt_n++] = c;
        evt[evt_n] = '\0';
    }
}

/* Modectl emit sink: stores each emitted frame's full wire bytes in
 * arrival order (count keeps growing past CAP_MAX so overflow is
 * observable) and logs 'A' for ACK-then-act order checks. */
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

/* Mode entry hook: logs the entered mode ('P' PID, 'R' RAW, 'i' other). */
static void hook_entry(void *user, uint8_t mode) {
    (void)user;
    evt_push(mode == ARLO_MODE_PID ? 'P' : (mode == ARLO_MODE_RAW ? 'R' : 'i'));
}

/* Mode exit hook: logs 'x' regardless of the mode left. */
static void hook_exit(void *user, uint8_t mode) {
    (void)user;
    (void)mode;
    evt_push('x');
}

/* Injectable accel-limiter stub: counts calls and reports the
 * ramp complete once ramp_calls exceeds ramp_holdoff (0 = completes on
 * the first call). */
static unsigned ramp_calls;
static unsigned ramp_holdoff;

static int ramp_stub(void *user) {
    (void)user;
    ramp_calls++;
    return ramp_calls > ramp_holdoff ? 1 : 0;
}

void setUp(void) {
    memset(&cap, 0, sizeof cap);
    memset(evt, 0, sizeof evt);
    evt_n = 0;
    ramp_calls = 0;
    ramp_holdoff = 0;
    arlo_dbc_test_reset();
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
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_OK, arlo_frame_decode(cap.wire[i], cap.len[i], &mid, &seq, body, body_cap, &blen),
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

/* Decode captured frame #i as an ACK and assert its ref_id/ref_seq. */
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

/* Exactly one response was emitted for the last command. */
static void expect_single(const char *what) {
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, what);
}

/* Asserts the FSM sits in IDLE with the safe outputs: relay off, PWM at
 * center. where names the call site. */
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

/* Send ESTOP (empty body) with seq and return the module result. */
static arlo_modectl_result_t send_estop(uint8_t seq) {
    return arlo_modectl_command(&mc, ARLO_MSG_ESTOP, seq, NULL, 0);
}

/* Send ESTOP_CLEAR(magic) with seq and return the module result. */
static arlo_modectl_result_t send_estop_clear(uint32_t magic, uint8_t seq) {
    arlo_estop_clear_fields_t f;
    uint8_t body[ARLO_ESTOP_CLEAR_BODY_BYTES];
    size_t n = 0;
    f.magic = magic;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_estop_clear_encode(&f, body, sizeof body, &n),
                                  "estop_clear_encode");
    return arlo_modectl_command(&mc, ARLO_MSG_ESTOP_CLEAR, seq, body, n);
}

/* Send CMD_VEL(v, w) with seq and return the module result. */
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

/* Latch ESTOP through the command path (seq 20, asserts the ACK),
 * resetting the capture and event log first so the case starts clean. */
static void latch_estop_via_command(void) {
    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_estop(20), "ESTOP");
    expect_ack(0, ARLO_MSG_ESTOP, 20);
}

/* Send RAW_MOTOR(pwm_l_us, pwm_r_us) with seq and return the result. */
static arlo_modectl_result_t send_raw_motor(int16_t l_us, int16_t r_us, uint8_t seq) {
    arlo_raw_motor_fields_t f;
    uint8_t body[ARLO_RAW_MOTOR_BODY_BYTES];
    size_t n = 0;
    f.pwm_l_us = l_us;
    f.pwm_r_us = r_us;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_raw_motor_encode(&f, body, sizeof body, &n),
                                  "raw_motor_encode");
    return arlo_modectl_command(&mc, ARLO_MSG_RAW_MOTOR, seq, body, n);
}

/* Send a PING (System class: modectl only refreshes the RAW watchdog
 * timestamp and still reports NOT_CONTROL — the session answers it).
 * PING carries a 4-byte body (§4), so build a valid one. */
static arlo_modectl_result_t send_ping(uint8_t seq) {
    arlo_ping_fields_t f;
    uint8_t body[ARLO_PING_BODY_BYTES];
    size_t n = 0;
    f.t_ms = 1234U;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_ping_encode(&f, body, sizeof body, &n),
                                  "ping_encode");
    return arlo_modectl_command(&mc, ARLO_MSG_PING, seq, body, n);
}

/* Send a PING with a raw (possibly malformed) body. */
static arlo_modectl_result_t send_ping_raw(const uint8_t *body, size_t len, uint8_t seq) {
    return arlo_modectl_command(&mc, ARLO_MSG_PING, seq, body, len);
}

/* ---- CMD_VEL raw-bit wire vectors (safety-v0 §7 Amendment C22) ----------
 *
 * Non-finite test bodies are built as explicit little-endian wire bytes,
 * NEVER through a C float: a signaling NaN cannot be formed as a float
 * value without the compiler quieting or trapping it, and the guard is a
 * raw-byte test (modectl.c f32_raw_nonfinite), so the vectors must live
 * one layer below the type system. Wire layout (§4): v_m_s at bytes 0..3,
 * w_rad_s at bytes 4..7, each little-endian IEEE-754 binary32.
 *
 * Non-finite vectors (rejected):
 *   sNaN   0x7FC00001 -> 01 00 C0 7F
 *   QNaN   0x7FC00000 -> 00 00 C0 7F
 *   +inf   0x7F800000 -> 00 00 80 7F
 *   -inf   0xFF800000 -> 00 00 80 FF
 * Finite edge vectors (accepted):
 *   FLT_MAX       0x7F7FFFFF (exponent all-ones minus one: the boundary)
 *   -FLT_MAX      0xFF7FFFFF
 *   min denormal  0x00000001
 *   max denormal  0x007FFFFF
 *   +0            0x00000000
 *   -0            0x80000000
 */
#define C22_SNAN 0x7FC00001U
#define C22_QNAN 0x7FC00000U
#define C22_PINF 0x7F800000U
#define C22_NINF 0xFF800000U
#define C22_FLT_MAX 0x7F7FFFFFU
#define C22_NFLT_MAX 0xFF7FFFFFU
#define C22_DENORM_MIN 0x00000001U
#define C22_DENORM_MAX 0x007FFFFFU
#define C22_POS_ZERO 0x00000000U
#define C22_NEG_ZERO 0x80000000U
/* Finite fillers for the "only one word is non-finite" vectors:
 * 0x3F000000 = 0.5, 0x3DCCCCCD ~= 0.1 (plain positive finite). */
#define C22_FINITE_V 0x3F000000U
#define C22_FINITE_W 0x3DCCCCCDU

/* Build an 8-byte CMD_VEL body from two raw binary32 bit patterns,
 * little-endian, with no float involved at any point. */
static void cmd_vel_bits(uint8_t body[ARLO_CMD_VEL_BODY_BYTES], uint32_t v_bits, uint32_t w_bits) {
    body[0] = (uint8_t)(v_bits & 0xFFU);
    body[1] = (uint8_t)((v_bits >> 8) & 0xFFU);
    body[2] = (uint8_t)((v_bits >> 16) & 0xFFU);
    body[3] = (uint8_t)(v_bits >> 24);
    body[4] = (uint8_t)(w_bits & 0xFFU);
    body[5] = (uint8_t)((w_bits >> 8) & 0xFFU);
    body[6] = (uint8_t)((w_bits >> 16) & 0xFFU);
    body[7] = (uint8_t)(w_bits >> 24);
}

/* Send CMD_VEL with a raw (possibly non-finite bit-pattern) body. */
static arlo_modectl_result_t send_cmd_vel_raw(const uint8_t *body, size_t len, uint8_t seq) {
    return arlo_modectl_command(&mc, ARLO_MSG_CMD_VEL, seq, body, len);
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
            TEST_ASSERT_EQUAL_UINT_MESSAGE(1,
                                           mc.estop_latched * (li == 0) + mc.nvm_error * (li == 1) +
                                               mc.fw_fault * (li == 2),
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
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0x53544F50U, ARLO_ESTOP_CLEAR_MAGIC, "codec magic matches §4");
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
    /* Simulate the latched state while driving (the setter stands in for
     * the real source until that wiring lands). */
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

    /* Malformed body in PID: BAD_PAYLOAD (incl. the NaN/inf guard). */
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
            TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_ACCEPTED,
                                          arlo_modectl_command(&mc, ids[j], 110, NULL, 0),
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
     * System/Config per §5.2; RAW_MOTOR is the session's). */
    const uint8_t ids[] = {ARLO_MSG_HELLO,         ARLO_MSG_PING,      ARLO_MSG_RESET,
                           ARLO_MSG_CFG_GET,       ARLO_MSG_CFG_SET,   ARLO_MSG_CFG_SAVE,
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
    /* tick(now_ms) is the watchdog/timeout entry point; this
     * case records the clock and changes nothing else. */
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

/* ---- RAW two-step arm + watchdog + settle hold ------------------------
 *
 * Spec scenario IDs: S2, S12, S13
 */

static void test_s2_raw_arm_then_energize(void) {
    /* §5.2 two-step arm: SET_MODE(RAW) only arms; the motors energize on
     * the first RAW_MOTOR with nonzero PWM. Zero PWM feeds the watchdog
     * but leaves the sub-state armed. RAW_MOTOR is never answered. */
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    arlo_modectl_tick(&mc, 1000U);
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_armed, "SET_MODE(RAW) arms");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_energized, "entry does not energize");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.relay_on, "relay closes on entry");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "PWM centered while armed");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_expired, "fresh entry not expired");

    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(0, 0, 5), "zero PWM");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "RAW_MOTOR is never answered");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_armed, "zero PWM keeps the sub-state armed");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_energized, "zero PWM does not energize");

    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(120, -80, 6),
                                  "first nonzero PWM");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_armed, "armed flag clears on energize");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_energized, "energized on first nonzero PWM");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "still never answered");
    /* The settle hold (entry stamped at tick 1000) still blocks output. */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "settle hold keeps output centered");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_l_us, "no off-center output yet");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_r_us, "no off-center output yet");

    /* Leaving RAW clears the sub-state; outside RAW the dispatcher owns
     * RAW_MOTOR again (the session's liveness accounting). */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_IDLE, 7),
                                  "back to IDLE");
    expect_idle_outputs("IDLE after SET_MODE(IDLE)");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_energized, "sub-state cleared on exit");
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL, send_raw_motor(10, 10, 8),
                                  "RAW_MOTOR in IDLE: NOT_CONTROL");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "still nothing emitted");
    expect_idle_outputs("IDLE untouched");
}

static void test_s2_raw_watchdog_expiry(void) {
    /* 200 ms without RAW_MOTOR/PING while armed or energized → zero
     * motors → IDLE, exactly once, observable via raw_expired.
     *
     * Spec scenario IDs: S2
     */
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(100, 100, 9));

    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
    /* 199 ms of silence: not expired yet. */
    arlo_modectl_tick(&mc, 199U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "199 ms: still RAW");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_expired, "199 ms: not expired");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", evt, "no exit at 199 ms");
    /* Exactly at the 200 ms boundary: zero motors -> relay off -> IDLE. */
    arlo_modectl_tick(&mc, 200U);
    expect_idle_outputs("watchdog dropped to IDLE at 200 ms");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_expired, "watchdog expiry observable");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_armed, "sub-state cleared");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_energized, "sub-state cleared");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("x", evt, "exit hook fired exactly once");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "auto-exit emits nothing");
    /* Exactly-once: further ticks find nothing to do. */
    arlo_modectl_tick(&mc, 250U);
    arlo_modectl_tick(&mc, 1000U);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("x", evt, "exit hook fired only once");
    expect_idle_outputs("stays IDLE");
}

static void test_s2_raw_watchdog_refresh(void) {
    /* §3.2: the watchdog is refreshed by RAW_MOTOR and PING alike, so
     * 200 ms is measured from the LAST liveness frame, not from entry. */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    /* RAW_MOTOR at t=150 refreshes the stamp (zero PWM: armed, not
     * energized — the watchdog runs while armed too). */
    arlo_modectl_tick(&mc, 150U);
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(0, 0, 10));
    /* PING at t=300 refreshes again: without it the watchdog would have
     * fired at t=350. */
    arlo_modectl_tick(&mc, 300U);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL, send_ping(11),
                                  "PING stays NOT_CONTROL (session answers it)");
    arlo_modectl_tick(&mc, 499U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "PING held the watchdog off");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_expired, "not expired at 499 ms");
    /* 200 ms after the last PING: expiry. */
    arlo_modectl_tick(&mc, 500U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_IDLE, mc.mode, "200 ms after the PING: expired");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_expired, "expiry observable");
}

static void test_s2_raw_ping_malformed_no_refresh(void) {
    /* §3.2: only a decodable PING feeds the RAW watchdog. A malformed
     * PING (wrong body length) must NOT refresh the liveness stamp:
     * modectl stays silent (the session NACKs it with BAD_PAYLOAD and
     * owns the single response), and the watchdog still expires 200 ms
     * from the last valid liveness. */
    const uint8_t short_body[3] = {0x11, 0x22, 0x33};
    const uint8_t long_body[5] = {0x11, 0x22, 0x33, 0x44, 0x55};
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(120, -80, 60));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_energized, "energized");

    /* Valid PING at t=150: the last liveness refresh. */
    arlo_modectl_tick(&mc, 150U);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL, send_ping(61), "valid PING");

    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
    /* Garbage PINGs at t=300: NOT_CONTROL, no emission, no refresh. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL, send_ping_raw(NULL, 0, 62),
                                  "empty PING body");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL,
                                  send_ping_raw(short_body, sizeof short_body, 63),
                                  "3-byte PING body");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL,
                                  send_ping_raw(long_body, sizeof long_body, 64),
                                  "5-byte PING body");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "modectl emits nothing (the session NACKs)");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "still RAW at 300 ms");
    /* The boundary stays 200 ms from the t=150 PING: the garbage PINGs
     * did not move it. */
    arlo_modectl_tick(&mc, 349U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "349 ms: still RAW");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_expired, "349 ms: not expired");
    arlo_modectl_tick(&mc, 350U);
    expect_idle_outputs("garbage PINGs did not feed the watchdog");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_expired, "expiry observable");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_l_us, "motors zeroed");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_r_us, "motors zeroed");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("x", evt, "exit hook fired exactly once");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "auto-exit emits nothing");
}

static void test_s2_raw_late_motor_rejected(void) {
    /* Second half: any RAW_MOTOR after watchdog expiry is rejected
     * (silently — it is exempt from ACK scope) until RAW is re-entered;
     * re-entry clears the expiry and re-arms.
     *
     * Spec scenario IDs: S2
     */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(150, -150, 12));
    arlo_modectl_tick(&mc, 200U); /* watchdog expiry -> IDLE */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_expired, "expired");

    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL, send_raw_motor(200, 200, 13),
                                  "late RAW_MOTOR in IDLE: NOT_CONTROL");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "late frame emits nothing");
    expect_idle_outputs("late frame changes nothing");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_expired, "still expired");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_energized, "late frame does not energize");

    /* RAW re-entry clears the expiry and re-arms (§5.2). */
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_expired, "re-entry clears the expiry");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_armed, "re-entry re-arms");
    /* RAW_MOTOR works again (settle hold restarts from the re-entry
     * tick, so the sub-state energizes but the output stays centered). */
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(90, 0, 14),
                                  "works again after re-entry");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_energized, "energized after re-entry");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "settle hold restarted at re-entry");
}

static void test_s13_settle_hold_blocks_then_releases(void) {
    /* Relay-on -> immediate off-center RAW_MOTOR: the output is
     * held at the 1500 us center for the 500 ms settle window, then the
     * remembered request is applied. Afterwards RAW_MOTOR applies
     * immediately.
     *
     * Spec scenario IDs: S13
     */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.settle_hold, "settle hold starts at relay-on");
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(300, -250, 20));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_energized, "sub-state energizes during the hold");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "output held at 1500 us center");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_l_us, "off-center request blocked");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_r_us, "off-center request blocked");

    /* Keep the watchdog alive while the settle window runs (PING at
     * least every 200 ms). */
    arlo_modectl_tick(&mc, 100U);
    send_ping(21);
    arlo_modectl_tick(&mc, 200U);
    send_ping(22);
    arlo_modectl_tick(&mc, 300U);
    send_ping(23);
    arlo_modectl_tick(&mc, 400U);
    send_ping(24);
    arlo_modectl_tick(&mc, 499U);
    send_ping(25);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.settle_hold, "499 ms: still held");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "499 ms: still centered");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "watchdog kept alive by the PINGs");

    /* The window elapses at 500 ms: the remembered request is applied. */
    arlo_modectl_tick(&mc, 500U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.settle_hold, "settle window elapsed");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pwm_center, "off-center PWM applied");
    TEST_ASSERT_EQUAL_INT_MESSAGE(300, mc.pwm_l_us, "left channel applied");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-250, mc.pwm_r_us, "right channel applied");

    /* After the hold, RAW_MOTOR applies immediately (no re-arming). */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(-100, 50, 26));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-100, mc.pwm_l_us, "applied immediately after settle");
    TEST_ASSERT_EQUAL_INT_MESSAGE(50, mc.pwm_r_us, "applied immediately after settle");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pwm_center, "off-center: pwm_center clear");
    /* A zero-PWM frame returns the output to the center. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(0, 0, 27));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "zero PWM re-centers");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_l_us, "centered");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_r_us, "centered");
}

static void test_s12_estop_raw_pre_arm(void) {
    /* ESTOP during the RAW pre-arm window (armed, not energized):
     * latches, drops to IDLE, clears the sub-state; the latch blocks
     * re-entry until ESTOP_CLEAR releases it, then RAW re-arms.
     *
     * Spec scenario IDs: S12
     */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_armed, "pre-arm: armed");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_energized, "pre-arm: not energized");
    latch_estop_via_command();
    expect_idle_outputs("ESTOP in pre-arm drops to IDLE");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.estop_latched, "ESTOP latches");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_armed, "sub-state cleared by ESTOP");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.settle_hold, "settle bookkeeping cleared");

    /* Mode entry blocked while latched. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_set_mode(ARLO_MODE_RAW, 30),
                                  "re-entry blocked while latched");
    expect_nack(0, ARLO_MSG_SET_MODE, 30, ARLO_NACK_ESTOP_ACTIVE);
    /* ESTOP_CLEAR releases; RAW re-entry works and re-arms. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED,
                                  send_estop_clear(ARLO_ESTOP_CLEAR_MAGIC, 31), "clear");
    expect_ack(0, ARLO_MSG_ESTOP_CLEAR, 31);
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_armed, "re-armed after ESTOP_CLEAR");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_expired, "fresh entry not expired");
}

static void test_raw_malformed_dropped(void) {
    /* A malformed RAW_MOTOR body in RAW is dropped silently (it is
     * exempt from ACK scope): no response, no liveness refresh, no
     * energize. */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_RAW_MOTOR,
                                  arlo_modectl_command(&mc, ARLO_MSG_RAW_MOTOR, 40, NULL, 0),
                                  "malformed body");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "nothing emitted");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "still RAW");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_energized, "no energize");
    /* No liveness refresh either: the watchdog still expires 200 ms
     * after the last valid frame (entry at t=0). */
    arlo_modectl_tick(&mc, 200U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_IDLE, mc.mode,
                                   "malformed frame did not feed the watchdog");
}

static void test_raw_pwm_clamp_at_ingest(void) {
    /* CLAMP policy: out-of-range RAW_MOTOR offsets saturate to
     * ±ARLO_RAW_PWM_MAX_US at ingest — before the energize test, the
     * settle-hold store, and the liveness refresh — so a clamped frame
     * behaves exactly like an in-range one: it energizes, is
     * remembered/applied at the bound, and feeds the watchdog.
     * In-range values pass through untouched. */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);

    /* Far-out-of-range frame during the settle hold: clamped BEFORE the
     * energize test and the settle-hold store, so the saturated
     * ±32767 request energizes and the remembered request is the bound,
     * not the raw payload. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(32767, -32767, 70));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "still never answered");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_energized, "clamped nonzero PWM energizes");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "settle hold still blocks output");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_RAW_PWM_MAX_US, mc.pwm_l_req_us, "clamped store (left)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-ARLO_RAW_PWM_MAX_US, mc.pwm_r_req_us, "clamped store (right)");

    /* Keep the watchdog alive while the settle window runs, then the
     * remembered (clamped) request is applied at the bound. */
    arlo_modectl_tick(&mc, 100U);
    send_ping(71);
    arlo_modectl_tick(&mc, 200U);
    send_ping(72);
    arlo_modectl_tick(&mc, 300U);
    send_ping(73);
    arlo_modectl_tick(&mc, 400U);
    send_ping(74);
    arlo_modectl_tick(&mc, 500U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.settle_hold, "settle window elapsed");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_RAW_PWM_MAX_US, mc.pwm_l_us, "clamped left applied");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-ARLO_RAW_PWM_MAX_US, mc.pwm_r_us, "clamped right applied");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pwm_center, "off-center after apply");

    /* In-range passthrough after the hold (no clamping distortion). */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(120, -80, 75));
    TEST_ASSERT_EQUAL_INT_MESSAGE(120, mc.pwm_l_us, "in-range left passthrough");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-80, mc.pwm_r_us, "in-range right passthrough");
    /* Exactly at the bound: unchanged (boundary is inclusive). */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR,
                          send_raw_motor(ARLO_RAW_PWM_MAX_US, -ARLO_RAW_PWM_MAX_US, 76));
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_RAW_PWM_MAX_US, mc.pwm_l_us, "bound left passthrough");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-ARLO_RAW_PWM_MAX_US, mc.pwm_r_us, "bound right passthrough");

    /* Just past the bound: saturate to the bound on apply. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(501, -501, 77));
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_RAW_PWM_MAX_US, mc.pwm_l_us, "above bound clamps (left)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-ARLO_RAW_PWM_MAX_US, mc.pwm_r_us, "below bound clamps (right)");

    /* A clamped frame refreshes the liveness stamp like any valid frame:
     * the clamped frame below at t=650 is the last liveness, so the
     * watchdog fires at t=850, not 200 ms after the t=500 frames. */
    arlo_modectl_tick(&mc, 650U);
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(-32767, 32767, 78));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-ARLO_RAW_PWM_MAX_US, mc.pwm_l_us, "clamped applied");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_RAW_PWM_MAX_US, mc.pwm_r_us, "clamped applied");
    arlo_modectl_tick(&mc, 849U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "199 ms after the clamped frame");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_expired, "not expired at 849 ms");
    arlo_modectl_tick(&mc, 850U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_IDLE, mc.mode,
                                   "200 ms after the clamped frame: expired");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_expired, "expiry observable");
}

static void test_raw_pwm_clamp_boundaries_and_mixed(void) {
    /* CLAMP boundary matrix on the immediate-apply path (settle hold
     * already elapsed): ±500 pass through untouched (the bound is
     * inclusive), ±501 saturate by one, the int16 extremes saturate
     * (note the wire field is int16, so the negative extreme is
     * -32768 and the positive one +32767), and mixed frames clamp only
     * the out-of-range channel while the in-range channel passes. */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    /* Run out the settle window with PINGs so every frame below takes
     * the immediate apply path. */
    arlo_modectl_tick(&mc, 100U);
    send_ping(80);
    arlo_modectl_tick(&mc, 200U);
    send_ping(81);
    arlo_modectl_tick(&mc, 300U);
    send_ping(82);
    arlo_modectl_tick(&mc, 400U);
    send_ping(83);
    arlo_modectl_tick(&mc, 500U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.settle_hold, "settle window elapsed");
    memset(&cap, 0, sizeof cap);

    /* Exactly at the bound: inclusive passthrough. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(500, -500, 84));
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_l_us, "+500 passthrough");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-500, mc.pwm_r_us, "-500 passthrough");

    /* Just outside the bound: saturate by one. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(501, -501, 85));
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_l_us, "+501 clamps to +500");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-500, mc.pwm_r_us, "-501 clamps to -500");

    /* int16 wire extremes: +32767 and -32768 both saturate. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(32767, -32768, 86));
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_l_us, "+32767 clamps to +500");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-500, mc.pwm_r_us, "-32768 clamps to -500");

    /* Mixed channels: only the out-of-range side saturates. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(100, 32767, 87));
    TEST_ASSERT_EQUAL_INT_MESSAGE(100, mc.pwm_l_us, "in-range left untouched");
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_r_us, "out-of-range right clamps");
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(-32768, -250, 88));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-500, mc.pwm_l_us, "out-of-range left clamps");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-250, mc.pwm_r_us, "in-range right untouched");
    /* Out-of-range against a zero channel: the clamped side still makes
     * the frame off-center. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(501, 0, 89));
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_l_us, "clamped side applies");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_r_us, "zero side stays zero");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pwm_center, "clamped nonzero is off-center");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "RAW_MOTOR still never answered");
}

static void test_raw_pwm_clamp_settle_pending_replace(void) {
    /* CLAMP on the settle-held path with a request already pending: the
     * out-of-range frame replaces the remembered request with its
     * clamped value (last one wins), the output stays centered through
     * the hold, and a malformed frame does not disturb the pending
     * request (the decode gate precedes the store). */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.settle_hold, "settle hold active");
    memset(&cap, 0, sizeof cap);

    /* Valid request lands in the pending slot (blocked by the hold). */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(300, -250, 90));
    TEST_ASSERT_EQUAL_INT_MESSAGE(300, mc.pwm_l_req_us, "valid request stored");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-250, mc.pwm_r_req_us, "valid request stored");

    /* Out-of-range frame while pending: the store keeps the CLAMPED
     * value (last one wins), output still centered. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(32767, -32768, 91));
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_l_req_us, "pending replaced by clamped left");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-500, mc.pwm_r_req_us, "pending replaced by clamped right");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_req_pending, "still pending through the hold");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "hold keeps output centered");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_l_us, "nothing applied yet");

    /* Malformed RAW_MOTOR during the hold: dropped before the store, so
     * the clamped pending request survives untouched. */
    const uint8_t short_body[3] = {0x01, 0x02, 0x03};
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_MODECTL_RAW_MOTOR,
        arlo_modectl_command(&mc, ARLO_MSG_RAW_MOTOR, 92, short_body, sizeof short_body),
        "malformed body");
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_l_req_us, "malformed frame left pending alone");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-500, mc.pwm_r_req_us, "malformed frame left pending alone");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "malformed frame answered by nothing");

    /* PINGs hold the watchdog across the window; at 500 ms the clamped
     * pending request is applied. */
    arlo_modectl_tick(&mc, 100U);
    send_ping(93);
    arlo_modectl_tick(&mc, 200U);
    send_ping(94);
    arlo_modectl_tick(&mc, 300U);
    send_ping(95);
    arlo_modectl_tick(&mc, 400U);
    send_ping(96);
    arlo_modectl_tick(&mc, 499U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.settle_hold, "499 ms: still held");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "499 ms: still centered");
    arlo_modectl_tick(&mc, 500U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.settle_hold, "window elapsed");
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_l_us, "clamped pending applied (left)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-500, mc.pwm_r_us, "clamped pending applied (right)");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pwm_center, "off-center after release");
}

static void test_raw_clamp_persistence_after_apply(void) {
    /* Persistence case (a): an out-of-range frame arrives while a
     * previous valid output is applied (post-settle). The clamped value
     * replaces the applied output, and liveness persists across the
     * clamped frame plus the PING/valid-frame follow-up: the watchdog
     * is measured from the LAST liveness frame, not from the clamped
     * one. */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    arlo_modectl_tick(&mc, 100U);
    send_ping(100);
    arlo_modectl_tick(&mc, 200U);
    send_ping(101);
    arlo_modectl_tick(&mc, 300U);
    send_ping(102);
    arlo_modectl_tick(&mc, 400U);
    send_ping(103);
    arlo_modectl_tick(&mc, 500U); /* settle released */

    /* Valid output applied at t=500. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(200, -150, 104));
    TEST_ASSERT_EQUAL_INT_MESSAGE(200, mc.pwm_l_us, "valid output applied");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-150, mc.pwm_r_us, "valid output applied");

    /* Out-of-range frame over the applied output: clamped on apply,
     * energize and liveness unaffected. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(32767, 0, 105));
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_l_us, "clamped over the applied output");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, mc.pwm_r_us, "in-range zero side applied");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_energized, "energize persists");

    /* Follow-up liveness: PING at 600, valid RAW frame at 650, PING at
     * 750 — the mode must survive the whole chain. */
    arlo_modectl_tick(&mc, 600U);
    send_ping(106);
    arlo_modectl_tick(&mc, 650U);
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(40, -60, 107));
    TEST_ASSERT_EQUAL_INT_MESSAGE(40, mc.pwm_l_us, "valid follow-up applied");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-60, mc.pwm_r_us, "valid follow-up applied");
    arlo_modectl_tick(&mc, 750U);
    send_ping(108);
    arlo_modectl_tick(&mc, 849U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "liveness persisted to 849 ms");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_expired, "not expired while fed");
    /* Boundary: 200 ms after the last liveness (the t=750 PING). */
    arlo_modectl_tick(&mc, 950U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_IDLE, mc.mode, "expiry 200 ms after the last PING");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_expired, "expiry observable");
}

static void test_raw_clamp_persistence_pending_replace(void) {
    /* Persistence case (b): an out-of-range frame arrives while a
     * settle request is pending. The pending slot ends up clamped, the
     * PING follow-up keeps the watchdog alive across the whole settle
     * window, and after the release a valid frame applies immediately —
     * liveness persists end to end and the expiry still lands exactly
     * 200 ms after the last liveness frame. */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(300, -250, 110));
    /* Out-of-range replaces the pending request with the clamped pair. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(-32768, 501, 111));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-500, mc.pwm_l_req_us, "pending clamped (left)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_r_req_us, "pending clamped (right)");

    /* PING follow-up across the settle window: liveness persists. */
    arlo_modectl_tick(&mc, 100U);
    send_ping(112);
    arlo_modectl_tick(&mc, 200U);
    send_ping(113);
    arlo_modectl_tick(&mc, 300U);
    send_ping(114);
    arlo_modectl_tick(&mc, 400U);
    send_ping(115);
    arlo_modectl_tick(&mc, 500U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "alive through the settle window");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_expired, "no spurious expiry");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-500, mc.pwm_l_us, "clamped pending applied at release");
    TEST_ASSERT_EQUAL_INT_MESSAGE(500, mc.pwm_r_us, "clamped pending applied at release");

    /* Valid frame right after the release applies immediately, then the
     * watchdog expires exactly 200 ms after it (no liveness credit from
     * the earlier clamped frame). */
    arlo_modectl_tick(&mc, 550U);
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(10, -10, 116));
    TEST_ASSERT_EQUAL_INT_MESSAGE(10, mc.pwm_l_us, "post-release frame applied immediately");
    arlo_modectl_tick(&mc, 749U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_RAW, mc.mode, "199 ms after the last frame");
    arlo_modectl_tick(&mc, 750U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_IDLE, mc.mode, "expired 200 ms after the last frame");
}

static void test_raw_clamp_energize_from_armed(void) {
    /* Energize semantics under CLAMP: a garbage out-of-range frame
     * saturates to a nonzero ±500, so it completes the armed ->
     * energized transition exactly like a valid nonzero frame — even
     * while the settle hold keeps the output centered, and even when
     * only the clamped channel is nonzero (the other side zero). A
     * frame that clamps to zero (only possible for an in-range 0/0)
     * keeps the sub-state armed. */
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_armed, "entry arms");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_energized, "entry does not energize");
    memset(&cap, 0, sizeof cap);

    /* Garbage frame (both channels out of range): clamped nonzero ->
     * energize, output still settle-held at center. */
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(32767, -32768, 120));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_armed, "clamped nonzero clears armed");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_energized, "clamped nonzero energizes");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pwm_center, "energize does not bypass the hold");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "energize emits nothing");

    /* Re-entry: energize via a mixed frame — zero in-range channel plus
     * an out-of-range channel that clamps nonzero. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_IDLE, 121),
                                  "back to IDLE");
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_armed, "re-entry re-arms");
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(0, -32768, 122));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_energized, "clamped side alone energizes");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_armed, "armed cleared");

    /* Contrast: a fresh entry with an in-range 0/0 frame stays armed —
     * zero PWM feeds the watchdog but never energizes. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_IDLE, 123),
                                  "back to IDLE");
    enter_mode(ARLO_MODE_RAW);
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_RAW_MOTOR, send_raw_motor(0, 0, 124));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_armed, "zero PWM keeps the sub-state armed");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.raw_energized, "zero PWM does not energize");
}

/* ---- PID CMD_VEL 2 s timeout + ramp-to-zero stub ----------------------
 *
 * Spec scenario IDs: S1
 */

/* Arm the PID timeout: tick to t (stamps the clock), enter PID, and
 * send one accepted CMD_VEL; resets the capture/event log. */
static void arm_pid_timeout(uint32_t t) {
    arlo_modectl_tick(&mc, t);
    enter_mode(ARLO_MODE_PID);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_ACCEPTED, send_cmd_vel(0.4f, 0.2f, 150),
                                  "CMD_VEL arms the timeout");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pid_cmd_active, "timeout armed");
    /* Reset the log after the CMD_VEL ACK so later assertions see only
     * what the timeout path itself does. */
    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
}

static void test_e3c_pid_timeout_ramp_then_idle(void) {
    /* 2 s without CMD_VEL in PID → ramp to zero through the limiter
     * stub → auto-exit to IDLE through the exit hook, exactly once,
     * emitting nothing.
     *
     * Spec scenario IDs: S1
     */
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    arlo_modectl_set_ramp_to_zero(&mc, ramp_stub, NULL);
    ramp_holdoff = 2U; /* stub: two ramping ticks, completes on the third */
    arm_pid_timeout(0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.cmd_timeout_active, "not expired yet");

    arlo_modectl_tick(&mc, 1999U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "1999 ms: still PID");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, ramp_calls, "no ramp before the boundary");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.cmd_timeout_active, "no timeout flag yet");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", evt, "no exit at 1999 ms");

    /* Exactly at the 2000 ms boundary: the ramp starts, the mode stays
     * PID (motors remain under control while the limiter ramps). */
    arlo_modectl_tick(&mc, 2000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, ramp_calls, "ramp callback called at the boundary");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "stays PID while ramping");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.cmd_timeout_active, "cmd_timeout_active set");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.relay_on, "relay stays on during the ramp");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", evt, "no exit while ramping");

    arlo_modectl_tick(&mc, 2020U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, ramp_calls, "ramp called once per tick");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "still ramping");

    /* Third call reports completion: auto-exit to IDLE. */
    arlo_modectl_tick(&mc, 2040U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, ramp_calls, "ramp completed");
    expect_idle_outputs("auto-exit to IDLE after the ramp");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.cmd_timeout_active, "timeout flag cleared on exit");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_cmd_active, "timeout disarmed on exit");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_ramping, "ramp flag cleared on exit");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("x", evt, "exit hook fired exactly once");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "auto-exit emits nothing");

    /* Exactly-once: later ticks find nothing to do. */
    arlo_modectl_tick(&mc, 5000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, ramp_calls, "no ramp calls after the exit");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("x", evt, "exit hook fired only once");
    expect_idle_outputs("stays IDLE");
}

static void test_e3c_cmd_vel_refreshes_timeout(void) {
    /* §3.2/§5.2: the 2 s is measured from the LAST accepted CMD_VEL,
     * not from mode entry. */
    arlo_modectl_set_ramp_to_zero(&mc, ramp_stub, NULL); /* completes at once */
    arm_pid_timeout(0U);
    /* Refresh at 1500 ms: without it the timeout would fire at 2000. */
    arlo_modectl_tick(&mc, 1500U);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_ACCEPTED, send_cmd_vel(0.6f, 0.0f, 151),
                                  "CMD_VEL refreshes");
    arlo_modectl_tick(&mc, 1999U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "refresh held the timeout off");
    arlo_modectl_tick(&mc, 2999U); /* 1499 ms after the refresh */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "2999 ms: still PID");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, ramp_calls, "no ramp before the refreshed boundary");
    /* 2000 ms after the LAST CMD_VEL: expiry, immediate-completion ramp,
     * straight to IDLE. */
    arlo_modectl_tick(&mc, 3500U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, ramp_calls, "expired 2 s after the last CMD_VEL");
    expect_idle_outputs("auto-exit after the refreshed timeout");
}

static void test_e3c_no_timeout_outside_pid(void) {
    /* The timeout is PID-scoped: IDLE and RAW never ramp, and a NACKed
     * CMD_VEL arms nothing. */
    arlo_modectl_set_ramp_to_zero(&mc, ramp_stub, NULL);
    /* IDLE: long silence changes nothing. */
    arlo_modectl_tick(&mc, 0U);
    arlo_modectl_tick(&mc, 10000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, ramp_calls, "no timeout in IDLE");
    expect_idle_outputs("IDLE untouched");
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel(0.5f, 0.0f, 152),
                                  "CMD_VEL in IDLE: WRONG_MODE");
    expect_nack(0, ARLO_MSG_CMD_VEL, 152, ARLO_NACK_WRONG_MODE);
    /* PID entered but no CMD_VEL yet: the timer arms only on the first
     * accepted CMD_VEL, so long ticks are safe. */
    arlo_modectl_tick(&mc, 10000U);
    enter_mode(ARLO_MODE_PID);
    arlo_modectl_tick(&mc, 30000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "no CMD_VEL: no timeout");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, ramp_calls, "no ramp without a CMD_VEL");

    /* RAW: the 200 ms watchdog owns the drop; the PID timeout never
     * runs there, and a NACKed CMD_VEL in RAW arms nothing. */
    setUp();
    arlo_modectl_set_ramp_to_zero(&mc, ramp_stub, NULL);
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_RAW);
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel(0.5f, 0.0f, 153),
                                  "CMD_VEL in RAW: WRONG_MODE");
    expect_nack(0, ARLO_MSG_CMD_VEL, 153, ARLO_NACK_WRONG_MODE);
    arlo_modectl_tick(&mc, 200U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_IDLE, mc.mode, "RAW watchdog owns the drop");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.raw_expired, "dropped by the RAW watchdog");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, ramp_calls, "no ramp in RAW");
}

static void test_e3c_expiry_without_callback_exits(void) {
    /* No limiter installed: the ramp completes immediately, so the
     * expiry drops straight to IDLE (safe default). */
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    arm_pid_timeout(0U);
    arlo_modectl_tick(&mc, 2000U);
    expect_idle_outputs("expiry without a limiter exits at once");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("x", evt, "exit hook fired once");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "auto-exit emits nothing");
}

static void test_e3c_cmd_vel_during_ramp_cancels(void) {
    /* A CMD_VEL accepted while the ramp runs cancels the ramp and
     * re-arms the timeout (the host is alive again). */
    arlo_modectl_set_ramp_to_zero(&mc, ramp_stub, NULL);
    ramp_holdoff = 100U; /* stub never completes within the test */
    arm_pid_timeout(0U);
    arlo_modectl_tick(&mc, 2000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, ramp_calls, "ramp started");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pid_ramping, "ramping");
    arlo_modectl_tick(&mc, 2020U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, ramp_calls, "still ramping");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_ACCEPTED, send_cmd_vel(0.3f, 0.1f, 154),
                                  "CMD_VEL during the ramp");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_ramping, "ramp cancelled");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.cmd_timeout_active, "timeout flag cleared");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "stays PID");
    arlo_modectl_tick(&mc, 2040U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, ramp_calls, "no ramp calls after the cancel");
    /* The refreshed timer runs from the new CMD_VEL (stamped at the
     * 2020 tick): expiry at 4020. */
    arlo_modectl_tick(&mc, 4019U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, ramp_calls, "not expired yet");
    arlo_modectl_tick(&mc, 4020U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, ramp_calls, "re-armed timeout expired");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "ramping again (never completes)");
}

static void test_e3c_timeout_state_cleared_on_exit(void) {
    /* Leaving PID (SET_MODE(IDLE) or ESTOP) disarms the timeout: a
     * re-entry without a fresh CMD_VEL must not expire on the stale
     * stamp. */
    arlo_modectl_set_ramp_to_zero(&mc, ramp_stub, NULL);
    arm_pid_timeout(0U);
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_IDLE, 155),
                                  "back to IDLE");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_cmd_active, "disarmed on exit");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.cmd_timeout_active, "flag cleared on exit");

    arlo_modectl_tick(&mc, 5000U);
    enter_mode(ARLO_MODE_PID);
    arlo_modectl_tick(&mc, 20000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "no stale timeout after re-entry");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, ramp_calls, "no ramp without a fresh CMD_VEL");

    /* Same via ESTOP: latch, drop, clear; after the clear a fresh PID
     * entry stays put until a CMD_VEL arms the timer. */
    setUp();
    arlo_modectl_set_ramp_to_zero(&mc, ramp_stub, NULL);
    arlo_modectl_tick(&mc, 0U);
    enter_mode(ARLO_MODE_PID);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_ACCEPTED, send_cmd_vel(0.2f, 0.0f, 156), "arm");
    latch_estop_via_command();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_cmd_active, "ESTOP disarms the timeout");
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED,
                                  send_estop_clear(ARLO_ESTOP_CLEAR_MAGIC, 157), "clear");
    arlo_modectl_tick(&mc, 10000U);
    enter_mode(ARLO_MODE_PID);
    arlo_modectl_tick(&mc, 30000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "no stale timeout after ESTOP");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, ramp_calls, "no ramp after ESTOP");
}

/* ---- CMD_VEL non-finite guard + deadline preservation -------------------
 *
 * Safety-v0 §7 Amendment C22 (protocol amendment v0.8): the finiteness
 * check runs on the raw wire bytes BEFORE the PID mode gate; rejects
 * never touch the CMD_VEL timeout bookkeeping, so a NaN-flooding host
 * still times out on the ORIGINAL 2 s deadline (S11).
 *
 * Spec scenario IDs: S11
 */

static void test_c22_nonfinite_rejected_in_every_mode(void) {
    /* Every non-finite vector (sNaN/QNaN/+inf/-inf) in v, in w, and in
     * both, in every mode (PID and outside PID): exactly one
     * NACK(BAD_PAYLOAD), reject_reason NONFINITE, mode untouched, and in
     * PID nothing armed (finiteness precedes the mode gate). */
    static const uint32_t nonfinite[4] = {C22_SNAN, C22_QNAN, C22_PINF, C22_NINF};
    static const char *vec_name[4] = {"sNaN", "QNaN", "+inf", "-inf"};
    static const char *pos_name[3] = {"v", "w", "v+w"};
    static const uint8_t modes[3] = {ARLO_MODE_IDLE, ARLO_MODE_PID, ARLO_MODE_RAW};
    unsigned p, pos, k;
    uint8_t seq = 160;
    for (p = 0; p < 4U; p++) {
        for (pos = 0; pos < 3U; pos++) {
            for (k = 0; k < 3U; k++) {
                uint8_t body[ARLO_CMD_VEL_BODY_BYTES];
                char where[80];
                uint8_t sq = seq++;
                setUp();
                if (modes[k] != ARLO_MODE_IDLE) {
                    enter_mode(modes[k]);
                }
                /* The non-finite word(s) go where `pos` says; the other
                 * word(s) stay plain finite. */
                cmd_vel_bits(body, pos == 1U ? C22_FINITE_V : nonfinite[p],
                             pos == 0U ? C22_FINITE_W : nonfinite[p]);
                snprintf(where, sizeof where, "%s in %s (mode %u)", vec_name[p], pos_name[pos],
                         (unsigned)modes[k]);
                memset(&cap, 0, sizeof cap);
                TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED,
                                              send_cmd_vel_raw(body, sizeof body, sq), where);
                expect_single(where);
                expect_nack(0, ARLO_MSG_CMD_VEL, sq, ARLO_NACK_BAD_PAYLOAD);
                snprintf(where, sizeof where, "%s in %s (mode %u): reject_reason", vec_name[p],
                         pos_name[pos], (unsigned)modes[k]);
                TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONFINITE,
                                               arlo_modectl_reject_reason(&mc), where);
                snprintf(where, sizeof where, "%s in %s (mode %u): mode unchanged", vec_name[p],
                         pos_name[pos], (unsigned)modes[k]);
                TEST_ASSERT_EQUAL_UINT_MESSAGE(modes[k], mc.mode, where);
                if (modes[k] == ARLO_MODE_PID) {
                    /* A rejected CMD_VEL arms no timeout and starts no ramp. */
                    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_cmd_active, "reject arms nothing");
                    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.cmd_timeout_active, "no timeout flag");
                    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_ramping, "no ramp");
                }
            }
        }
    }
}

static void test_c22_undecodable_outside_pid_stays_wrong_mode(void) {
    /* An UNDECODABLE body keeps the §5.2 mode rules outside PID:
     * NACK(WRONG_MODE), never NONFINITE — even when its bytes carry a
     * non-finite pattern (the length check precedes the finiteness
     * guard, so the guard never sees a body it cannot decode). */
    const uint8_t nan7[7] = {0x01, 0x00, 0xC0, 0x7F, 0x00, 0x00, 0x00};
    const uint8_t nan9[9] = {0x01, 0x00, 0xC0, 0x7F, 0x00, 0x00, 0x00, 0x00, 0x00};
    unsigned k;
    uint8_t seq = 170;
    for (k = 0; k < 2U; k++) {
        const uint8_t mode = k == 0U ? ARLO_MODE_IDLE : ARLO_MODE_RAW;
        char where[48];
        uint8_t sq;
        if (mode != ARLO_MODE_IDLE) {
            setUp();
            enter_mode(mode);
        }
        snprintf(where, sizeof where, "7-byte body outside PID (mode %u)", (unsigned)mode);
        sq = seq++;
        memset(&cap, 0, sizeof cap);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel_raw(nan7, 7, sq), where);
        expect_single(where);
        expect_nack(0, ARLO_MSG_CMD_VEL, sq, ARLO_NACK_WRONG_MODE);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONE, arlo_modectl_reject_reason(&mc),
                                       "undecodable body is never NONFINITE");
        sq = seq++;
        memset(&cap, 0, sizeof cap);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel_raw(nan9, 9, sq), where);
        expect_nack(0, ARLO_MSG_CMD_VEL, sq, ARLO_NACK_WRONG_MODE);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONE, arlo_modectl_reject_reason(&mc),
                                       "undecodable body is never NONFINITE");
        TEST_ASSERT_EQUAL_UINT_MESSAGE(mode, mc.mode, "mode unchanged");
    }
    /* NULL body in IDLE: also WRONG_MODE (mode gate, not the guard). */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel_raw(NULL, 0, 174),
                                  "NULL body in IDLE: WRONG_MODE");
    expect_nack(0, ARLO_MSG_CMD_VEL, 174, ARLO_NACK_WRONG_MODE);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONE, arlo_modectl_reject_reason(&mc),
                                   "not a non-finite reject");
}

static void test_c22_finite_edges_accepted(void) {
    /* Finite edge values are still ACCEPTED in PID (ACK): the guard is
     * exponent-all-ones only, so ±FLT_MAX (the boundary just below the
     * infinity exponent), denormals, and ±0 pass. Built from raw bits
     * like the reject vectors. */
    static const uint32_t edges[6] = {C22_FLT_MAX,    C22_NFLT_MAX, C22_DENORM_MIN,
                                      C22_DENORM_MAX, C22_POS_ZERO, C22_NEG_ZERO};
    static const char *edge_name[6] = {"FLT_MAX",    "-FLT_MAX", "denorm min",
                                       "denorm max", "+0",       "-0"};
    unsigned i;
    uint8_t seq = 180;
    enter_mode(ARLO_MODE_PID);
    for (i = 0; i < 6U; i++) {
        uint8_t body[ARLO_CMD_VEL_BODY_BYTES];
        char where[48];
        uint8_t sq = seq++;
        snprintf(where, sizeof where, "%s accepted", edge_name[i]);
        cmd_vel_bits(body, edges[i], edges[i]);
        memset(&cap, 0, sizeof cap);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_ACCEPTED,
                                      send_cmd_vel_raw(body, sizeof body, sq), where);
        expect_single(where);
        expect_ack(0, ARLO_MSG_CMD_VEL, sq);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONE, arlo_modectl_reject_reason(&mc),
                                       "accepted: reject_reason NONE");
        /* An accepted CMD_VEL arms/refreshes the timeout: the stamp
         * moves to the last tick (0 here — no tick since entry). */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pid_cmd_active, "accepted CMD_VEL arms the timeout");
    }
    /* Mixed edge pair (FLT_MAX with -0): also accepted. */
    {
        uint8_t body[ARLO_CMD_VEL_BODY_BYTES];
        cmd_vel_bits(body, C22_FLT_MAX, C22_NEG_ZERO);
        memset(&cap, 0, sizeof cap);
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            ARLO_MODECTL_ACCEPTED, send_cmd_vel_raw(body, sizeof body, 186), "FLT_MAX/-0 accepted");
        expect_ack(0, ARLO_MSG_CMD_VEL, 186);
    }
}

static void test_c22_malformed_in_pid_not_nonfinite(void) {
    /* Malformed body in PID: NACK(BAD_PAYLOAD) but reject_reason is NOT
     * NONFINITE — including a wrong-length body whose bytes carry a
     * non-finite pattern (length check first, guard second). Sequenced
     * right after a real NONFINITE reject so the assertions also prove
     * the per-call reset of reject_reason. */
    uint8_t good_nan[ARLO_CMD_VEL_BODY_BYTES];
    const uint8_t nan7[7] = {0x01, 0x00, 0xC0, 0x7F, 0x00, 0x00, 0x00};
    const uint8_t nan9[9] = {0x01, 0x00, 0xC0, 0x7F, 0x00, 0x00, 0x00, 0x00, 0x00};
    enter_mode(ARLO_MODE_PID);
    /* Reference NONFINITE reject (decodable 8-byte body). */
    cmd_vel_bits(good_nan, C22_SNAN, C22_FINITE_W);
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED,
                                  send_cmd_vel_raw(good_nan, sizeof good_nan, 190), "sNaN reject");
    expect_nack(0, ARLO_MSG_CMD_VEL, 190, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONFINITE, arlo_modectl_reject_reason(&mc),
                                   "reference reject is NONFINITE");
    /* 7-byte body with sNaN bytes: BAD_PAYLOAD, reason reset to NONE. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel_raw(nan7, 7, 191),
                                  "7-byte body in PID");
    expect_single("one response");
    expect_nack(0, ARLO_MSG_CMD_VEL, 191, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONE, arlo_modectl_reject_reason(&mc),
                                   "malformed body is NOT NONFINITE");
    /* 9-byte body with sNaN bytes: same. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel_raw(nan9, 9, 192),
                                  "9-byte body in PID");
    expect_nack(0, ARLO_MSG_CMD_VEL, 192, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONE, arlo_modectl_reject_reason(&mc),
                                   "malformed body is NOT NONFINITE");
    /* NULL body: same verdict. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel_raw(NULL, 0, 193),
                                  "NULL body in PID");
    expect_nack(0, ARLO_MSG_CMD_VEL, 193, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONE, arlo_modectl_reject_reason(&mc),
                                   "malformed body is NOT NONFINITE");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "still PID");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_cmd_active, "no rejects armed the timeout");
}

static void test_c22_deadline_preserved_ramp_held_open(void) {
    /* Valid CMD_VEL at t0, tick to t0+1900, inject a non-finite CMD_VEL
     * (REJECTED), tick at t0+2000: the ramp starts on the ORIGINAL
     * deadline — the reject did not refresh the timer. With the stub
     * configured to report not-complete the ramp stays observable, and
     * rejects DURING the held-open ramp do not cancel it.
     *
     * Spec scenario IDs: S1, S11
     */
    const uint32_t t0 = 10000U;
    uint8_t body[ARLO_CMD_VEL_BODY_BYTES];
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    arlo_modectl_set_ramp_to_zero(&mc, ramp_stub, NULL);
    ramp_holdoff = 100000U; /* stub reports not-complete for the whole test */
    arm_pid_timeout(t0);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(t0, mc.pid_last_cmd_ms, "timeout stamped at t0");
    cmd_vel_bits(body, C22_SNAN, C22_FINITE_W);

    /* Reject at t0+1900: NACK(BAD_PAYLOAD)/NONFINITE, stamp unmoved. */
    arlo_modectl_tick(&mc, t0 + 1900U);
    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel_raw(body, sizeof body, 200),
                                  "non-finite reject at t0+1900");
    expect_single("one response");
    expect_nack(0, ARLO_MSG_CMD_VEL, 200, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONFINITE, arlo_modectl_reject_reason(&mc),
                                   "NONFINITE");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(t0, mc.pid_last_cmd_ms, "reject did not refresh the stamp");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, ramp_calls, "no ramp before the deadline");

    /* t0+2000: the ramp starts on the ORIGINAL deadline. */
    arlo_modectl_tick(&mc, t0 + 2000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, ramp_calls, "ramp starts on the original deadline");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pid_ramping, "ramping");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.cmd_timeout_active, "timeout flag set");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "stays PID while ramping");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.relay_on, "relay stays on during the ramp");

    /* A reject DURING the held-open ramp does not cancel it: still
     * ramping, the ramp keeps running on the next tick, no exit. */
    memset(&cap, 0, sizeof cap);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel_raw(body, sizeof body, 201),
                                  "reject during the ramp");
    expect_nack(0, ARLO_MSG_CMD_VEL, 201, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONFINITE, arlo_modectl_reject_reason(&mc),
                                   "NONFINITE");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pid_ramping, "reject did not cancel the ramp");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "still PID");
    /* Clear the log after the reject's NACK emission so the next
     * assertion sees only what the ramp path itself does. */
    evt_n = 0;
    evt[0] = '\0';
    arlo_modectl_tick(&mc, t0 + 2020U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, ramp_calls, "ramp continues after the reject");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "stub still reports not-complete");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", evt, "no exit while the ramp is held open");
}

static void test_c22_deadline_preserved_null_callback(void) {
    /* Companion case: with NO ramp callback the expiry drops straight to
     * IDLE (documented immediate-completion default) — and still on the
     * ORIGINAL deadline despite the reject at t0+1900.
     *
     * Spec scenario IDs: S1, S11
     */
    uint8_t body[ARLO_CMD_VEL_BODY_BYTES];
    arlo_modectl_set_mode_hooks(&mc, hook_entry, NULL, hook_exit, NULL);
    /* No arlo_modectl_set_ramp_to_zero: NULL callback default. */
    arm_pid_timeout(0U);
    cmd_vel_bits(body, C22_QNAN, C22_NINF);
    arlo_modectl_tick(&mc, 1900U);
    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED, send_cmd_vel_raw(body, sizeof body, 202),
                                  "non-finite reject at 1900");
    expect_nack(0, ARLO_MSG_CMD_VEL, 202, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONFINITE, arlo_modectl_reject_reason(&mc),
                                   "NONFINITE");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "still PID at 1900");
    /* Clear the log after the reject's NACK emission: the exit-hook
     * assertions below must see only the auto-exit. */
    memset(&cap, 0, sizeof cap);
    evt_n = 0;
    evt[0] = '\0';
    /* Original deadline: immediate IDLE on expiry. */
    arlo_modectl_tick(&mc, 2000U);
    expect_idle_outputs("immediate IDLE on the original deadline");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_cmd_active, "timeout disarmed on exit");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("x", evt, "exit hook fired exactly once");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "auto-exit emits nothing");
}

static void test_c22_flood_never_refreshes_or_cancels(void) {
    /* Flood: a non-finite CMD_VEL every 100 ms across the whole deadline
     * window never refreshes the timeout (stamp pinned at the last
     * accepted CMD_VEL) and never cancels it — the ramp starts exactly
     * at the original 2000 ms boundary and runs every tick since,
     * uncancelled by the flood (S11). */
    uint8_t body[ARLO_CMD_VEL_BODY_BYTES];
    uint32_t t;
    unsigned expected_ramp_calls = 0U;
    uint8_t seq = 210;
    arlo_modectl_set_ramp_to_zero(&mc, ramp_stub, NULL);
    ramp_holdoff = 100000U; /* stub reports not-complete for the whole test */
    arm_pid_timeout(0U);
    cmd_vel_bits(body, C22_PINF, C22_NINF);
    for (t = 100U; t <= 2500U; t += 100U) {
        char where[48];
        snprintf(where, sizeof where, "flood frame at %u ms", (unsigned)t);
        arlo_modectl_tick(&mc, t);
        memset(&cap, 0, sizeof cap);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_REJECTED,
                                      send_cmd_vel_raw(body, sizeof body, seq++), where);
        expect_single(where);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODECTL_REJECT_NONFINITE,
                                       arlo_modectl_reject_reason(&mc), where);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, mc.pid_last_cmd_ms, "stamp never refreshed by rejects");
        TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "flood never leaves PID");
        if (t >= 2000U) {
            expected_ramp_calls++;
        }
        TEST_ASSERT_EQUAL_UINT_MESSAGE(expected_ramp_calls, ramp_calls,
                                       "ramp runs from the original deadline, uncancelled");
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pid_ramping, "ramp still held open");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.cmd_timeout_active, "timeout flag still set");
}

static void test_null_safety(void) {
    /* Null arguments are safe no-ops. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_NOT_CONTROL,
                                  arlo_modectl_command(NULL, ARLO_MSG_SET_MODE, 0, NULL, 0),
                                  "null module");
    arlo_modectl_init(NULL, NULL, NULL);
    arlo_modectl_set_mode_hooks(NULL, NULL, NULL, NULL, NULL);
    arlo_modectl_set_ramp_to_zero(NULL, NULL, NULL);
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

/* ---- FSM state invariants (DBC_INVARIANT, "modectl" labels 100..103) ----
 * check_invariants runs at every exit of arlo_modectl_command,
 * arlo_modectl_tick and arlo_modectl_force_idle (after their NULL
 * guards). The state struct is exposed in modectl.h, so violation cases
 * corrupt the fields directly and drive one entry point with an
 * operation that changes nothing (a NOT_CONTROL CFG_SET command, a tick
 * with no window armed, or force_idle from IDLE): the captured fault is
 * the corruption itself, not a side effect of the call. The latches
 * (nvm_error/fw_fault/estop_latched) are deliberately NOT tied to IDLE —
 * the setters record them without forcing IDLE — so they are legal in
 * any mode and never trip the check. */

/* Verdict for the armed call: exactly one modectl/INVARIANT fault with
 * this label; resets the capture so a test can chain cases. */
static void expect_invariant_fault(uint16_t label) {
    arlo_dbc_test_disarm();
    TEST_ASSERT_EQUAL_STRING("modectl", arlo_dbc_test_fault.module);
    arlo_dbc_test_expect((int)DBC_KIND_INVARIANT, label);
    arlo_dbc_test_reset();
}

/* Drive arlo_modectl_command with a NOT_CONTROL CFG_SET frame (no state
 * change, no emit) so the exit check sees exactly the corrupted state. */
static void expect_invariant_via_command(uint16_t label) {
    if (arlo_dbc_test_arm() == 0) {
        arlo_modectl_command(&mc, ARLO_MSG_CFG_SET, 7, NULL, 0);
    }
    expect_invariant_fault(label);
}

static void expect_invariant_via_tick(uint16_t label) {
    if (arlo_dbc_test_arm() == 0) {
        arlo_modectl_tick(&mc, 100U);
    }
    expect_invariant_fault(label);
}

static void expect_invariant_via_force_idle(uint16_t label) {
    if (arlo_dbc_test_arm() == 0) {
        arlo_modectl_force_idle(&mc);
    }
    expect_invariant_fault(label);
}

static void test_invariant_mode_out_of_range(void) {
    /* 100: mode must be one of IDLE/PID/RAW. */
    mc.mode = 3U; /* first unassigned arlo_mode value */
    expect_invariant_via_command(100U);
    mc.mode = 200U;
    expect_invariant_via_command(100U);
}

static void test_invariant_relay_not_matching_mode(void) {
    /* 101: relay closed exactly in the active modes. */
    mc.relay_on = 1U; /* closed while IDLE */
    expect_invariant_via_force_idle(101U);
    mc.relay_on = 0U;
    mc.mode = ARLO_MODE_PID;
    mc.pwm_center = 1U;
    /* open while PID */
    expect_invariant_via_command(101U);
}

static void test_invariant_idle_pwm_off_center(void) {
    /* 102: IDLE implies PWM centered (center flag set, both offsets 0). */
    mc.pwm_l_us = 10; /* off-center offset in IDLE */
    expect_invariant_via_command(102U);
    mc.pwm_l_us = 0;
    mc.pwm_center = 0U; /* center flag dropped while IDLE */
    expect_invariant_via_command(102U);
}

static void test_invariant_settle_hold_pwm(void) {
    /* 103: the settle hold never admits off-center output. Legal mode
     * and relay so only 103 can fire; tick(100) sits inside the 500 ms
     * window (relay_on_ms = 0), so nothing releases the hold first. */
    mc.mode = ARLO_MODE_PID;
    mc.relay_on = 1U;
    mc.settle_hold = 1U;
    mc.pwm_center = 0U;
    mc.pwm_l_us = 5;
    expect_invariant_via_tick(103U);
}

static void test_invariants_checked_by_all_entry_points(void) {
    /* The same corruption trips the check from each public entry point:
     * command, tick and force_idle all end in check_invariants. */
    mc.mode = 200U;
    expect_invariant_via_command(100U);
    expect_invariant_via_tick(100U);
    expect_invariant_via_force_idle(100U);
}

static void test_invariants_quiet_on_legal_transitions(void) {
    /* Every legal transition — including ESTOP in IDLE and the latch
     * setters (which record a latch without forcing IDLE) — passes the
     * exit checks with no fault anywhere. */
    if (arlo_dbc_test_arm() == 0) {
        /* IDLE -> PID: CMD_VEL arms the timeout, one tick inside every
         * window, all latches set while driving (legal: the setters do
         * not force IDLE), then force-IDLE back out. */
        TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_PID, 1));
        TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_ACCEPTED, send_cmd_vel(0.5f, 0.0f, 2));
        arlo_modectl_tick(&mc, 100U);
        arlo_modectl_set_nvm_error(&mc, 1U);
        arlo_modectl_set_fw_fault(&mc, 1U);
        arlo_modectl_set_estop_latched(&mc, 1U);
        arlo_modectl_force_idle(&mc);
        arlo_modectl_set_nvm_error(&mc, 0U);
        arlo_modectl_set_fw_fault(&mc, 0U);
        send_estop_clear(ARLO_ESTOP_CLEAR_MAGIC, 3);
        /* ESTOP in IDLE: latches and stays IDLE-safe, then releases. */
        send_estop(4);
        send_estop_clear(ARLO_ESTOP_CLEAR_MAGIC, 5);
        /* IDLE -> RAW: settle hold blocks the request, releases it when
         * the window elapses, then the watchdog expiry drops to IDLE.
         * RAW entry stamps its timers at last_tick_ms = 100. */
        TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_CONSUMED, send_set_mode(ARLO_MODE_RAW, 6));
        arlo_modectl_tick(&mc, 250U);
        send_raw_motor(100, -100, 7); /* energize; held: settle window */
        arlo_modectl_tick(&mc, 400U);
        send_raw_motor(100, -100, 8);
        arlo_modectl_tick(&mc, 560U);
        send_raw_motor(100, -100, 9);
        arlo_modectl_tick(&mc, 620U); /* settle elapses: PWM applied */
        send_raw_motor(120, 0, 10);
        arlo_modectl_tick(&mc, 900U); /* watchdog expiry -> IDLE */
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none();
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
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
    RUN_CASE(test_s2_raw_arm_then_energize);
    RUN_CASE(test_s2_raw_watchdog_expiry);
    RUN_CASE(test_s2_raw_watchdog_refresh);
    RUN_CASE(test_s2_raw_ping_malformed_no_refresh);
    RUN_CASE(test_s2_raw_late_motor_rejected);
    RUN_CASE(test_s13_settle_hold_blocks_then_releases);
    RUN_CASE(test_s12_estop_raw_pre_arm);
    RUN_CASE(test_raw_malformed_dropped);
    RUN_CASE(test_raw_pwm_clamp_at_ingest);
    RUN_CASE(test_raw_pwm_clamp_boundaries_and_mixed);
    RUN_CASE(test_raw_pwm_clamp_settle_pending_replace);
    RUN_CASE(test_raw_clamp_persistence_after_apply);
    RUN_CASE(test_raw_clamp_persistence_pending_replace);
    RUN_CASE(test_raw_clamp_energize_from_armed);
    RUN_CASE(test_e3c_pid_timeout_ramp_then_idle);
    RUN_CASE(test_e3c_cmd_vel_refreshes_timeout);
    RUN_CASE(test_e3c_no_timeout_outside_pid);
    RUN_CASE(test_e3c_expiry_without_callback_exits);
    RUN_CASE(test_e3c_cmd_vel_during_ramp_cancels);
    RUN_CASE(test_e3c_timeout_state_cleared_on_exit);
    RUN_CASE(test_c22_nonfinite_rejected_in_every_mode);
    RUN_CASE(test_c22_undecodable_outside_pid_stays_wrong_mode);
    RUN_CASE(test_c22_finite_edges_accepted);
    RUN_CASE(test_c22_malformed_in_pid_not_nonfinite);
    RUN_CASE(test_c22_deadline_preserved_ramp_held_open);
    RUN_CASE(test_c22_deadline_preserved_null_callback);
    RUN_CASE(test_c22_flood_never_refreshes_or_cancels);
    RUN_CASE(test_null_safety);
    RUN_CASE(test_invariant_mode_out_of_range);
    RUN_CASE(test_invariant_relay_not_matching_mode);
    RUN_CASE(test_invariant_idle_pwm_off_center);
    RUN_CASE(test_invariant_settle_hold_pwm);
    RUN_CASE(test_invariants_checked_by_all_entry_points);
    RUN_CASE(test_invariants_quiet_on_legal_transitions);
    return (int)UNITY_END();
}
