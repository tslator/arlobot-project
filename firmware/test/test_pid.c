/* test_pid.c — Unity suite for the core PID + accel limiter module
 * (protocol §5.2 PID bullet, §7 pid.* and lim.* keys).
 *
 * Case classes (acceptance criteria):
 *  - §7 gain config applied live (CFG_SET semantics): set_params takes
 *    effect on the next tick without resetting integrator state;
 *    left/right gains are independent.
 *  - §5.2 CMD_VEL clamping at lim.v_max / lim.w_max (target clamped
 *    immediately, applied velocity never exceeds the bound).
 *  - Per-20 ms-sample ramp bounds: the applied v/w move by at most
 *    lim.accel*dt / lim.accel_w*dt per tick — including the CMD_VEL
 *    timeout ramp-to-zero, exercised standalone and end-to-end through
 *    the real modectl seam (arlo_modectl_set_ramp_to_zero bound to
 *    arlo_pid_modectl_ramp_fn: expiry ramps the real limiter one sample
 *    per tick and auto-exits to IDLE exactly when the limiter hits 0).
 *  - Anti-windup: the integral contribution is clamped to the wheel's
 *    saturation bound (default the +-ARLO_PID_CMD_CPS_MAX full
 *    commanded-cps range, per-wheel via
 *    arlo_pid_set_saturation_bound — documented in pid.h), bounding the
 *    unwind after a long saturated error to at most
 *    bound/(ki*|err|*dt) ticks.
 *  - Tick-based stall (sim CFG_SAVE during PID driving): a wall-clock
 *    stall with no calls is indistinguishable from a gap in the call
 *    sequence — the post-stall step is exactly one tick's worth for both
 *    the PID/limiter and the odom integrator (bit-identical to the
 *    uninterrupted run), never a giant jump.
 *  - Live lim.* updates (target re-clamp, smooth ramp down), ramp
 *    cancellation by a fresh CMD_VEL, reset semantics, null safety.
 *  - Output postconditions (DBC_ENSURE, "pid" labels 100/101): a NaN
 *    wheel output is caught at the end of arlo_pid_update (clamp_sym
 *    passes NaN through, and the integrator's int16 cast of a NaN is
 *    undefined), while hostile-but-legal host inputs through the public
 *    API never fire the assert.
 *
 * Plan/decision IDs: B10
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arlobot_codec.h"
#include "dbc.h"
#include "dbc_test_handler.h"
#include "modectl.h"
#include "odom.h"
#include "pid.h"
#include "unity.h"

/* §7 defaults (protocol §7 table): the eight pinned values + the kin.*
 * values the wheel-cps setpoint conversion needs (same kinematics as the
 * reference board: r = 0.0775 m, cpr = 2000 -> k = cpr/(2*pi*r) cps per
 * m/s). */
static const arlo_pid_params_t params_def = {
    /* kp_l */ 2.950f,         /* ki_l */ 2.800f,
    /* kd_l */ 0.525f,
    /* kp_r */ 2.900f,         /* ki_r */ 2.720f,
    /* kd_r */ 0.530f,
    /* track_width */ 0.3968f, /* wheel_radius_m */ 0.0775f,
    /* cpr */ 2000.0f,
};
/* The m/s -> wheel-cps factor the module applies (pid.c uses the same
 * expression and constant, so test expectations are bit-identical). */
#define TEST_TWO_PI 6.283185307179586f
static float cps_per_mps(const arlo_pid_params_t *q) {
    return q->cpr / (TEST_TWO_PI * q->wheel_radius_m);
}
static const arlo_pid_limits_t limits_def = {
    /* v_max */ 1.0f,
    /* w_max */ 3.0f,
    /* accel */ 1.0f,
    /* accel_w */ 3.0f,
};

/* Instantaneous-limiter variant: isolates the PID math from the ramp. */
static const arlo_pid_limits_t limits_instant = {
    /* v_max */ 10.0f,
    /* w_max */ 10.0f,
    /* accel */ 1.0e6f,
    /* accel_w */ 1.0e6f,
};

/* One 20 ms sample of the default accel limits (m/s, rad/s). */
#define STEP_V (1.0f * ARLO_PID_DT_S) /* 0.02f  */
#define STEP_W (3.0f * ARLO_PID_DT_S) /* 0.06f  */
/* Float-accumulation slack for per-sample bound checks. */
#define STEP_EPS (STEP_V * 1.0e-5f)

static arlo_pid_t p;

/* Local float absolute value (keeps the suite free of libm calls). */
static float afabs(float x) {
    return x < 0.0f ? -x : x;
}

/* Quiet NaN by bit pattern (keeps the suite free of libm and of
 * 0.0f/0.0f constant-folding edge cases). */
static float f_nan(void) {
    static const uint32_t nan_bits = 0x7FC00000U;
    float x;
    memcpy(&x, &nan_bits, sizeof x);
    return x;
}

/* +Inf by bit pattern (same rationale as f_nan). */
static float f_inf(void) {
    static const uint32_t inf_bits = 0x7F800000U;
    float x;
    memcpy(&x, &inf_bits, sizeof x);
    return x;
}

void setUp(void) {
    arlo_dbc_test_reset();
    arlo_pid_init(&p, &params_def, &limits_def);
}

void tearDown(void) {}

/* Drive n ticks with fixed wheel measurements. */
static void drive(arlo_pid_t *q, unsigned n, float meas_l, float meas_r) {
    unsigned i;
    for (i = 0; i < n; i++) {
        arlo_pid_update(q, meas_l, meas_r);
    }
}

/* ---- init / state -------------------------------------------------------- */

static void test_init_state(void) {
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(params_def.kp_l, p.params.kp_l, "kp_l copied");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(params_def.kd_r, p.params.kd_r, "kd_r copied");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(params_def.track_width, p.params.track_width, "L copied");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(params_def.wheel_radius_m, p.params.wheel_radius_m, "r copied");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(params_def.cpr, p.params.cpr, "cpr copied");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(limits_def.v_max, p.limits.v_max, "v_max copied");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(limits_def.accel_w, p.limits.accel_w, "accel_w copied");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.target_v, "target_v zero");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.v_cmd, "v_cmd zero");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.w_cmd, "w_cmd zero");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, p.ramping_to_zero, "no ramp armed");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.left.out_cps, "left output zero");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.right.out_cps, "right output zero");
    /* NULL params/limits leave zeros (idle pipeline). */
    arlo_pid_init(&p, NULL, NULL);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.params.kp_l, "null params -> zero gains");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.limits.v_max, "null limits -> zero v_max");
}

/* ---- §5.2 CMD_VEL clamping at lim.v_max / lim.w_max ---------------------- */

static void test_target_clamp(void) {
    arlo_pid_set_target(&p, 5.0f, 5.0f);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1.0f, p.target_v, "v clamped to +lim.v_max");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(3.0f, p.target_w, "w clamped to +lim.w_max");
    arlo_pid_set_target(&p, -5.0f, -5.0f);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(-1.0f, p.target_v, "v clamped to -lim.v_max");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(-3.0f, p.target_w, "w clamped to -lim.w_max");
    arlo_pid_set_target(&p, 0.3f, -0.2f);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.3f, p.target_v, "in-range v passes");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(-0.2f, p.target_w, "in-range w passes");
    /* The applied velocity never crosses the clamp while ramping. */
    arlo_pid_set_target(&p, 100.0f, 100.0f);
    drive(&p, 200, 0.0f, 0.0f);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1.0f, p.v_cmd, "v_cmd lands exactly on v_max");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(3.0f, p.w_cmd, "w_cmd lands exactly on w_max");
}

/* ---- §7 gains applied live (CFG_SET semantics) --------------------------- */

static void test_gains_applied_live(void) {
    arlo_pid_params_t q = params_def;
    /* Isolate the proportional path: ki = kd = 0, instant limiter. */
    q.kp_l = 2.0f;
    q.ki_l = 0.0f;
    q.kd_l = 0.0f;
    q.kp_r = 4.0f;
    q.ki_r = 0.0f;
    q.kd_r = 0.0f;
    q.track_width = 0.0f; /* wheel setpoints == v_cmd converted to cps */
    arlo_pid_init(&p, &q, &limits_instant);
    /* 0.25 m/s keeps every expected output (max kp 6 * sp ~ 6155 cps)
     * strictly below the +-8000 cps output clamp. */
    arlo_pid_set_target(&p, 0.25f, 0.0f);
    arlo_pid_update(&p, 0.0f, 0.0f);
    /* err = 0.25 m/s * k cps on both wheels: out = kp * err, per-wheel
     * gains (sp mirrors the module's setpoint expression exactly). */
    const float sp = 0.25f * cps_per_mps(&q);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(2.0f * sp, p.left.out_cps, "left out = kp_l * err");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(4.0f * sp, p.right.out_cps, "right out = kp_r * err");
    /* CFG_SET mid-drive: kp_l 2 -> 6 takes effect on the very next tick,
     * and the untouched right channel is unchanged. */
    q.kp_l = 6.0f;
    arlo_pid_set_params(&p, &q);
    arlo_pid_update(&p, 0.0f, 0.0f);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(6.0f * sp, p.left.out_cps, "new kp_l applied live");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(4.0f * sp, p.right.out_cps, "right channel untouched");
    /* A gain change does NOT reset the integral: with ki = 1 and a
     * constant err = sp the i_term keeps accumulating from its
     * previous value (step = ki * err * dt cps per tick). */
    q.ki_l = 1.0f;
    arlo_pid_set_params(&p, &q);
    arlo_pid_update(&p, 0.0f, 0.0f);
    float i_before = p.left.i_term;
    TEST_ASSERT_TRUE_MESSAGE(i_before > 0.0f, "integral accumulating");
    arlo_pid_set_params(&p, &q);
    arlo_pid_update(&p, 0.0f, 0.0f);
    TEST_ASSERT_TRUE_MESSAGE(p.left.i_term > i_before, "integral survives set_params");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(i_before + 1.0f * sp * ARLO_PID_DT_S, p.left.i_term,
                                    "one ki*err*dt step per tick");
}

/* ---- per-sample ramp bounds (lim.accel / lim.accel_w per 20 ms) --------- */

static void test_ramp_rate_bounds(void) {
    unsigned i;
    unsigned v_done = 0;
    unsigned w_done = 0;
    float prev_v, prev_w;
    /* Request far beyond the limits: the target clamps, the applied
     * velocity ramps at lim.accel/lim.accel_w per sample. */
    arlo_pid_set_target(&p, 5.0f, 5.0f);
    for (i = 1; i <= 60; i++) {
        prev_v = p.v_cmd;
        prev_w = p.w_cmd;
        arlo_pid_update(&p, 0.0f, 0.0f);
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.v_cmd - prev_v) <= STEP_V + STEP_EPS,
                                 "v step <= lim.accel * dt");
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.w_cmd - prev_w) <= STEP_W + STEP_EPS,
                                 "w step <= lim.accel_w * dt");
        TEST_ASSERT_TRUE_MESSAGE(p.v_cmd <= 1.0f, "v_cmd never exceeds lim.v_max");
        TEST_ASSERT_TRUE_MESSAGE(p.w_cmd <= 3.0f, "w_cmd never exceeds lim.w_max");
        if (p.v_cmd == 1.0f && v_done == 0) {
            v_done = i;
        }
        if (p.w_cmd == 3.0f && w_done == 0) {
            w_done = i;
        }
    }
    /* 1.0 m/s at 1.0 m/s^2 and 3.0 rad/s at 3.0 rad/s^2: 50 samples
     * each, plus/minus a float-rounding sample or two (the snap-to-target
     * can trigger one sample early or late). */
    TEST_ASSERT_TRUE_MESSAGE(v_done >= 49U && v_done <= 52U, "v ramps in ~50 samples");
    TEST_ASSERT_TRUE_MESSAGE(w_done >= 49U && w_done <= 52U, "w ramps in ~50 samples");
    /* A reversal ramps down at the same per-sample bound (no jump). */
    arlo_pid_set_target(&p, -1.0f, 0.0f);
    prev_v = p.v_cmd;
    arlo_pid_update(&p, 0.0f, 0.0f);
    TEST_ASSERT_TRUE_MESSAGE(afabs(p.v_cmd - prev_v) <= STEP_V + STEP_EPS, "reversal ramps");
}

/* ---- anti-windup (integral clamp, documented in pid.h) ------------------- */

static void test_anti_windup(void) {
    arlo_pid_params_t q;
    unsigned i;
    unsigned ticks_to_sign = 0;
    /* Pure-integral channel: kp = kd = 0, instant limiter, stuck wheel
     * (measured 0) against a +1 m/s command: err = k cps forever
     * (k = cpr/(2*pi*r) ~ 4103 cps per m/s), so the i_term step is
     * ki*err*dt = 1*k*0.02 ~ 82 cps/tick. */
    q = params_def;
    q.kp_l = 0.0f;
    q.ki_l = 1.0f;
    q.kd_l = 0.0f;
    q.kp_r = 0.0f;
    q.ki_r = 0.0f;
    q.kd_r = 0.0f;
    q.track_width = 0.0f;
    arlo_pid_init(&p, &q, &limits_instant);
    arlo_pid_set_target(&p, 1.0f, 0.0f);
    for (i = 1; i <= 400; i++) {
        arlo_pid_update(&p, 0.0f, 0.0f);
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.left.i_term) <= ARLO_PID_CMD_CPS_MAX,
                                 "integral clamped to +-CMD_CPS_MAX");
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.left.out_cps) <= ARLO_PID_CMD_CPS_MAX,
                                 "output saturated at +-8000 cps");
    }
    /* Without the clamp the integral would sit at 400*k*0.02 ~ 32800 cps;
     * with it, exactly the full commanded range. */
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(ARLO_PID_CMD_CPS_MAX, p.left.i_term, "clamped at +8000");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(ARLO_PID_CMD_CPS_MAX, p.left.out_cps, "output at +8000");
    /* Error reversal: the bounded integral unwinds at k*0.02 cps/tick and
     * crosses zero after CPS_MAX/(ki*|err|*dt) ~ 97.5 ticks — the
     * documented anti-windup recovery bound, not the 400+ ticks an
     * unclamped integral would need. The output is still positive at tick
     * 97 and first strictly negative at tick 98. */
    arlo_pid_set_target(&p, -1.0f, 0.0f);
    for (i = 1; i <= 101; i++) {
        arlo_pid_update(&p, 0.0f, 0.0f);
        if (p.left.out_cps < 0.0f && ticks_to_sign == 0) {
            ticks_to_sign = i;
        }
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(98U, ticks_to_sign, "sign recovery at the clamped bound");
}

/* ---- per-wheel saturation bound (cal-table top anti-windup) --------------
 * The integrator lowers each wheel's clamp from the 8000 table-domain cap
 * to the loaded cal table's top cps (pid.h anti-windup contract). Same
 * pure-integral channel as test_anti_windup: err = k cps ~ 4103, so the
 * i_term step is ki*err*dt ~ 82 cps/tick. */

static void test_saturation_bound_per_wheel(void) {
    arlo_pid_params_t q;
    unsigned i;
    unsigned l_sign = 0;
    unsigned r_sign = 0;
    /* Left bound 4100 (a realistic captured table top, cal-capture §3),
     * right bound 6000: the clamps are per-side, not one global value. */
    q = params_def;
    q.kp_l = 0.0f;
    q.ki_l = 1.0f;
    q.kd_l = 0.0f;
    q.kp_r = 0.0f;
    q.ki_r = 1.0f;
    q.kd_r = 0.0f;
    q.track_width = 0.0f;
    arlo_pid_init(&p, &q, &limits_instant);
    arlo_pid_set_saturation_bound(&p, 4100.0f, 6000.0f);
    arlo_pid_set_target(&p, 1.0f, 0.0f);
    for (i = 1; i <= 400; i++) {
        arlo_pid_update(&p, 0.0f, 0.0f);
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.left.i_term) <= 4100.0f, "left integral at 4100");
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.left.out_cps) <= 4100.0f, "left output at 4100");
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.right.i_term) <= 6000.0f, "right integral at 6000");
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.right.out_cps) <= 6000.0f, "right output at 6000");
    }
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(4100.0f, p.left.i_term, "left clamped at table top");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(4100.0f, p.left.out_cps, "left output at table top");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(6000.0f, p.right.i_term, "right clamped at its bound");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(6000.0f, p.right.out_cps, "right output at its bound");
    /* Error reversal: each side unwinds at ~82 cps/tick from ITS bound —
     * left crosses zero after ~4100/82 ~ 50 ticks (the 8000 domain cap
     * would need 98, see test_anti_windup), right after ~6000/82 ~ 74.
     * The long saturated error recovers within the per-wheel bound. */
    arlo_pid_set_target(&p, -1.0f, 0.0f);
    for (i = 1; i <= 90; i++) {
        arlo_pid_update(&p, 0.0f, 0.0f);
        if (p.left.out_cps < 0.0f && l_sign == 0) {
            l_sign = i;
        }
        if (p.right.out_cps < 0.0f && r_sign == 0) {
            r_sign = i;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(l_sign >= 49U && l_sign <= 51U, "left sign recovery ~50 ticks");
    TEST_ASSERT_TRUE_MESSAGE(r_sign >= 73U && r_sign <= 75U, "right sign recovery ~74 ticks");
}

static void test_saturation_bound_defaults(void) {
    /* Default-bound regression (no table loaded): a fresh init leaves
     * sat_bound unset (0) and the step behaves exactly as before — the
     * existing test_anti_windup pins the unchanged 8000 clamp. */
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.left.sat_bound, "init leaves the bound unset");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.right.sat_bound, "init leaves the bound unset");
    /* Out-of-band setter values fall back to the domain cap: 0, negative,
     * NaN, +inf and above-cap all become 8000; the cap itself stays. */
    arlo_pid_set_saturation_bound(&p, 0.0f, -4100.0f);
    TEST_ASSERT_EQUAL_FLOAT(ARLO_PID_CMD_CPS_MAX, p.left.sat_bound);
    TEST_ASSERT_EQUAL_FLOAT(ARLO_PID_CMD_CPS_MAX, p.right.sat_bound);
    arlo_pid_set_saturation_bound(&p, f_nan(), f_inf());
    TEST_ASSERT_EQUAL_FLOAT(ARLO_PID_CMD_CPS_MAX, p.left.sat_bound);
    TEST_ASSERT_EQUAL_FLOAT(ARLO_PID_CMD_CPS_MAX, p.right.sat_bound);
    arlo_pid_set_saturation_bound(&p, 9000.0f, ARLO_PID_CMD_CPS_MAX);
    TEST_ASSERT_EQUAL_FLOAT(ARLO_PID_CMD_CPS_MAX, p.left.sat_bound);
    TEST_ASSERT_EQUAL_FLOAT(ARLO_PID_CMD_CPS_MAX, p.right.sat_bound);
    /* A real bound survives a mode-exit reset (the table stays loaded,
     * the bound is configuration, not drive state). */
    arlo_pid_set_saturation_bound(&p, 4100.0f, 4200.0f);
    arlo_pid_reset(&p);
    TEST_ASSERT_EQUAL_FLOAT(4100.0f, p.left.sat_bound);
    TEST_ASSERT_EQUAL_FLOAT(4200.0f, p.right.sat_bound);
    /* NULL safety. */
    arlo_pid_set_saturation_bound(NULL, 4100.0f, 4100.0f);
}

/* ---- CMD_VEL timeout ramp-to-zero through the limiter -------------------- */

static void test_ramp_to_zero_bounds(void) {
    unsigned i;
    unsigned calls = 0;
    int done = 0;
    float prev_v, prev_w, v_after_ramp;
    /* Drive up to the full limits first (v_cmd = 1.0, w_cmd = 3.0). */
    arlo_pid_set_target(&p, 1.0f, 3.0f);
    drive(&p, 60, 0.0f, 0.0f);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1.0f, p.v_cmd, "at v_max");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(3.0f, p.w_cmd, "at w_max");
    /* Simulate the modectl contract: the ramp callback runs once per
     * tick and the control loop calls update() in the same tick. The
     * limiter must advance exactly one sample per tick — update() must
     * NOT advance it while the ramp owns it. */
    while (!done && calls < 70U) {
        calls++;
        prev_v = p.v_cmd;
        prev_w = p.w_cmd;
        done = arlo_pid_ramp_to_zero(&p);
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.v_cmd - prev_v) <= STEP_V + STEP_EPS,
                                 "timeout ramp v step <= lim.accel * dt");
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.w_cmd - prev_w) <= STEP_W + STEP_EPS,
                                 "timeout ramp w step <= lim.accel_w * dt");
        v_after_ramp = p.v_cmd;
        arlo_pid_update(&p, 0.0f, 0.0f);
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(v_after_ramp, p.v_cmd,
                                        "update does not double-advance the ramp");
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, done, "ramp completes");
    TEST_ASSERT_TRUE_MESSAGE(calls >= 49U && calls <= 52U, "ramp takes ~50 samples");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.v_cmd, "v_cmd exactly zero");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.w_cmd, "w_cmd exactly zero");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, p.ramping_to_zero, "ramp stays armed after completion");
    /* Further calls on a zeroed limiter keep reporting completion. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, arlo_pid_ramp_to_zero(&p), "stays complete");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.v_cmd, "stays zero");
    /* A fresh CMD_VEL cancels the ramp and the pipeline drives again. */
    arlo_pid_set_target(&p, 0.5f, 0.0f);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, p.ramping_to_zero, "set_target cancels the ramp");
    for (i = 0; i < 5; i++) {
        prev_v = p.v_cmd;
        arlo_pid_update(&p, 0.0f, 0.0f);
        TEST_ASSERT_TRUE_MESSAGE(p.v_cmd > prev_v, "driving again after the cancel");
    }
}

/* ---- the real limiter behind the modectl ramp-to-zero seam ------------
 *
 * Spec scenario IDs: S1
 */

static arlo_modectl_t mc;

/* Drive modectl through an encoded SET_MODE(PID) command (seq 10) — the
 * realistic entry path into PID mode. */
static arlo_modectl_result_t mc_set_mode_pid(void) {
    arlo_set_mode_fields_t f;
    uint8_t body[ARLO_SET_MODE_BODY_BYTES];
    size_t n = 0;
    f.mode = ARLO_MODE_PID;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_set_mode_encode(&f, body, sizeof body, &n),
                                  "set_mode_encode");
    return arlo_modectl_command(&mc, ARLO_MSG_SET_MODE, 10U, body, n);
}

/* Drive modectl through an encoded CMD_VEL command (seq 11) — the
 * realistic entry path that starts the limiter ramping. */
static arlo_modectl_result_t mc_cmd_vel(float v, float w) {
    arlo_cmd_vel_fields_t f;
    uint8_t body[ARLO_CMD_VEL_BODY_BYTES];
    size_t n = 0;
    f.v_m_s = v;
    f.w_rad_s = w;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_cmd_vel_encode(&f, body, sizeof body, &n),
                                  "cmd_vel_encode");
    return arlo_modectl_command(&mc, ARLO_MSG_CMD_VEL, 11U, body, n);
}

static void test_modectl_seam_timeout_ramps_real_limiter(void) {
    /* Compile-time contract: the adapter has exactly the
     * arlo_modectl_ramp_fn signature, so the integrator binds it
     * directly — the real limiter replaces the earlier stub. */
    arlo_modectl_ramp_fn fn = arlo_pid_modectl_ramp_fn;
    (void)fn;
    arlo_modectl_init(&mc, NULL, NULL); /* pure state machine */
    arlo_modectl_set_ramp_to_zero(&mc, arlo_pid_modectl_ramp_fn, &p);
    arlo_modectl_tick(&mc, 0U);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, mc_set_mode_pid(), "enter PID");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_ACCEPTED, mc_cmd_vel(0.5f, 0.0f), "CMD_VEL");
    arlo_pid_set_target(&p, 0.5f, 0.0f); /* the dispatcher's effect */
    /* Drive 10 ticks (t = 20..200): the limiter ramps toward 0.5 m/s. */
    for (uint32_t t = 20U; t <= 200U; t += 20U) {
        arlo_modectl_tick(&mc, t);
        arlo_pid_update(&p, 0.0f, 0.0f);
    }
    TEST_ASSERT_TRUE_MESSAGE(p.v_cmd > 0.19f && p.v_cmd < 0.21f, "ramped to ~0.2 m/s");
    /* The timeout is stamped at the tick current when the CMD_VEL
     * arrived (t = 0): nothing fires before 2000 ms. */
    arlo_modectl_tick(&mc, 1999U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "1999 ms: still PID");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_ramping, "no ramp yet");
    /* Expiry: modectl starts the ramp and calls the adapter once in the
     * same tick — the real limiter takes one sample down. */
    arlo_modectl_tick(&mc, 2000U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, mc.mode, "stays PID while ramping");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.pid_ramping, "ramp started");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, mc.cmd_timeout_active, "STATUS flag set");
    TEST_ASSERT_TRUE_MESSAGE(p.v_cmd < 0.19f, "limiter ramped one sample");
    /* One sample per tick (modectl callback + control-loop update in
     * the same tick must not double-advance) until the limiter hits
     * zero, then modectl auto-exits to IDLE exactly once. */
    {
        uint32_t t = 2000U;
        unsigned ramp_ticks = 1U;
        float prev;
        while (mc.mode == ARLO_MODE_PID) {
            t += 20U;
            prev = p.v_cmd;
            arlo_modectl_tick(&mc, t);
            arlo_pid_update(&p, 0.0f, 0.0f);
            TEST_ASSERT_TRUE_MESSAGE(afabs(p.v_cmd - prev) <= STEP_V + STEP_EPS,
                                     "timeout ramp <= lim.accel * dt per tick");
            ramp_ticks++;
            TEST_ASSERT_TRUE_MESSAGE(ramp_ticks < 20U, "ramp terminates");
        }
        /* ~0.18 m/s left at expiry: ~9-10 samples at 0.02 m/s/tick. */
        TEST_ASSERT_TRUE_MESSAGE(ramp_ticks >= 9U && ramp_ticks <= 12U, "ramp length");
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_IDLE, mc.mode, "exited after the ramp");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.v_cmd, "commanded v reached zero");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.w_cmd, "commanded w reached zero");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_ramping, "ramp flag cleared on exit");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.cmd_timeout_active, "timeout flag cleared");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, mc.pid_cmd_active, "timeout disarmed");
    /* Exactly-once: later ticks find nothing to do. */
    arlo_modectl_tick(&mc, 99999U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_IDLE, mc.mode, "stays IDLE");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.v_cmd, "stays zero");
    /* Integrator mode-exit housekeeping: reset zeroes the drive state
     * and keeps the tuned gains/limits. */
    arlo_pid_reset(&p);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, p.ramping_to_zero, "reset clears the ramp flag");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.left.i_term, "reset zeroes the integral");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, p.left.out_cps, "reset zeroes the output");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(params_def.kp_l, p.params.kp_l, "reset keeps gains");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(limits_def.v_max, p.limits.v_max, "reset keeps limits");
}

/* ---- CFG_SAVE stall during PID driving (tick-based) ---------------------- */

/* A wall-clock stall (a 120-200 ms NVRAM CFG_SAVE commit) means the 50 Hz
 * task is not called for those ticks; per the frozen skipped-tick
 * convention a skipped tick is a zero-count tick, so the call sequence
 * simply has a gap. Both modules read no clock, so the stalled run must
 * be bit-identical to the uninterrupted run at the same call count:
 * every post-stall step is exactly one tick's worth — never a giant
 * jump in the limiter, the integral, or the odometry pose.
 *
 * Plan/decision IDs: B10
 */
static void test_stall_cfg_save_no_jump(void) {
    arlo_pid_t a;
    arlo_pid_t b;
    arlo_odom_t oa;
    arlo_odom_t ob;
    const arlo_odom_params_t op = {/* r */ 0.0775f, /* L */ 0.3968f, /* cpr */ 2000.0f};
    int32_t l = 0, r = 0;
    unsigned i;
    /* Snapshot of the uninterrupted run at call 51 (the stalled run's
     * first post-stall call must match it exactly). */
    float s_v, s_w, s_il, s_ol, s_or, s_x, s_y, s_th;
    float pre_v, pre_x;
    arlo_pid_init(&a, &params_def, &limits_def);
    arlo_pid_init(&b, &params_def, &limits_def);
    arlo_odom_init(&oa, &op);
    arlo_odom_init(&ob, &op);
    arlo_pid_set_target(&a, 0.8f, 0.4f);
    arlo_pid_set_target(&b, 0.8f, 0.4f);
    for (i = 1; i <= 90U; i++) {
        l += 10;
        r += 12;
        arlo_pid_update(&a, 0.3f, 0.35f);
        arlo_odom_update(&oa, l, r);
        if (i == 51U) {
            s_v = a.v_cmd;
            s_w = a.w_cmd;
            s_il = a.left.i_term;
            s_ol = a.left.out_cps;
            s_or = a.right.out_cps;
            s_x = oa.x;
            s_y = oa.y;
            s_th = oa.theta;
        }
    }
    /* Stalled run: 50 normal ticks... */
    l = 0;
    r = 0;
    for (i = 1; i <= 50U; i++) {
        l += 10;
        r += 12;
        arlo_pid_update(&b, 0.3f, 0.35f);
        arlo_odom_update(&ob, l, r);
    }
    pre_v = b.v_cmd;
    pre_x = ob.x;
    /* ...a 200 ms CFG_SAVE stall (10 nominal ticks, no calls at all:
     * the modules never see the wall clock)... */
    /* ...then the first post-stall tick: at most one tick's worth. */
    l += 10;
    r += 12;
    arlo_pid_update(&b, 0.3f, 0.35f);
    arlo_odom_update(&ob, l, r);
    TEST_ASSERT_TRUE_MESSAGE(afabs(b.v_cmd - pre_v) <= STEP_V + STEP_EPS,
                             "limiter moves one sample after the stall");
    TEST_ASSERT_TRUE_MESSAGE(afabs(ob.x - pre_x) < 0.003f,
                             "odom moves one tick's worth after the stall");
    /* Exactly one tick's worth: bit-identical to the uninterrupted run
     * at the same call count (no wall-clock term anywhere). */
    TEST_ASSERT_EQUAL_FLOAT(s_v, b.v_cmd);
    TEST_ASSERT_EQUAL_FLOAT(s_w, b.w_cmd);
    TEST_ASSERT_EQUAL_FLOAT(s_il, b.left.i_term);
    TEST_ASSERT_EQUAL_FLOAT(s_ol, b.left.out_cps);
    TEST_ASSERT_EQUAL_FLOAT(s_or, b.right.out_cps);
    TEST_ASSERT_EQUAL_FLOAT(s_x, ob.x);
    TEST_ASSERT_EQUAL_FLOAT(s_y, ob.y);
    TEST_ASSERT_EQUAL_FLOAT(s_th, ob.theta);
    /* Resume for the remaining 39 ticks: final states identical. */
    for (i = 1; i <= 39U; i++) {
        l += 10;
        r += 12;
        arlo_pid_update(&b, 0.3f, 0.35f);
        arlo_odom_update(&ob, l, r);
    }
    TEST_ASSERT_EQUAL_FLOAT(a.v_cmd, b.v_cmd);
    TEST_ASSERT_EQUAL_FLOAT(a.w_cmd, b.w_cmd);
    TEST_ASSERT_EQUAL_FLOAT(a.left.i_term, b.left.i_term);
    TEST_ASSERT_EQUAL_FLOAT(a.right.i_term, b.right.i_term);
    TEST_ASSERT_EQUAL_FLOAT(a.left.out_cps, b.left.out_cps);
    TEST_ASSERT_EQUAL_FLOAT(a.right.out_cps, b.right.out_cps);
    TEST_ASSERT_EQUAL_FLOAT(oa.x, ob.x);
    TEST_ASSERT_EQUAL_FLOAT(oa.y, ob.y);
    TEST_ASSERT_EQUAL_FLOAT(oa.theta, ob.theta);
}

/* ---- live lim.* updates (CFG_SET semantics) ------------------------------- */

static void test_limits_applied_live(void) {
    arlo_pid_limits_t lim = limits_def;
    unsigned i;
    float prev;
    /* Drive to the full v/w limits first. */
    arlo_pid_set_target(&p, 1.0f, 3.0f);
    drive(&p, 60, 0.0f, 0.0f);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1.0f, p.v_cmd, "at v_max");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(3.0f, p.w_cmd, "at w_max");
    /* CFG_SET lowers lim.v_max to 0.4 (accel 0.5) and lim.w_max to 1.5:
     * the stored target re-clamps at once, the applied velocity is NOT
     * jumped and ramps down at the new per-sample bound. */
    lim.v_max = 0.4f;
    lim.accel = 0.5f;
    lim.w_max = 1.5f;
    arlo_pid_set_limits(&p, &lim);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.4f, p.target_v, "target re-clamped to new v_max");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1.5f, p.target_w, "target re-clamped to new w_max");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1.0f, p.v_cmd, "applied v not jumped");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(3.0f, p.w_cmd, "applied w not jumped");
    for (i = 0; i < 70U; i++) {
        prev = p.v_cmd;
        arlo_pid_update(&p, 0.0f, 0.0f);
        TEST_ASSERT_TRUE_MESSAGE(afabs(p.v_cmd - prev) <= 0.5f * ARLO_PID_DT_S + STEP_EPS,
                                 "ramp-down obeys the new lim.accel");
    }
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.4f, p.v_cmd, "settles at the new v_max");
    TEST_ASSERT_TRUE_MESSAGE(p.w_cmd >= 1.5f, "w ramps down, never below the new max");
}

/* ---- null safety ---------------------------------------------------------- */

static void test_null_safety(void) {
    arlo_pid_init(NULL, &params_def, &limits_def);
    arlo_pid_set_params(NULL, &params_def);
    arlo_pid_set_limits(NULL, &limits_def);
    arlo_pid_set_target(NULL, 1.0f, 1.0f);
    arlo_pid_update(NULL, 0.0f, 0.0f);
    arlo_pid_reset(NULL);
    /* NULL module / NULL user complete the ramp immediately (the safe
     * modectl default semantics). */
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, arlo_pid_ramp_to_zero(NULL), "null ramps complete");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, arlo_pid_modectl_ramp_fn(NULL), "adapter null-safe");
    /* NULL setter arguments are no-ops on a live module. */
    arlo_pid_set_params(&p, NULL);
    arlo_pid_set_limits(&p, NULL);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(params_def.kp_l, p.params.kp_l, "params untouched");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(limits_def.v_max, p.limits.v_max, "limits untouched");
}

/* ---- output postconditions (DBC_ENSURE, "pid" labels 100/101) -----------
 * arlo_pid_update ends with one ensure per wheel: out_cps is finite and
 * within +-ARLO_PID_CMD_CPS_MAX (the full commanded-cps range the
 * integrator casts to int16_t). clamp_sym saturates every finite value
 * but passes NaN through, so the violation cases inject NaN upstream of
 * the clamp (a corrupted i_term or derivative state — the same anomaly
 * the contract exists to catch) and show the ensure fires from the
 * update. NaN in the limiter is absorbed by approach() (a NaN distance
 * snaps to the target), pinned as a quiet case.
 * Out-of-range finite outputs are unreachable by construction (clamp_sym
 * saturates them), so the robustness half pins that huge/inf state is
 * clamped back inside the bound without firing the assert. */

/* Verdict for the armed call: exactly one pid/ENSURE fault with this
 * label; resets the capture so a test can chain cases. */
static void expect_pid_ensure(uint16_t label) {
    arlo_dbc_test_disarm();
    TEST_ASSERT_EQUAL_STRING("pid", arlo_dbc_test_fault.module);
    arlo_dbc_test_expect((int)DBC_KIND_ENSURE, label);
    arlo_dbc_test_reset();
}

static void test_dbc_nan_left_output_caught(void) {
    /* 100: a NaN i_term survives clamp_sym (NaN fails every comparison),
     * so the NaN output is caught before the caller can cast it. */
    p.left.i_term = f_nan();
    if (arlo_dbc_test_arm() == 0) {
        arlo_pid_update(&p, 0.0f, 0.0f);
    }
    expect_pid_ensure(100U);
}

static void test_dbc_nan_right_output_caught(void) {
    /* 101: the right-wheel check is independent of the left. */
    p.right.i_term = f_nan();
    if (arlo_dbc_test_arm() == 0) {
        arlo_pid_update(&p, 0.0f, 0.0f);
    }
    expect_pid_ensure(101U);
}

static void test_dbc_nan_derivative_state_caught(void) {
    /* 100: NaN in the stored previous error propagates through d_term
     * into the left output (clamp_sym passes it through) and is caught.
     * primed must be set: an unprimed wheel overwrites prev_err with the
     * current error before the derivative is taken (no-kick rule). */
    p.left.primed = 1U;
    p.left.prev_err = f_nan();
    if (arlo_dbc_test_arm() == 0) {
        arlo_pid_update(&p, 0.0f, 0.0f);
    }
    expect_pid_ensure(100U);
    /* 101: the same anomaly on the right channel. */
    p.right.primed = 1U;
    p.right.prev_err = f_nan();
    if (arlo_dbc_test_arm() == 0) {
        arlo_pid_update(&p, 0.0f, 0.0f);
    }
    expect_pid_ensure(101U);
}

static void test_dbc_nan_limiter_absorbed_by_ramp(void) {
    /* NaN in the applied velocity is sanitized by the ramp itself:
     * approach() sees a NaN distance (fails both comparisons) and snaps
     * to the target, so no NaN reaches the wheel PIDs and the output
     * postconditions stay quiet. */
    if (arlo_dbc_test_arm() == 0) {
        p.v_cmd = f_nan();
        p.w_cmd = f_nan();
        arlo_pid_update(&p, 0.0f, 0.0f);
        TEST_ASSERT_EQUAL_FLOAT(0.0f, p.v_cmd);
        TEST_ASSERT_EQUAL_FLOAT(0.0f, p.w_cmd);
        TEST_ASSERT_EQUAL_FLOAT(0.0f, p.left.out_cps);
        TEST_ASSERT_EQUAL_FLOAT(0.0f, p.right.out_cps);
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none();
}

static void test_dbc_huge_and_inf_state_clamped_not_fired(void) {
    /* Every finite (and infinite) anomaly is saturated back inside the
     * bound by clamp_sym, so the postconditions stay quiet: the bound
     * half of the ensure is defense in depth, not a routine tripwire. */
    if (arlo_dbc_test_arm() == 0) {
        p.left.i_term = 1.0e30f;
        p.right.i_term = -1.0e30f;
        arlo_pid_update(&p, 0.0f, 0.0f);
        TEST_ASSERT_TRUE(afabs(p.left.out_cps) <= ARLO_PID_CMD_CPS_MAX);
        TEST_ASSERT_TRUE(afabs(p.right.out_cps) <= ARLO_PID_CMD_CPS_MAX);
        /* ±inf i_term: the ki*err*dt step keeps it infinite, and
         * clamp_sym saturates inf to exactly the bound. */
        p.left.i_term = f_inf();
        p.right.i_term = -f_inf();
        arlo_pid_update(&p, 0.0f, 0.0f);
        TEST_ASSERT_EQUAL_FLOAT(ARLO_PID_CMD_CPS_MAX, p.left.i_term);
        TEST_ASSERT_EQUAL_FLOAT(-ARLO_PID_CMD_CPS_MAX, p.right.i_term);
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none();
}

static void test_dbc_hostile_host_input_never_fires(void) {
    /* No host input can trigger the assert: huge finite CMD_VEL words
     * (modectl's C22 guard rejects only non-finite f32s, so any finite
     * value can reach the dispatcher — the lim clamp absorbs them),
     * gains at the ROM ceiling [0,100], kinematics at both bound
     * extremes (and broken values the setpoint guard zeroes), limits at
     * their ROM bounds, encoder-domain measurements at the int32-delta
     * ceiling, live limit changes, a negative accel (out-of-band
     * config: approach freezes), and the timeout ramp. */
    arlo_pid_params_t q;
    arlo_pid_limits_t lim;
    unsigned i;
    if (arlo_dbc_test_arm() == 0) {
        q = params_def;
        q.kp_l = q.ki_l = q.kd_l = 100.0f;
        q.kp_r = q.ki_r = q.kd_r = 100.0f;
        lim.v_max = 2.0f;
        lim.w_max = 6.0f;
        lim.accel = 20.0f;
        lim.accel_w = 40.0f;
        arlo_pid_init(&p, &q, &lim);
        /* Huge finite CMD_VEL: the target clamps to +-v_max/+-w_max. */
        arlo_pid_set_target(&p, 3.4e38f, -3.4e38f);
        /* Worst-case legal kinematics: k = cpr/(2*pi*r) at its max
         * (cpr 10000, r 0.01) and the widest legal track. */
        q.wheel_radius_m = 0.01f;
        q.cpr = 10000.0f;
        q.track_width = 2.0f;
        arlo_pid_set_params(&p, &q);
        /* Measurements at the encoder-domain ceiling (int32 delta over
         * one 20 ms tick ~ 1.07e11 cps), alternating sign so err and
         * d_term swing at maximum amplitude every tick. */
        for (i = 0; i < 50U; i++) {
            arlo_pid_update(&p, 1.0e11f, -1.0e11f);
            arlo_pid_update(&p, -1.0e11f, 1.0e11f);
        }
        /* Broken kinematics: the guard forces both setpoints to 0. */
        q.wheel_radius_m = 0.0f;
        arlo_pid_set_params(&p, &q);
        arlo_pid_update(&p, 0.0f, 0.0f);
        q.cpr = -1.0f;
        arlo_pid_set_params(&p, &q);
        arlo_pid_update(&p, 0.0f, 0.0f);
        /* Out-of-band negative accel (freezes the limiter) and a live
         * limit drop mid-drive, then the timeout ramp to zero. */
        lim.accel = -1.0f;
        lim.accel_w = -1.0f;
        arlo_pid_set_limits(&p, &lim);
        for (i = 0; i < 10U; i++) {
            arlo_pid_update(&p, 5.0e10f, -5.0e10f);
        }
        lim.accel = 0.05f;
        lim.accel_w = 0.05f;
        lim.v_max = 0.0f;
        lim.w_max = 0.0f;
        arlo_pid_set_limits(&p, &lim);
        while (!arlo_pid_ramp_to_zero(&p)) {
            arlo_pid_update(&p, 0.0f, 0.0f);
        }
        arlo_pid_reset(&p);
        arlo_pid_update(&p, 0.0f, 0.0f);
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
    RUN_CASE(test_target_clamp);
    RUN_CASE(test_gains_applied_live);
    RUN_CASE(test_ramp_rate_bounds);
    RUN_CASE(test_anti_windup);
    RUN_CASE(test_saturation_bound_per_wheel);
    RUN_CASE(test_saturation_bound_defaults);
    RUN_CASE(test_ramp_to_zero_bounds);
    RUN_CASE(test_modectl_seam_timeout_ramps_real_limiter);
    RUN_CASE(test_stall_cfg_save_no_jump);
    RUN_CASE(test_limits_applied_live);
    RUN_CASE(test_null_safety);
    RUN_CASE(test_dbc_nan_left_output_caught);
    RUN_CASE(test_dbc_nan_right_output_caught);
    RUN_CASE(test_dbc_nan_derivative_state_caught);
    RUN_CASE(test_dbc_nan_limiter_absorbed_by_ramp);
    RUN_CASE(test_dbc_huge_and_inf_state_clamped_not_fired);
    RUN_CASE(test_dbc_hostile_host_input_never_fires);
    return (int)UNITY_END();
}
