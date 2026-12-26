/* odom.h — odometry core module: core-internal float trig (arlo_sincos)
 * + the fixed-dt odometry integrator (ADR-0013 decision A6, ADR-0019,
 * protocol §4.1 — frozen model).
 *
 * Pure-C11 module with NO libc and NO libm (decision A6 / ADR-0013):
 * <math.h> must never be referenced here or in odom.c; libm may only ever
 * be linked into host test binaries that verify the bound below.
 *
 * arlo_sincos(theta, &s, &c) computes sin and cos of a float angle:
 *   1. wrap θ to [-pi, pi] with explicit arithmetic (no fmod): a bounded
 *      one-step two-pi reduction (see odom.c),
 *   2. fold to [0, pi/2] by symmetry (sin odd, cos even),
 *   3. evaluate an odd minimax polynomial for sin in float; cos comes from
 *      sin(pi/2 - x) with the same polynomial (ADR-0013).
 *
 * Documented deviation from ADR-0013 (approved 2026-12-21):
 * the ADR prescribes a 7th-order odd minimax polynomial on [0, pi/2], but
 * the true minimax error of ANY 7th-order odd polynomial on that interval
 * is 5.89e-7 (Remez fit equioscillates at 5 points — Chebyshev theorem),
 * above the ADR's own 5e-7 bound; float evaluation measures 7.5e-7. The
 * polynomial here carries one extra term (9th order, x^9): true minimax
 * error 3.34e-9, measured float worst case 2.1e-7 per component. The
 * wrap, fold, cos path and the 5e-7 bound are exactly as prescribed.
 *
 * Accuracy (the ADR-0013 bound, enforced by test_odom against libm):
 * max absolute error <= 5e-7 per component for every finite |theta| <=
 * 2*pi. Over that range the wrap reduces with a single exact subtraction
 * (Sterbenz: operands within a factor of two), so the bound is the
 * polynomial + float-evaluation error only. For 2*pi < |theta| < 2^27 the
 * wrap terminates in bounded (O(1)) time but each reduction step rounds,
 * degrading accuracy gracefully with the input magnitude (no bound).
 *
 * Domain (ADR-0013 amendment 2026-12-25): NaN, ±Inf, and every
 * |theta| >= 2^27 return NaN for both components. At 2^27 the float ulp
 * is 16 > 2*pi, so such inputs do not resolve an angle modulo a full turn
 * and no float reduction can recover one (repeated subtraction provably
 * stalls there); they are classified as unusable instead of looping. The
 * wrap is therefore guaranteed to terminate for every input with a hard
 * O(1) bound — safe for the fixed 20 ms tick (op count is O(1); PSoC 5
 * wall-clock timing is not separately measured).
 */
/* design: arlobot-protocol-v0 §4.1 */
#ifndef ARLOBOT_ODOM_H
#define ARLOBOT_ODOM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* sin/cos of a float angle (see the header comment for the contract).
 * s and/or c may be NULL to skip that component; both NULL is a no-op. */
void arlo_sincos(float theta, float *s, float *c);

/* ---------------------------------------------------------------------------
 * Fixed-dt odometry integrator (protocol §4.1 frozen model, ADR-0019;
 * fixed dt per repo-plan B10).
 *
 * Differential-drive odometry in float32 (§4.1(5)): forward conversion
 * cps -> v/w (§4.1(2)) and per-tick midpoint integration (§4.1(4)):
 *
 *   dd_l = 2*pi*r*dN_l/cpr;  dd_r = 2*pi*r*dN_r/cpr
 *   dd   = (dd_l + dd_r)/2;  dtheta = (dd_r - dd_l)/L
 *   x += dd*cos(theta + dtheta/2);  y += dd*sin(theta + dtheta/2)
 *   theta = wrap(theta + dtheta)            // normalized to (-pi, pi]
 *
 * Per-tick encoder deltas are wrap-safe two's-complement i32 subtraction,
 * dN = (int32_t)(now - last) (computed via unsigned subtraction so the C
 * arithmetic is defined; the result relies on two's-complement
 * representation and arithmetic right shift, guaranteed by the toolchain
 * and mandated by C23).
 *
 * The tick period is the compile-time constant ARLO_ODOM_DT_MS = 20 ms
 * (B10): the integrator NEVER derives dt from wall-clock time, so a stall
 * (e.g. an NVRAM commit) degrades into skipped ticks — the caller invokes
 * arlo_odom_update once per nominal tick with the CURRENT counts, and a
 * missed tick is simply a zero-count tick (dN = 0), never one giant step.
 *
 * Kinematic parameters (r = kin.wheel_radius, L = kin.track_width,
 * cpr = kin.cpr) are caller-supplied; the config store (config.h) owns the
 * kin.* keys. L and cpr must be nonzero; the results with zero or
 * non-finite parameters are unspecified (no runtime diagnosis, matching
 * the module's no-libc discipline). Within the config store's bounds
 * (track_width >= 0.05 m, cpr >= 100) a NaN pose is unreachable from
 * legal counts; a corrupted count delta large enough to push
 * |dtheta| >= 2^27 propagates NaN into x, y, theta (sincos domain,
 * above) with no fault flag — arlo_odom_clear_pose recovers. Pinned by
 * test_odom's huge-dtheta case.
 *
 * DECISION (arlobot-6jf, 2026-12-26): NO plausibility guard on per-tick
 * dtheta — arlo_odom_update integrates every delta exactly as the frozen
 * §4.1 model prescribes. Rejected: ignoring implausible ticks, clamping
 * dtheta to a lim.w_max-derived bound, and latching a fault flag in
 * arlo_odom_t. Rationale:
 *   - No sound threshold exists inside the integrator. dtheta measures
 *     ACTUAL wheel motion, while lim.w_max (ROM cap 6.0 rad/s, spec key
 *     0x0301) bounds the CMD_VEL target, not the wheels — pushed/towed
 *     motion, slope roll, or hand-turned wheels are legal at any rate.
 *     Any threshold tight enough to fire well below 2^27 can reject real
 *     motion, converting a fault-only failure into a frequent silent
 *     odometry error; a threshold loose enough to never misfire is the
 *     2^27 sincos domain limit itself, which already returns NaN in
 *     O(1), so a guard there changes nothing.
 *   - NaN is the loudest diagnostic available without a protocol change:
 *     the pose streams to the host in the ODOM frame (§4 0x21), so the
 *     poison is visible to every downstream consumer and latches until
 *     arlo_odom_clear_pose. Clamping or tick-ignoring replaces it with a
 *     plausible-but-wrong pose — strictly worse for safety.
 *   - A fault flag in arlo_odom_t has no exposure path: the frozen v0
 *     STATUS/ODOM codec carries no odom-fault bit, so the flag would be
 *     write-only state.
 *   - The condition requires an upstream fault (glitched counter latch,
 *     RAM corruption); under RAM corruption the guard's own state is
 *     equally suspect, and the system-level mitigation is the
 *     watchdog/safety layer, not the integrator.
 * If a guard is ever required it belongs in a layer that sees lim.* and
 * owns fault reporting, behind a protocol amendment (ADR-0016) — not in
 * the frozen §4.1 equations (ADR-0019). Assumption kept: the update
 * stays O(1) and allocation-free with all state inside arlo_odom_t
 * (reentrant per instance), driven once per 20 ms tick from app.c.
 * ------------------------------------------------------------------------ */

/* Fixed integration period per tick, ms (protocol §4.1(4), repo-plan B10). */
#define ARLO_ODOM_DT_MS 20U

/* Kinematic parameters (protocol §4.1: r, L, cpr; SI units: m, m, counts
 * per wheel revolution with ×4 quadrature). */
typedef struct arlo_odom_params {
    float r;   /* kin.wheel_radius */
    float L;   /* kin.track_width  */
    float cpr; /* kin.cpr          */
} arlo_odom_params_t;

/* Integrator state: pose + latest measured chassis velocity + last-seen
 * encoder counts. Exposed so callers can embed or statically allocate it;
 * a zero-initialized state is a valid idle integrator with zero
 * parameters (call arlo_odom_init to install real parameters). */
typedef struct arlo_odom {
    arlo_odom_params_t params;
    /* Pose in the odom frame (§4.1(1)): origin at init/ODOM_CLEAR pose,
     * x forward, y left, theta CCW-positive, normalized to (-pi, pi]. */
    float x;
    float y;
    float theta;
    /* Latest instantaneous chassis velocity from the forward conversion
     * (§4.1(2)), measured over the most recent tick: v m/s forward,
     * w rad/s CCW. Not integrated quantities. */
    float v;
    float w;
    /* Last counts consumed by arlo_odom_update (the dN baseline). */
    int32_t enc_l;
    int32_t enc_r;
} arlo_odom_t;

/* Initialize (or reset) the integrator: pose and v/w zero, counters zero,
 * the params struct copied in verbatim, or left zeroed when params is
 * NULL. NULL o is a no-op. */
void arlo_odom_init(arlo_odom_t *o, const arlo_odom_params_t *params);

/* Forward conversion cps -> chassis (§4.1(2)):
 *   omega_l = 2*pi*cps_l/cpr; omega_r = 2*pi*cps_r/cpr
 *   v = r*(omega_l + omega_r)/2; w = r*(omega_r - omega_l)/L
 * v and/or w may be NULL to skip that output; NULL params is a no-op. */
void arlo_odom_cps_to_vw(const arlo_odom_params_t *params, float cps_l, float cps_r, float *v,
                         float *w);

/* Integrate one fixed-dt tick (ARLO_ODOM_DT_MS) from the current encoder
 * counts (§4.1(4)): wrap-safe dN against the stored baseline, midpoint
 * x/y update via arlo_sincos at theta + dtheta/2, theta normalized to
 * (-pi, pi], and v/w refreshed from the tick's measured cps
 * (dN / dt — a zero-count tick measures v = w = 0). Call exactly once per
 * nominal 20 ms tick with the latest counts; a skipped tick is a call with
 * unchanged counts. No plausibility guard on the delta (DECISION note,
 * above). NULL o is a no-op. */
void arlo_odom_update(arlo_odom_t *o, int32_t enc_l, int32_t enc_r);

/* ODOM_CLEAR effect (§4.1(1)): zero x, y, theta, v, w. Encoder counters
 * are untouched (a later update then integrates from the old baseline).
 * Independent of arlo_odom_clear_counters. NULL o is a no-op. */
void arlo_odom_clear_pose(arlo_odom_t *o);

/* ENC_CLEAR effect (§4.1(1)): zero both encoder counters (the dN
 * baseline). Pose and v/w are untouched. Independent of
 * arlo_odom_clear_pose. NULL o is a no-op. */
void arlo_odom_clear_counters(arlo_odom_t *o);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_ODOM_H */
