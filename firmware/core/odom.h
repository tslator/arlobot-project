/* odom.h — odometry core module: core-internal float trig (bead
 * arlobot-x85.5.2, E4-i; ADR-0013 decision A6, protocol §4.1(4)-(5)).
 *
 * Pure-C11 module with NO libc and NO libm (decision A6 / ADR-0013):
 * <math.h> must never be referenced here or in odom.c; libm may only ever
 * be linked into host test binaries that verify the bound below. This
 * file will be EXTENDED by bead E4-ii with the fixed-dt (20 ms) odometry
 * integrator (protocol §4.1(4)); keep the trig section self-contained and
 * the header documented as it is now.
 *
 * arlo_sincos(theta, &s, &c) computes sin and cos of a float angle:
 *   1. wrap θ to [-pi, pi] with explicit two-pi subtraction (no fmod),
 *   2. fold to [0, pi/2] by symmetry (sin odd, cos even),
 *   3. evaluate an odd minimax polynomial for sin in float; cos comes from
 *      sin(pi/2 - x) with the same polynomial (ADR-0013).
 *
 * Documented deviation from ADR-0013 (approved 2026-12-21 during E4-i):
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
 * 2*pi. Over that range at most one two-pi subtraction runs and it is
 * exact (Sterbenz: operands within a factor of two), so the bound is the
 * polynomial + float-evaluation error only. Beyond 2*pi the wrap loop
 * still terminates but each subtraction rounds, degrading accuracy
 * gracefully (~1 ulp of the running value per wrap). NaN/Inf inputs
 * return NaN and are not diagnosed.
 */
#ifndef ARLOBOT_ODOM_H
#define ARLOBOT_ODOM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* sin/cos of a float angle (see the header comment for the contract).
 * s and/or c may be NULL to skip that component; both NULL is a no-op. */
void arlo_sincos(float theta, float *s, float *c);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_ODOM_H */
