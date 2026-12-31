/* pid.c — two-wheel PID + accel limiter core module (protocol
 * §5.2 PID bullet, §7 pid.* and lim.* keys, repo-plan
 * B10 fixed dt). See pid.h for the full contract: fixed 20 ms samples
 * only (no clock reads), immediate lim clamp on the target with a
 * per-sample accel ramp on the applied velocity, the chassis -> wheel-cps
 * setpoint conversion (§4.1(3) inverse), per-wheel discrete PID with a
 * per-wheel anti-windup integral clamp, and the ramp-to-zero limiter behind
 * arlo_modectl_set_ramp_to_zero (adapter: arlo_pid_modectl_ramp_fn).
 *
 * Pure C11: no libc beyond stddef (NULL), no libm (decision A6), no port
 * access (mcu-firmware.md pid.c row).
 */
#include "pid.h"
#include "dbc.h"

#include <stddef.h>

DBC_MODULE_NAME("pid") // note: no trailing semicolon

/* DBC label registry (core/dbc.h label policy; unique, never reused):
 *  100 left wheel out_cps is finite and within +-ARLO_PID_CMD_CPS_MAX
 *  101 right wheel out_cps is finite and within +-ARLO_PID_CMD_CPS_MAX */

/* 2*pi without libm (decision A6): the m/s -> wheel-cps factor
 * k = cpr/(2*pi*r) in arlo_pid_update. */
#define PID_TWO_PI 6.283185307179586f

/* Move cur toward target by at most max_step; lands exactly on target
 * when within reach (so ramp completion can be tested with == 0). A
 * negative max_step (out-of-band config) freezes the value. */
static float approach(float cur, float target, float max_step) {
    float d;
    if (max_step < 0.0f) {
        max_step = 0.0f;
    }
    d = target - cur;
    if (d > max_step) {
        return cur + max_step;
    }
    if (d < -max_step) {
        return cur - max_step;
    }
    return target;
}

/* Clamp x to [-limit, +limit]. */
static float clamp_sym(float x, float limit) {
    if (x > limit) {
        return limit;
    }
    if (x < -limit) {
        return -limit;
    }
    return x;
}

/* Finite test without libm (decision A6): NaN != itself, and among
 * non-NaN values only 0 and +-Inf satisfy x + x == x (inf + inf == inf,
 * and no finite nonzero float does). Used by the output postconditions
 * in arlo_pid_update: clamp_sym alone cannot reject NaN because NaN
 * fails every comparison and passes straight through it. */
static int pid_finite(float x) {
    return x == x && (x == 0.0f || x + x != x);
}

/* Output postcondition predicate: finite (rejects NaN, which clamp_sym
 * passes through) and within the full commanded-cps range. */
static int pid_output_ok(float out_cps) {
    return pid_finite(out_cps) && out_cps <= ARLO_PID_CMD_CPS_MAX &&
           out_cps >= -ARLO_PID_CMD_CPS_MAX;
}

/* One wheel PID step (see pid.h): P + clamped I + D on the cps error,
 * saturated to the wheel's saturation bound. The bound is the loaded
 * cal table's top cps (set by the integrator via
 * arlo_pid_set_saturation_bound); a wheel that was never given one
 * (zero-initialized state, or an out-of-band stored value) uses the
 * full +-ARLO_PID_CMD_CPS_MAX domain cap. NaN fails both comparisons
 * and lands on the default. */
static void pid_step(arlo_pid_wheel_t *w, float kp, float ki, float kd) {
    float d_term;
    float out;
    float lim = (w->sat_bound > 0.0f && w->sat_bound <= ARLO_PID_CMD_CPS_MAX)
                    ? w->sat_bound
                    : ARLO_PID_CMD_CPS_MAX;

    w->err = w->setpoint - w->input;
    if (!w->primed) {
        /* First tick after init/reset: no previous error, so the
         * derivative contributes nothing instead of kicking. */
        w->prev_err = w->err;
        w->primed = 1U;
    }
    /* Integral with anti-windup clamp (pid.h): the ki*err*dt step is
     * applied, then i_term is clamped to +-sat_bound so the integral
     * alone can never demand more than the wheel can deliver. */
    w->i_term = clamp_sym(w->i_term + ki * w->err * ARLO_PID_DT_S, lim);
    d_term = kd * (w->err - w->prev_err) / ARLO_PID_DT_S;
    w->prev_err = w->err;
    out = clamp_sym(kp * w->err + w->i_term + d_term, lim);
    w->out_cps = out;
}

void arlo_pid_init(arlo_pid_t *p, const arlo_pid_params_t *params,
                   const arlo_pid_limits_t *limits) {
    if (p == NULL) {
        return;
    }
    *p = (arlo_pid_t){0};
    if (params != NULL) {
        p->params = *params;
    }
    if (limits != NULL) {
        p->limits = *limits;
    }
}

void arlo_pid_set_params(arlo_pid_t *p, const arlo_pid_params_t *params) {
    if (p == NULL || params == NULL) {
        return;
    }
    p->params = *params;
}

void arlo_pid_set_limits(arlo_pid_t *p, const arlo_pid_limits_t *limits) {
    if (p == NULL || limits == NULL) {
        return;
    }
    p->limits = *limits;
    /* Live limit change (§7 CFG_SET): the stored target re-clamps to the
     * new bounds at once; the applied v_cmd/w_cmd follow through the new
     * per-sample accel limits on the next updates (never a jump). */
    p->target_v = clamp_sym(p->target_v, p->limits.v_max);
    p->target_w = clamp_sym(p->target_w, p->limits.w_max);
}

/* Effective per-wheel bound: keep a sane positive value at or below the
 * table-domain cap; anything else (0 = never set, negative, NaN/inf,
 * above the cap) falls back to the default full-domain bound. NaN fails
 * every comparison, so it lands on the default. */
static float sanitize_bound(float bound) {
    if (bound > 0.0f && bound <= ARLO_PID_CMD_CPS_MAX) {
        return bound;
    }
    return ARLO_PID_CMD_CPS_MAX;
}

void arlo_pid_set_saturation_bound(arlo_pid_t *p, float bound_l, float bound_r) {
    if (p == NULL) {
        return;
    }
    p->left.sat_bound = sanitize_bound(bound_l);
    p->right.sat_bound = sanitize_bound(bound_r);
}

void arlo_pid_set_target(arlo_pid_t *p, float v, float w) {
    if (p == NULL) {
        return;
    }
    /* §5.2: CMD_VEL clamped to lim.v_max / lim.w_max (immediately, on
     * the target — the applied velocity only ramps). A fresh CMD_VEL
     * cancels the timeout ramp (modectl cancels its side too). */
    p->target_v = clamp_sym(v, p->limits.v_max);
    p->target_w = clamp_sym(w, p->limits.w_max);
    p->ramping_to_zero = 0U;
}

void arlo_pid_update(arlo_pid_t *p, float meas_l, float meas_r) {
    float half_track;

    if (p == NULL) {
        return;
    }
    /* Limiter step: one sample toward the target. While the timeout
     * ramp owns the limiter (ramping_to_zero), arlo_pid_ramp_to_zero is
     * the sole per-tick advancer — advancing here too would double the
     * ramp rate past lim.accel. */
    if (!p->ramping_to_zero) {
        p->v_cmd = approach(p->v_cmd, p->target_v, p->limits.accel * ARLO_PID_DT_S);
        p->w_cmd = approach(p->w_cmd, p->target_w, p->limits.accel_w * ARLO_PID_DT_S);
    }
    /* Chassis -> wheel cps setpoints (protocol §4.1(3) inverse;
     * differential drive, w CCW-positive: the right wheel speeds up, the
     * left slows down — consistent with odom's dtheta = (dd_r - dd_l)/L).
     * k = cpr/(2*pi*r) converts a wheel-center m/s into wheel cps.
     * Guard: a non-positive or non-finite r/cpr makes the conversion
     * undefined, so both setpoints are forced to 0 — broken kinematics
     * must never produce motion (NaN fails every comparison). */
    half_track = p->params.track_width * 0.5f;
    if (p->params.wheel_radius_m > 0.0f && p->params.cpr > 0.0f && p->params.cpr < 1e30f) {
        const float k = p->params.cpr / (PID_TWO_PI * p->params.wheel_radius_m);
        p->left.setpoint = (p->v_cmd - p->w_cmd * half_track) * k;
        p->right.setpoint = (p->v_cmd + p->w_cmd * half_track) * k;
    } else {
        p->left.setpoint = 0.0f;
        p->right.setpoint = 0.0f;
    }
    p->left.input = meas_l;
    p->right.input = meas_r;
    pid_step(&p->left, p->params.kp_l, p->params.ki_l, p->params.kd_l);
    pid_step(&p->right, p->params.kp_r, p->params.ki_r, p->params.kd_r);
    /* Postcondition (backstop, not a sanitizer): each wheel output is
     * finite and within the full commanded-cps range before the
     * integrator casts it to int16_t (a NaN cast is undefined).
     * clamp_sym saturates every finite value to +-CMD_CPS_MAX but
     * passes NaN through (NaN fails every comparison), so a violation
     * here means an anomaly escaped the module's own clamping — the
     * contract catches it instead of silently sanitizing it.
     * No host input reaches this assert:
     *  - CMD_VEL: modectl rejects non-finite f32 words (safety-v0 §7
     *    C22 guard) before the dispatcher ever calls arlo_pid_set_target,
     *    and the target clamps to lim.v_max/lim.w_max anyway;
     *  - config: the pid.*, lim.* and kin.* keys pass only values inside
     *    the finite ROM bounds of arlo_config_keys[] (the store's bounds
     *    test rejects NaN and ±inf), so gains, accel steps and the
     *    cps factor k stay finite and bounded;
     *  - kinematics: a non-positive or non-finite r/cpr forces both
     *    setpoints to 0 (guard above);
     *  - measurements: the adapter derives meas_l/meas_r from int32
     *    encoder deltas over the fixed dt, so err and d_term cannot
     *    overflow to the inf - inf = NaN form at ROM-bounded gains.
     * Pinned by the hostile-input and violation cases in test_pid.c. */
    DBC_ENSURE(100U, pid_output_ok(p->left.out_cps));
    DBC_ENSURE(101U, pid_output_ok(p->right.out_cps));
}

int arlo_pid_ramp_to_zero(arlo_pid_t *p) {
    if (p == NULL) {
        return 1; /* nothing to ramp: immediate completion */
    }
    if (!p->ramping_to_zero) {
        /* First call of a timeout ramp: targets go to zero and the
         * ramp flag hands limiter ownership to this function. */
        p->ramping_to_zero = 1U;
        p->target_v = 0.0f;
        p->target_w = 0.0f;
    }
    /* One sample toward zero per call (modectl calls once per tick). */
    p->v_cmd = approach(p->v_cmd, 0.0f, p->limits.accel * ARLO_PID_DT_S);
    p->w_cmd = approach(p->w_cmd, 0.0f, p->limits.accel_w * ARLO_PID_DT_S);
    return (p->v_cmd == 0.0f && p->w_cmd == 0.0f) ? 1 : 0;
}

int arlo_pid_modectl_ramp_fn(void *user) {
    return arlo_pid_ramp_to_zero((arlo_pid_t *)user);
}

void arlo_pid_reset(arlo_pid_t *p) {
    arlo_pid_params_t params;
    arlo_pid_limits_t limits;
    float bound_l;
    float bound_r;

    if (p == NULL) {
        return;
    }
    /* Keep the tuned gains/limits and the calibration-derived per-wheel
     * saturation bounds; zero everything the drive owns. */
    params = p->params;
    limits = p->limits;
    bound_l = p->left.sat_bound;
    bound_r = p->right.sat_bound;
    *p = (arlo_pid_t){0};
    p->params = params;
    p->limits = limits;
    p->left.sat_bound = bound_l;
    p->right.sat_bound = bound_r;
}
