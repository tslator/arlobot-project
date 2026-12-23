/* pid.c — two-wheel PID + accel limiter core module (bead arlobot-x85.5.5,
 * E4-iii; protocol §5.2 PID bullet, §7 pid.* and lim.* keys, repo-plan
 * B10 fixed dt). See pid.h for the full contract: fixed 20 ms samples
 * only (no clock reads), immediate lim clamp on the target with a
 * per-sample accel ramp on the applied velocity, per-wheel discrete PID
 * with an integral clamp for anti-windup, and the ramp-to-zero seam that
 * replaces the E3c-i stub behind arlo_modectl_set_ramp_to_zero.
 *
 * Pure C11: no libc beyond stddef (NULL), no libm (decision A6), no port
 * access (mcu-firmware.md pid.c row).
 */
#include "pid.h"

#include <stddef.h>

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

/* One wheel PID step (see pid.h): P + clamped I + D on the error,
 * saturated to the +-500 us actuator offset. */
static void pid_step(arlo_pid_wheel_t *w, float kp, float ki, float kd) {
    float d_term;
    float out;

    w->err = w->setpoint - w->input;
    if (!w->primed) {
        /* First tick after init/reset: no previous error, so the
         * derivative contributes nothing instead of kicking. */
        w->prev_err = w->err;
        w->primed = 1U;
    }
    /* Integral with anti-windup clamp (pid.h): the ki*err*dt step is
     * applied, then i_term is clamped to +-PWM_MAX_US so the integral
     * alone can never demand more than full-scale actuation. */
    w->i_term = clamp_sym(w->i_term + ki * w->err * ARLO_PID_DT_S, ARLO_PID_PWM_MAX_US);
    d_term = kd * (w->err - w->prev_err) / ARLO_PID_DT_S;
    w->prev_err = w->err;
    out = clamp_sym(kp * w->err + w->i_term + d_term, ARLO_PID_PWM_MAX_US);
    w->out_us = out;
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
    /* Chassis -> wheel setpoints (differential drive, w CCW-positive:
     * the right wheel speeds up, the left slows down — consistent with
     * odom's dtheta = (dd_r - dd_l)/L). */
    half_track = p->params.track_width * 0.5f;
    p->left.setpoint = p->v_cmd - p->w_cmd * half_track;
    p->right.setpoint = p->v_cmd + p->w_cmd * half_track;
    p->left.input = meas_l;
    p->right.input = meas_r;
    pid_step(&p->left, p->params.kp_l, p->params.ki_l, p->params.kd_l);
    pid_step(&p->right, p->params.kp_r, p->params.ki_r, p->params.kd_r);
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

    if (p == NULL) {
        return;
    }
    /* Keep the tuned gains/limits; zero everything the drive owns. */
    params = p->params;
    limits = p->limits;
    *p = (arlo_pid_t){0};
    p->params = params;
    p->limits = limits;
}
