/* odom.c — odometry core module: core-internal float trig (arlo_sincos)
 * + the fixed-dt odometry integrator (protocol §4.1 frozen model,
 * ADR-0019, repo-plan B10). See odom.h for the contracts, the accuracy
 * bound, and the documented 9th-order deviation from the ADR's 7th-order
 * prescription.
 *
 * No libc and no libm (decision A6): <math.h> must never be included here.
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
 * exact (Sterbenz); beyond that the loop still terminates for finite
 * inputs and degrades gracefully by at most ~1 ulp per wrap. Non-finite
 * inputs return NaN (odom.h): t != t is NaN, and a nonzero t with
 * t + t == t is ±Inf (inf + inf == inf, and no finite nonzero float
 * satisfies it) — arithmetic form on purpose, no libm here (A6). Without
 * the guard the ±Inf loop would never terminate. */
static float arlo_wrap_pi(float t) {
    if (t != t || (t != 0.0f && t + t == t)) {
        return t - t; /* NaN - NaN and Inf - Inf are both NaN */
    }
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

/* ------------------------- fixed-dt odometry integrator ------------------ */

/* Measured cps per count observed over one fixed tick: cps = dN / dt_s,
 * with dt_s = ARLO_ODOM_DT_MS/1000 exactly representable (20 ms -> 0.05 s,
 * so the reciprocal is exactly 50.0f). */
#define ARLO_ODOM_CPS_PER_COUNT 50.0f /* 1000 / ARLO_ODOM_DT_MS */

/* Normalize a heading to (-pi, pi] (§4.1(4)): reuse the [-pi, pi] wrap,
 * then map the -pi endpoint onto +pi. The endpoint fixup is exact:
 * -float(pi) + float(2*pi) = float(pi) by Sterbenz. */
static float arlo_normalize_theta(float t) {
    float w = arlo_wrap_pi(t);
    if (w <= -ARLO_PI) {
        w += ARLO_TWO_PI;
    }
    return w;
}

void arlo_odom_init(arlo_odom_t *o, const arlo_odom_params_t *params) {
    if (o == NULL) {
        return;
    }
    o->x = 0.0f;
    o->y = 0.0f;
    o->theta = 0.0f;
    o->v = 0.0f;
    o->w = 0.0f;
    o->enc_l = 0;
    o->enc_r = 0;
    if (params != NULL) {
        o->params = *params;
    } else {
        o->params.r = 0.0f;
        o->params.L = 0.0f;
        o->params.cpr = 0.0f;
    }
}

void arlo_odom_cps_to_vw(const arlo_odom_params_t *params, float cps_l, float cps_r, float *v,
                         float *w) {
    float omega_l;
    float omega_r;
    if (params == NULL) {
        return;
    }
    omega_l = ARLO_TWO_PI * cps_l / params->cpr;
    omega_r = ARLO_TWO_PI * cps_r / params->cpr;
    if (v != NULL) {
        *v = params->r * (omega_l + omega_r) / 2.0f;
    }
    if (w != NULL) {
        *w = params->r * (omega_r - omega_l) / params->L;
    }
}

void arlo_odom_update(arlo_odom_t *o, int32_t enc_l, int32_t enc_r) {
    /* Wrap-safe two's-complement i32 delta, dN = (int32_t)(now - last)
     * (§4.1(1)): the subtraction runs in uint32_t so the C arithmetic is
     * defined for every count pair; the cast back is implementation-defined
     * only above INT32_MAX and yields the intended signed delta on every
     * two's-complement target (guaranteed by the toolchain; mandated by
     * C23). */
    int32_t dn_l;
    int32_t dn_r;
    float dl;
    float dr;
    float dd;
    float dtheta;
    float s;
    float c;

    if (o == NULL) {
        return;
    }
    dn_l = (int32_t)((uint32_t)enc_l - (uint32_t)o->enc_l);
    dn_r = (int32_t)((uint32_t)enc_r - (uint32_t)o->enc_r);
    o->enc_l = enc_l;
    o->enc_r = enc_r;
    dl = (float)dn_l;
    dr = (float)dn_r;

    /* Instantaneous measured chassis velocity for this tick (§4.1(2)):
     * cps = dN per tick / dt = dN * 50. A zero-count tick measures 0. */
    arlo_odom_cps_to_vw(&o->params, dl * ARLO_ODOM_CPS_PER_COUNT, dr * ARLO_ODOM_CPS_PER_COUNT,
                        &o->v, &o->w);

    /* Per-tick midpoint integration (§4.1(4)); fixed dt means the counts
     * alone determine the step — no wall-clock term exists here (B10). */
    {
        float k = ARLO_TWO_PI * o->params.r / o->params.cpr; /* m per count */
        float dd_l = k * dl;
        float dd_r = k * dr;
        dd = (dd_l + dd_r) / 2.0f;
        dtheta = (dd_r - dd_l) / o->params.L;
    }
    arlo_sincos(o->theta + dtheta / 2.0f, &s, &c);
    o->x += dd * c;
    o->y += dd * s;
    o->theta = arlo_normalize_theta(o->theta + dtheta);
}

void arlo_odom_clear_pose(arlo_odom_t *o) {
    if (o == NULL) {
        return;
    }
    o->x = 0.0f;
    o->y = 0.0f;
    o->theta = 0.0f;
    o->v = 0.0f;
    o->w = 0.0f;
}

void arlo_odom_clear_counters(arlo_odom_t *o) {
    if (o == NULL) {
        return;
    }
    o->enc_l = 0;
    o->enc_r = 0;
}
