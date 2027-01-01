/* pid.h — two-wheel PID + accel limiter core module (protocol
 * §5.2 PID bullet, §7 pid.* and lim.* config keys,
 * repo-plan B10 fixed-dt discipline).
 *
 * Pure-C11 computation on the 50 Hz tick: no port access, no libc beyond
 * stdint/stddef, no wall clock (mcu-firmware.md pid.c row: "pure
 * computation on the tick; unit-testable standalone"). The module is the
 * CMD_VEL -> commanded-cps pipeline:
 *
 *   CMD_VEL (v, w) --lim clamp--> target --accel ramp--> v_cmd/w_cmd
 *       --wheel setpoints (wheel cps)--> two wheel PIDs --> commanded cps
 *
 * The loop runs entirely in the wheel-cps domain (protocol §4.1(3),
 * cal-capture §1): setpoints, measurements and outputs are wheel counts
 * per second, and the integrator accumulates cps*seconds. The final
 * commanded-cps -> PWM stage is the calibration table (caltab.h
 * arlo_caltab_pwm_for_cps), applied by the integrator in app.c after
 * this module returns — the table is the integrator's calibration stage,
 * not part of this module. The integrator uses the table as a
 * feedforward: pwm = f(setpoint + clamp(out_cps, +-trim band)), see
 * ARLO_PID_TRIM_BAND_CPS in app.c (arlobot-tfc4.10).
 *
 * Fixed dt (B10): every rate limit, integral step and derivative step is
 * exactly one ARLO_PID_DT_MS = 20 ms sample. The module never reads a
 * clock, so a stall (e.g. a 120-200 ms NVRAM CFG_SAVE commit) degrades to
 * skipped ticks: the next update moves the limiter by at most one
 * sample's worth and the integral by at most one ki*err*dt step — never
 * one giant jump.
 *
 * Config keys (protocol §7; the config store (config.h) owns the pid.* and
 * lim.* keys, so params and limits are caller-supplied and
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
 * CCW — the CMD_VEL domain, and the domain lim.* keys are configured in).
 * Each tick converts the applied (v_cmd, w_cmd) to wheel setpoints in
 * wheel cps (protocol §4.1(3) inverse):
 *
 *   cps_l = (v - w*L/2) * cpr / (2*pi*r)
 *   cps_r = (v + w*L/2) * cpr / (2*pi*r)
 *
 * with L = params.track_width, r = params.wheel_radius_m and
 * cpr = params.cpr — all from the kin.* config keys, owned by the config
 * store like the odom kinematic params. When r <= 0 or cpr <= 0 the
 * conversion is undefined, so both setpoints are forced to 0 (documented
 * guard: a broken kinematic must never produce motion). Each wheel PID
 * then tracks its cps setpoint against the caller-measured wheel
 * velocity in cps (the §4.1 forward conversion of the encoder delta).
 * The gains are unit-carrying constants in the cps domain
 * (cmd_cps-per-cps-error); loop-gain verification on the real plant is
 * simulation work.
 *
 * Per-wheel PID (independent left/right, discrete, fixed dt):
 *   err     = setpoint - input        (cps)
 *   i_term  = clamp(i_term + ki*err*dt, +-sat_bound)
 *   d_term  = kd*(err - prev_err)/dt  (prev_err primed on the first
 *                                      tick after reset: D = 0)
 *   out_cps = clamp(kp*err + i_term + d_term, +-sat_bound)
 *
 * Anti-windup (documented contract, tested in test_pid.c): the integral
 * contribution is clamped to +-sat_bound, the wheel's saturation bound
 * (arlo_pid_wheel_t.sat_bound), so ki*integral alone can never demand
 * more than that wheel can deliver. This bounds the unwind after a long
 * saturated error to at most sat_bound/(ki*|err|*dt) ticks — after that
 * the output tracks the error sign again (no deep windup lock-in). The
 * output itself saturates at the same per-wheel bound.
 *
 * Per-wheel saturation bound: sat_bound defaults to
 * ARLO_PID_CMD_CPS_MAX = 8000 cps, which is the §6 table-domain cap, not
 * what the plant reaches — every captured curve tops out near ~4100 cps
 * (cal-capture §3). Clamping at the domain cap would let the integral
 * store nearly 2x what the motor can deliver and double the recovery
 * after a saturation event (accel limiting makes saturation common), so
 * the integrator (app.c) sets each wheel's bound to
 * min(table top cps, ARLO_PID_TRIM_BAND_CPS) on every table load/reload
 * via arlo_pid_set_saturation_bound: with the table as feedforward (see
 * the output-domain note below) the PID output is applied only as a
 * trim clamped to +-ARLO_PID_TRIM_BAND_CPS (defined in app.c), so
 * winding i_term beyond the trim band could never be applied anyway.
 * With no table loaded (n = 0 identity fallback) no tighter bound is
 * known, so the bound is the trim band itself. A wheel
 * whose bound was never set (zero-initialized state) and any out-of-band
 * setter argument (<= 0, non-finite, or above the cap) also use 8000.
 * arlo_pid_reset keeps the bounds: they are calibration-derived
 * configuration, not drive state. Independently of the per-wheel bound,
 * the module's output postcondition (DBC) keeps checking the outer
 * +-ARLO_PID_CMD_CPS_MAX domain cap as the final safety net.
 *
 * Output domain: signed commanded wheel cps. The integrator applies
 * each out_cps as a feedforward trim: it clamps out_cps to
 * +-ARLO_PID_TRIM_BAND_CPS, adds it to the wheel setpoint in cps space,
 * and maps the sum through the calibration table (caltab.h
 * arlo_caltab_pwm_for_cps, identity fallback when no table is
 * loaded) into absolute PWM us, then mirrors the resulting center
 * offsets into the modectl outputs (arlobot-tfc4.10: the table carries
 * the operating-point PWM, the PID supplies only the correction). While modectl reports settle_hold
 * the PID output must be gated to center by the integrator (safety-v0
 * §3) — the same boundary modectl.h documents for the PID path.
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
 * Scope boundaries (integration points):
 *  - the config store (config.h) owns the pid.* / lim.* keys; this module
 *    only consumes the values through init/setters.
 *  - measuring wheel velocity from encoder counts and writing the PWM
 *    ports are adapter work; update() takes the measured velocities.
 *  - the integrator should call arlo_pid_reset() from its PID mode-exit
 *    hook so a re-entry starts from a zeroed limiter/integrator.
 */
/* design: arlobot-protocol-v0 §5.2/§7 */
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

/* Commanded-cps output domain: the outer cap on the per-wheel PID output
 * (§6 table-domain top / cal-capture §4). It is also the default
 * per-wheel saturation bound used when no cal table is loaded — see the
 * anti-windup contract above and arlo_pid_set_saturation_bound. */
#define ARLO_PID_CMD_CPS_MAX 8000.0f

/* Gains + the kinematics the wheel-setpoint conversion needs.
 * Caller-supplied from the config store's pid.* keys (kin.track_width,
 * kin.wheel_radius_m and kin.cpr likewise from the kin.* keys). */
typedef struct arlo_pid_params {
    float kp_l;           /* pid.kp_l */
    float ki_l;           /* pid.ki_l */
    float kd_l;           /* pid.kd_l */
    float kp_r;           /* pid.kp_r */
    float ki_r;           /* pid.ki_r */
    float kd_r;           /* pid.kd_r */
    float track_width;    /* kin.track_width L, m       */
    float wheel_radius_m; /* kin.wheel_radius_m, m      */
    float cpr;            /* kin.cpr, counts/rev        */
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
    float setpoint; /* wheel-velocity setpoint applied this tick, cps   */
    float input;    /* last measured wheel velocity, cps                */
    float err;      /* setpoint - input                                 */
    float i_term;   /* clamped integral contribution, commanded cps     */
    float prev_err; /* previous tick's err (primed on first tick)       */
    float out_cps;  /* last saturated output, commanded wheel cps       */
    /* Anti-windup/output saturation bound for this wheel, cps; see the
     * anti-windup contract above. 0 (never set) means the default
     * ARLO_PID_CMD_CPS_MAX. Kept across arlo_pid_reset. */
    float sat_bound;
    unsigned primed; /* 0 until the first update armed prev_err          */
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

/* Set the per-wheel saturation bounds used for the i_term anti-windup
 * clamp and the out_cps saturation (see the anti-windup contract at the
 * top of this header). The integrator calls this with
 * min(table top cps, ARLO_PID_TRIM_BAND_CPS) for each side whenever
 * tables are loaded or reloaded (the trim band is an app.c constant;
 * with no table it passes the trim band). A bound that is <= 0,
 * non-finite, or above ARLO_PID_CMD_CPS_MAX falls back to
 * ARLO_PID_CMD_CPS_MAX. Takes effect on the next arlo_pid_update;
 * integrator state is NOT reset. NULL p is a no-op. */
void arlo_pid_set_saturation_bound(arlo_pid_t *p, float bound_l, float bound_r);

/* CMD_VEL effect (§5.2): store the target clamped to +-lim.v_max /
 * +-lim.w_max and cancel any timeout ramp-to-zero. The applied v_cmd/
 * w_cmd move toward the target only through the per-sample accel limits
 * in arlo_pid_update. NULL p is a no-op. */
void arlo_pid_set_target(arlo_pid_t *p, float v, float w);

/* Advance one fixed 20 ms tick (call exactly once per nominal tick from
 * the 50 Hz control task): step the limiter one sample toward the target
 * (skipped while the timeout ramp owns it), convert (v_cmd, w_cmd) to
 * wheel cps setpoints, and run both wheel PIDs against meas_l/meas_r
 * (measured wheel cps). Outputs land in left.out_cps / right.out_cps.
 * NULL p is a no-op. */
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
 * velocities, ramp flag and both wheel PID states go to zero; params,
 * limits and the per-wheel saturation bounds are kept (they are
 * configuration, not drive state). NULL p is a no-op. */
void arlo_pid_reset(arlo_pid_t *p);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_PID_H */
