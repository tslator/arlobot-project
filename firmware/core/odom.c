/* odom.c — odometry core module: core-internal float trig (arlo_sincos)
 * (bead arlobot-x85.5.2, E4-i; ADR-0013 decision A6, protocol §4.1(4)-(5)).
 * See odom.h for the contract, the accuracy bound, and the documented
 * 9th-order deviation from the ADR's 7th-order prescription.
 *
 * No libc and no libm (decision A6): <math.h> must never be included here.
 * Bead E4-ii will extend this file with the fixed-dt odometry integrator.
 */
#include "odom.h"

/* Nearest-float constants (each literal round-trips to float(pi),
 * float(pi/2), float(2*pi) exactly). */
#define ARLO_PI 3.14159274f     /* 3.1415927410125732 */
#define ARLO_PI_2 1.57079637f   /* 1.5707963705062866 */
#define ARLO_TWO_PI 6.28318548f /* 6.2831854820251465 */

/* Odd minimax polynomial for sin on [0, pi/2], evaluated as
 *     sin(x) ~= x * (1 + x^2*(S3 + x^2*(S5 + x^2*(S7 + x^2*S9)))).
 * Coefficients from a Remez exchange in double precision (equioscillation
 * at 6 points, true minimax error 3.34e-9), rounded to float; the S1
 * coefficient rounds to exactly 1.0f and is folded into the evaluation.
 * Measured float worst case: 2.1e-7 per component (odom.h). */
#define ARLO_SIN_S3 (-0.166666478f)
#define ARLO_SIN_S5 0.00833289977f
#define ARLO_SIN_S7 (-0.000198008987f)
#define ARLO_SIN_S9 2.5904892e-06f

/* Wrap to [-pi, pi] by explicit two-pi subtraction (ADR-0013: no fmod).
 * For |theta| <= 2*pi at most one subtraction runs per side and it is
 * exact (Sterbenz); beyond that the loop still terminates and degrades
 * gracefully by at most ~1 ulp per wrap. */
static float arlo_wrap_pi(float t) {
    while (t > ARLO_PI) {
        t -= ARLO_TWO_PI;
    }
    while (t < -ARLO_PI) {
        t += ARLO_TWO_PI;
    }
    return t;
}

/* The minimax polynomial on [0, pi/2], Horner in x^2. x must be in
 * [0, pi/2] (the fold guarantees it); anything else is unspecified. */
static float arlo_sin_poly(float x) {
    float t = x * x;
    float p = ARLO_SIN_S9;
    p = p * t + ARLO_SIN_S7;
    p = p * t + ARLO_SIN_S5;
    p = p * t + ARLO_SIN_S3;
    return x * (1.0f + t * p);
}

void arlo_sincos(float theta, float *s, float *c) {
    float t = arlo_wrap_pi(theta);
    float sv;
    float cv;
    int neg;

    /* Fold to [0, pi/2] by symmetry: sin odd, cos even. */
    if (t < 0.0f) {
        neg = 1;
        t = -t;
    } else {
        neg = 0;
    }
    if (t <= ARLO_PI_2) {
        sv = arlo_sin_poly(t);
        cv = arlo_sin_poly(ARLO_PI_2 - t); /* cos via sin(pi/2 - x) */
    } else {
        sv = arlo_sin_poly(ARLO_PI - t);
        cv = -arlo_sin_poly(t - ARLO_PI_2);
    }
    if (neg) {
        sv = -sv;
    }
    if (s != NULL) {
        *s = sv;
    }
    if (c != NULL) {
        *c = cv;
    }
}
