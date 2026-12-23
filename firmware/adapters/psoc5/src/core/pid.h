/* pid.h — two-wheel PID + accel limiter core module (bead arlobot-x85.5.5,
 * E4-iii; protocol §5.2 PID bullet, §7 pid.* and lim.* config keys,
 * repo-plan §7 E4 / B10 fixed-dt discipline).
 *
 * Pure-C11 computation on the 50 Hz tick: no port access, no libc beyond
 * stdint/stddef, no wall clock (mcu-firmware.md pid.c row: "pure
 * computation on the tick; unit-testable standalone"). The module is the
 * CMD_VEL -> PWM pipeline:
 *
 *   CMD_VEL (v, w) --lim clamp--> target --accel ramp--> v_cmd/w_cmd
 *       --wheel setpoints--> two wheel PIDs --> PWM us offsets
 *
 * Fixed dt (B10): every rate limit, integral step and derivative step is
 * exactly one ARLO_PID_DT_MS = 20 ms sample. The module never reads a
 * clock, so a stall (e.g. a 120-200 ms NVRAM CFG_SAVE commit) degrades to
 * skipped ticks: the next update moves the limiter by at most one
 * sample's worth and the integral by at most one ki*err*dt step — never
 * one giant jump.
 *
 * Config keys (protocol §7; the caller owns the store — E5 lands the
 * pid.* and lim.* keys, so params and limits are caller-supplied and
 * applied live through the setters):
 *  - pid.kp_l/ki_l/kd_l and pid.kp_r/ki_r/kd_r — per-wheel gains, ROM
 *    bounds [0, 100] (safety-v0 §7). arlo_pid_set_params applies a gain
 *    change on the next tick WITHOUT resetting integrator state
 *    (CFG_SET applies live, §7).
 *  - lim.v_max / lim.w_max — the CMD_VEL target clamp (§5.2 "CMD_VEL
 *    clamped to lim.v_max / lim.w_max"): arlo_pid_set_target clamps the
 *    target immediately; the applied v_cmd/w_cmd then ramps to it.
 *  - lim.accel / lim.accel_w — per-sample accel limits (m/s^2, rad/s^2):
 *    v_cmd/w_cmd move toward the target by at most accel*dt and
 *    accel_w*dt per tick. ROM bounds [0.05, 20] / [0.05, 40].
 *
 * Units: the limiter works in the chassis frame (v m/s forward, w rad/s
 * CCW — the CMD_VEL domain). Each tick converts the applied (v_cmd, w_cmd)
 * to wheel setpoints v_l = v - w*L/2, v_r = v + w*L/2 (m/s at the wheel
 * center, L = params.track_width = kin.track_width, caller-supplied until
 * E5 like the odom kinematic params), and each wheel PID tracks that
 * setpoint against the caller-measured wheel velocity (m/s, e.g. from the
 * §4.1 forward conversion). The gains are unit-carrying constants: the
 * §7 defaults are the legacy compiled-in values, and loop-gain
 * verification on the real plant is E6 sim work.
 *
 * Per-wheel PID (independent left/right, discrete, fixed dt):
 *   err    = setpoint - input
 *   i_term = clamp(i_term + ki*err*dt, +-ARLO_PID_PWM_MAX_US)
 *   d_term = kd*(err - prev_err)/dt        (prev_err primed on the first
 *                                           tick after reset: D = 0)
 *   out_us = clamp(kp*err + i_term + d_term, +-ARLO_PID_PWM_MAX_US)
 *
 * Anti-windup (documented contract, tested in test_pid.c): the integral
 * contribution is clamped to +-ARLO_PID_PWM_MAX_US, the full actuator
 * offset, so ki*integral alone can never demand more than full-scale PWM.
 * This bounds the unwind after a long saturated error to at most
 * PWM_MAX/(ki*|err|*dt) ticks — after that the output tracks the error
 * sign again (no deep windup lock-in). The output itself saturates at the
 * +-500 us actuator range (§5.2 RAW: 1500 us center, +-500 us).
 *
 * Output domain (matches modectl's pwm_l_us/pwm_r_us convention): signed
 * us offsets from the 1500 us center — the integrator adds
 * ARLO_PID_PWM_CENTER_US to drive the PWM port, and mirrors the offsets
 * into the modectl outputs. While modectl reports settle_hold the PID
 * output must be gated to center by the integrator (safety-v0 §3) — the
 * same boundary modectl.h documents for the E3c PID path.
 *
 * CMD_VEL timeout ramp-to-zero (§3.2 "PID command timeout" row, §5.2 PID
 * bullet, sim case S1): arlo_pid_ramp_to_zero is the real limiter behind
 * the arlo_modectl_set_ramp_to_zero seam (arlo_pid_modectl_ramp_fn is the
 * void* adapter with the exact arlo_modectl_ramp_fn signature, so the
 * integrator binds it directly). modectl calls it once per tick while the
 * 2 s timeout ramp runs: each call advances v_cmd/w_cmd one sample toward
 * zero and returns 0 while ramping, 1 once both are exactly zero — then
 * modectl auto-exits to IDLE through its shared exit path. While the ramp
 * is armed, arlo_pid_update does NOT advance the limiter (the callback
 * owns the per-tick ramp), so the ramp rate is exactly one sample per
 * tick regardless of call order; the PIDs keep tracking the falling
 * setpoints until the mode exits. arlo_pid_set_target cancels the ramp
 * (a fresh CMD_VEL means the host is alive again — modectl cancels its
 * side the same way).
 *
 * Scope boundaries (later beads slot in without restructuring):
 *  - the config store and pid.* / lim.* key plumbing are E5; this module
 *    only consumes the values through init/setters.
 *  - measuring wheel velocity from encoder counts and writing the PWM
 *    ports are adapter work; update() takes the measured velocities.
 *  - the integrator should call arlo_pid_reset() from its PID mode-exit
 *    hook so a re-entry starts from a zeroed limiter/integrator.
 */
#ifndef ARLOBOT_PID_H
#define ARLOBOT_PID_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fixed control period per tick, ms (repo-plan B10; the same 50 Hz tick
 * as ARLO_ODOM_DT_MS). Never derived from wall-clock time. */
#define ARLO_PID_DT_MS 20U
#define ARLO_PID_DT_S 0.02f

/* PWM output domain: signed us offsets from the 1500 us center (the
 * modectl pwm_l_us/pwm_r_us convention), saturated to the +-500 us
 * actuator range (§5.2). */
#define ARLO_PID_PWM_CENTER_US 1500
#define ARLO_PID_PWM_MAX_US 500.0f

/* Gains + the one kinematic the wheel-setpoint conversion needs.
 * Caller-supplied until E5's config store provides the pid.* keys
 * (kin.track_width likewise until the kin.* keys land). */
typedef struct arlo_pid_params {
    float kp_l;        /* pid.kp_l */
    float ki_l;        /* pid.ki_l */
    float kd_l;        /* pid.kd_l */
    float kp_r;        /* pid.kp_r */
    float ki_r;        /* pid.ki_r */
    float kd_r;        /* pid.kd_r */
    float track_width; /* kin.track_width L, m */
} arlo_pid_params_t;

/* Accel-limiter limits (protocol §7 lim.* keys). */
typedef struct arlo_pid_limits {
    float v_max;   /* lim.v_max, m/s      */
    float w_max;   /* lim.w_max, rad/s    */
    float accel;   /* lim.accel, m/s^2    */
    float accel_w; /* lim.accel_w, rad/s^2*/
} arlo_pid_limits_t;

/* One wheel PID's state (left/right are independent instances). */
typedef struct arlo_pid_wheel {
    float setpoint;  /* wheel-velocity setpoint applied this tick, m/s */
    float input;     /* last measured wheel velocity, m/s              */
    float err;       /* setpoint - input                               */
    float i_term;    /* clamped integral contribution, us              */
    float prev_err;  /* previous tick's err (primed on first tick)     */
    float out_us;    /* last saturated output, us offset from center   */
    unsigned primed; /* 0 until the first update armed prev_err        */
} arlo_pid_wheel_t;

/* PID + limiter state. Exposed so callers can embed or statically
 * allocate it; a zero-initialized instance is a safe idle pipeline
 * (zero targets, zero outputs) with zero params. */
typedef struct arlo_pid {
    arlo_pid_params_t params;
    arlo_pid_limits_t limits;
    /* Limiter: target is the clamped CMD_VEL; v_cmd/w_cmd is the
     * rate-limited applied velocity (chassis frame). */
    float target_v;
    float target_w;
    float v_cmd;
    float w_cmd;
    /* 1 while the CMD_VEL-timeout ramp-to-zero owns the limiter (see
     * arlo_pid_ramp_to_zero). */
    unsigned ramping_to_zero;
    arlo_pid_wheel_t left;
    arlo_pid_wheel_t right;
} arlo_pid_t;

/* Initialize (or reset) the pipeline: params/limits copied (NULL leaves
 * them zero), targets and applied velocities zero, both wheel PIDs and
 * the ramp flag cleared. NULL p is a no-op. */
void arlo_pid_init(arlo_pid_t *p, const arlo_pid_params_t *params, const arlo_pid_limits_t *limits);

/* Apply new gains live (CFG_SET semantics, §7): the next arlo_pid_update
 * uses them; integrator state is NOT reset. NULL p or NULL params is a
 * no-op. */
void arlo_pid_set_params(arlo_pid_t *p, const arlo_pid_params_t *params);

/* Apply new limits live (CFG_SET semantics, §7): the stored target is
 * re-clamped to the new +-v_max/+-w_max immediately, so a lowered limit
 * ramps the applied velocity down at the new accel limit; the applied
 * v_cmd/w_cmd are never jumped. NULL p or NULL limits is a no-op. */
void arlo_pid_set_limits(arlo_pid_t *p, const arlo_pid_limits_t *limits);

/* CMD_VEL effect (§5.2): store the target clamped to +-lim.v_max /
 * +-lim.w_max and cancel any timeout ramp-to-zero. The applied v_cmd/
 * w_cmd move toward the target only through the per-sample accel limits
 * in arlo_pid_update. NULL p is a no-op. */
void arlo_pid_set_target(arlo_pid_t *p, float v, float w);

/* Advance one fixed 20 ms tick (call exactly once per nominal tick from
 * the 50 Hz control task): step the limiter one sample toward the target
 * (skipped while the timeout ramp owns it), convert (v_cmd, w_cmd) to
 * wheel setpoints, and run both wheel PIDs against meas_l/meas_r (m/s).
 * Outputs land in left.out_us / right.out_us. NULL p is a no-op. */
void arlo_pid_update(arlo_pid_t *p, float meas_l, float meas_r);

/* Timeout ramp-to-zero (§3.2/§5.2, S1): arm the ramp (targets go to 0)
 * and advance v_cmd/w_cmd one sample toward zero; return 1 once both are
 * exactly zero (ramp complete), 0 while ramping. Called once per tick by
 * modectl through the arlo_modectl_set_ramp_to_zero seam while the PID
 * CMD_VEL timeout runs. NULL p returns 1 (immediate completion, the safe
 * modectl default). */
int arlo_pid_ramp_to_zero(arlo_pid_t *p);

/* arlo_pid_ramp_to_zero as a void*-user adapter with exactly the
 * arlo_modectl_ramp_fn signature (int (*)(void*)): the integrator binds
 * it directly with
 *   arlo_modectl_set_ramp_to_zero(&mc, arlo_pid_modectl_ramp_fn, &pid);
 * so the CMD_VEL 2 s timeout ramps to zero through this limiter. NULL
 * user returns 1 (immediate completion). */
int arlo_pid_modectl_ramp_fn(void *user);

/* Reset the driving state for a mode exit/re-entry: targets, applied
 * velocities, ramp flag and both wheel PID states go to zero; params and
 * limits are kept. NULL p is a no-op. */
void arlo_pid_reset(arlo_pid_t *p);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_PID_H */
