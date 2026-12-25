/* test_odom.c — Unity suite for the core odom module (ADR-0013, ADR-0019,
 * protocol §4.1).
 *
 * Part 1 enforces the ADR-0013 accuracy bound — max absolute error
 * <= 5e-7 per component — against libm, which is linked in THIS test binary
 * only (the core stays libm-free):
 *  - dense sweep of [-pi, pi] at 0.0005 rad (half the ADR's 0.001 max step),
 *  - 100k seeded random angles over [-2pi, 2pi] (exercises the wrap path;
 *    the two-pi reduction is exact over this range),
 *  - edge cases: exact 0, +-pi/2, +-pi, +-2pi and values just past +-pi,
 *  - quadrant monotonicity of the computed sin/cos,
 *  - exact structural properties: odd/even symmetry, NULL-output guards.
 *
 * Part 2 exercises the fixed-dt (20 ms) integrator against a
 * double + libm ground-truth integration of the same §4.1(4) midpoint
 * model, with the protocol §4.1(5) pose bound (max abs error <= 1e-3 m per
 * x, y and <= 1e-3 rad for theta): the five required case classes
 * (straight-line, pure rotation, arc, theta-wrap-at-pi, negative counts —
 * incl. the wrap-safe i32 delta across INT32_MAX), a full circular
 * reference trajectory, the forward cps->v/w conversion (§4.1(2)), the
 * fixed-dt skipped-tick rule (N skipped ticks == N zero-count integrations,
 * never one giant step), and the independent ODOM_CLEAR/ENC_CLEAR effects.
 *
 * The coefficients deviate from the ADR's 7th-order prescription (9th
 * order) — see odom.h for the proof summary and approval record.
 *
 * Plan/decision IDs: A6, B10
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "odom.h"
#include "unity.h"

#define ARLO_TEST_BOUND 5e-7
#define TEST_PI 3.14159274f
#define TEST_PI_2 1.57079637f
#define TEST_TWO_PI 6.28318548f
#define TEST_PI_D 3.14159265358979324

static double worst_sin_err;
static double worst_cos_err;
static double worst_pose_err; /* worst pose error vs ground truth */

/* One bound check: compare arlo_sincos against libm evaluated on the
 * exact float value of theta (the ADR-0013 comparison basis). */
static void check_bound(float theta) {
    float s, c;
    char msg[128];
    double es, ec;
    arlo_sincos(theta, &s, &c);
    es = fabs((double)s - sin((double)theta));
    ec = fabs((double)c - cos((double)theta));
    if (es > worst_sin_err) {
        worst_sin_err = es;
    }
    if (ec > worst_cos_err) {
        worst_cos_err = ec;
    }
    snprintf(msg, sizeof msg, "theta=%.9g |sin err|=%.3e |cos err|=%.3e", (double)theta, es, ec);
    TEST_ASSERT_TRUE_MESSAGE(es <= ARLO_TEST_BOUND, msg);
    TEST_ASSERT_TRUE_MESSAGE(ec <= ARLO_TEST_BOUND, msg);
}

/* Next representable float above x (positive x; bit-walk the IEEE-754
 * ordering). */
static float float_next_up(float x) {
    union {
        float f;
        uint32_t u;
    } v;
    v.f = x;
    v.u += 1U;
    return v.f;
}

/* Small seeded PRNG (xorshift32) so the random sweep is reproducible
 * across platforms, unlike rand(). */
static uint32_t rng_state;
static uint32_t rng_next(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

void setUp(void) {
    worst_sin_err = 0.0;
    worst_cos_err = 0.0;
    worst_pose_err = 0.0;
    rng_state = 0x5EED1234U;
}

void tearDown(void) {}

/* ------------------------------------------------------------- sweep ---- */

/* Dense sweep of [-pi, pi] at 0.0005 rad (ADR step bound is 0.001). */
void test_sweep_neg_pi_to_pi(void) {
    long i;
    const long n = 12567L; /* (2*pi)/0.0005 = 12566.4 -> n+1 points cover it */
    for (i = 0; i <= n; i++) {
        double t = -TEST_PI_D + 0.0005 * (double)i;
        check_bound((float)t);
    }
    printf("  sweep [-pi,pi] @0.0005: worst |sin|=%.3e |cos|=%.3e\n", worst_sin_err, worst_cos_err);
}

/* 100k seeded random angles over [-2pi, 2pi]: exercises the wrap path on
 * both sides with the exact single-subtraction range. */
void test_seeded_random_angles(void) {
    long i;
    for (i = 0; i < 100000L; i++) {
        double u = (double)rng_next() / 4294967296.0; /* [0, 1) */
        float theta = (float)(u * 4.0 * TEST_PI_D - 2.0 * TEST_PI_D);
        check_bound(theta);
    }
    printf("  seeded random [-2pi,2pi]: worst |sin|=%.3e |cos|=%.3e\n", worst_sin_err,
           worst_cos_err);
}

/* ------------------------------------------------------------ edges ----- */

/* Exact special angles: bound check plus the named exact values. */
void test_edge_exact_values(void) {
    float s, c;
    check_bound(0.0f);
    check_bound(-0.0f);
    check_bound(TEST_PI_2);
    check_bound(-TEST_PI_2);
    check_bound(TEST_PI);
    check_bound(-TEST_PI);
    check_bound(TEST_TWO_PI);
    check_bound(-TEST_TWO_PI);

    arlo_sincos(0.0f, &s, &c);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, s);
    TEST_ASSERT_EQUAL_FLOAT(1.0f, c);

    arlo_sincos(TEST_PI, &s, &c);
    TEST_ASSERT_FLOAT_WITHIN(ARLO_TEST_BOUND, 0.0f, s);
    TEST_ASSERT_FLOAT_WITHIN(ARLO_TEST_BOUND, -1.0f, c);

    arlo_sincos(-TEST_PI, &s, &c);
    TEST_ASSERT_FLOAT_WITHIN(ARLO_TEST_BOUND, 0.0f, s);
    TEST_ASSERT_FLOAT_WITHIN(ARLO_TEST_BOUND, -1.0f, c);

    arlo_sincos(TEST_PI_2, &s, &c);
    TEST_ASSERT_FLOAT_WITHIN(ARLO_TEST_BOUND, 1.0f, s);
    TEST_ASSERT_FLOAT_WITHIN(ARLO_TEST_BOUND, 0.0f, c);

    arlo_sincos(-TEST_PI_2, &s, &c);
    TEST_ASSERT_FLOAT_WITHIN(ARLO_TEST_BOUND, -1.0f, s);
    TEST_ASSERT_FLOAT_WITHIN(ARLO_TEST_BOUND, 0.0f, c);
}

/* Values just past +-pi must wrap onto the correct branch: the very next
 * float past +-pi and a ladder of larger overshoots. */
void test_wrap_just_past_pi(void) {
    static const float deltas[] = {1e-6f, 1e-5f, 1e-4f, 1e-3f, 0.01f, 0.1f, 1.0f};
    size_t i;
    check_bound(float_next_up(TEST_PI));
    check_bound(-float_next_up(TEST_PI));
    for (i = 0; i < sizeof deltas / sizeof deltas[0]; i++) {
        check_bound(TEST_PI + deltas[i]);
        check_bound(-TEST_PI - deltas[i]);
    }
    /* Wrap continuity across the +-pi seam: sin(pi+e) ~= -sin(e) and
     * cos(pi+e) ~= -cos(e) stay inside the bound (check_bound already
     * proved it against libm; this pins the sign structure). */
    {
        float s, c;
        arlo_sincos(TEST_PI + 0.001f, &s, &c);
        TEST_ASSERT_TRUE_MESSAGE(s < 0.0f, "sin just past +pi is negative");
        TEST_ASSERT_TRUE_MESSAGE(c < 0.0f, "cos just past +pi is negative");
        arlo_sincos(-TEST_PI - 0.001f, &s, &c);
        TEST_ASSERT_TRUE_MESSAGE(s > 0.0f, "sin just past -pi is positive");
        TEST_ASSERT_TRUE_MESSAGE(c < 0.0f, "cos just past -pi is negative");
    }
}

/* ----------------------------------------------------- monotonicity ----- */

/* Quadrant monotonicity of the computed values. The sweeps stop 0.01 rad
 * short of each turning point: within that margin the true per-step delta
 * (~1e-5 at step 0.001) is comparable to the float evaluation noise, so
 * strict monotonicity is not meaningful there; the bound checks above
 * cover the margins. */
void test_quadrant_monotonicity(void) {
    float prev_s, prev_c, cur_s, cur_c;
    float t;

    /* sin strictly increasing on [0, pi/2 - 0.01]. */
    arlo_sincos(0.0f, &prev_s, &prev_c);
    for (t = 0.001f; t <= TEST_PI_2 - 0.01f; t += 0.001f) {
        arlo_sincos(t, &cur_s, &cur_c);
        TEST_ASSERT_TRUE_MESSAGE(cur_s > prev_s, "sin increasing on [0, pi/2)");
        prev_s = cur_s;
    }
    /* sin strictly decreasing on [pi/2 + 0.01, pi]. */
    arlo_sincos(TEST_PI_2 + 0.01f, &prev_s, &prev_c);
    for (t = TEST_PI_2 + 0.02f; t <= TEST_PI; t += 0.001f) {
        arlo_sincos(t, &cur_s, &cur_c);
        TEST_ASSERT_TRUE_MESSAGE(cur_s < prev_s, "sin decreasing on (pi/2, pi]");
        prev_s = cur_s;
    }
    /* cos strictly decreasing on [0.01, pi - 0.01]. */
    arlo_sincos(0.01f, &prev_s, &prev_c);
    for (t = 0.02f; t <= TEST_PI - 0.01f; t += 0.001f) {
        arlo_sincos(t, &cur_s, &cur_c);
        TEST_ASSERT_TRUE_MESSAGE(cur_c < prev_c, "cos decreasing on (0, pi)");
        prev_c = cur_c;
    }
}

/* ------------------------------------------------- structural checks ---- */

/* Exact structural symmetry: the fold makes sin odd and cos even by
 * construction, so the components are bit-identical under negation
 * (sin up to sign). */
void test_odd_even_symmetry(void) {
    float s1, c1, s2, c2;
    float t;
    for (t = 0.001f; t < TEST_PI; t += 0.001f) {
        arlo_sincos(t, &s1, &c1);
        arlo_sincos(-t, &s2, &c2);
        TEST_ASSERT_EQUAL_FLOAT(c1, c2);
        TEST_ASSERT_EQUAL_FLOAT(s1, -s2);
    }
}

/* NULL outputs are skipped, not dereferenced; the surviving component is
 * still written. */
void test_null_output_guards(void) {
    float s, c;
    arlo_sincos(1.0f, NULL, NULL); /* must not crash */
    arlo_sincos(1.0f, &s, NULL);
    TEST_ASSERT_TRUE_MESSAGE(fabs((double)s - sin(1.0)) <= ARLO_TEST_BOUND, "s-only write");
    arlo_sincos(1.0f, NULL, &c);
    TEST_ASSERT_TRUE_MESSAGE(fabs((double)c - cos(1.0)) <= ARLO_TEST_BOUND, "c-only write");
}

/* Non-finite inputs are guarded in the wrap: NaN and ±Inf all yield NaN
 * components instead of spinning the wrap loop forever (±Inf regression). */
void test_nonfinite_inputs(void) {
    float s, c;
    arlo_sincos(INFINITY, &s, &c);
    TEST_ASSERT_TRUE_MESSAGE(isnan(s), "sin(+Inf) is NaN");
    TEST_ASSERT_TRUE_MESSAGE(isnan(c), "cos(+Inf) is NaN");
    arlo_sincos(-INFINITY, &s, &c);
    TEST_ASSERT_TRUE_MESSAGE(isnan(s), "sin(-Inf) is NaN");
    TEST_ASSERT_TRUE_MESSAGE(isnan(c), "cos(-Inf) is NaN");
    arlo_sincos(NAN, &s, &c);
    TEST_ASSERT_TRUE_MESSAGE(isnan(s), "sin(NaN) is NaN");
    TEST_ASSERT_TRUE_MESSAGE(isnan(c), "cos(NaN) is NaN");
}

/* A large finite angle below the domain limit terminates the wrap in
 * bounded time and degrades gracefully: the components stay finite (no
 * NaN, no Inf) and stay within [-1, 1]. */
void test_large_finite_angle(void) {
    float s, c;
    arlo_sincos(1e6f, &s, &c);
    TEST_ASSERT_FALSE_MESSAGE(isnan(s) || isinf(s), "sin(1e6) finite");
    TEST_ASSERT_FALSE_MESSAGE(isnan(c) || isinf(c), "cos(1e6) finite");
    TEST_ASSERT_TRUE_MESSAGE(fabsf(s) <= 1.0f && fabsf(c) <= 1.0f, "1e6 in range");
    arlo_sincos(-1e6f, &s, &c);
    TEST_ASSERT_FALSE_MESSAGE(isnan(s) || isinf(s), "sin(-1e6) finite");
    TEST_ASSERT_FALSE_MESSAGE(isnan(c) || isinf(c), "cos(-1e6) finite");
    TEST_ASSERT_TRUE_MESSAGE(fabsf(s) <= 1.0f && fabsf(c) <= 1.0f, "-1e6 in range");
}

/* Regression (independent review, arlo_sincos stall): the old
 * subtract-2*pi loop never terminated once ulp(t) > 2*(2*pi) — every
 * float above 2^27 + 16, e.g. 1e30f — because the subtraction rounded
 * back to t. The wrap now classifies |theta| >= 2^27 as unusable (ulp at
 * 2^27 is 16 > 2*pi: no float reduction can resolve such an angle
 * modulo a turn) and returns NaN immediately, so these inputs terminate
 * in O(1) — this test is the timeout guard: it would hang forever on the
 * pre-fix code. */
void test_huge_finite_angle_returns_nan(void) {
    float s, c;
    const float huge[] = {134217728.0f, /* 2^27: domain limit */
                          134217744.0f, /* 2^27 + 16: first old-code stall */
                          268435456.0f, /* 2^28 */
                          1e30f,        -1e30f, 3.40282347e+38f /* FLT_MAX */};
    for (unsigned i = 0; i < sizeof huge / sizeof huge[0]; i++) {
        arlo_sincos(huge[i], &s, &c);
        TEST_ASSERT_TRUE_MESSAGE(isnan(s), "sin(huge) is NaN");
        TEST_ASSERT_TRUE_MESSAGE(isnan(c), "cos(huge) is NaN");
        arlo_sincos(-huge[i], &s, &c);
        TEST_ASSERT_TRUE_MESSAGE(isnan(s), "sin(-huge) is NaN");
        TEST_ASSERT_TRUE_MESSAGE(isnan(c), "cos(-huge) is NaN");
    }
    /* Just below the limit the wrap still terminates with finite output
     * (old code: ~18M subtractions at 2^27; now O(1)). */
    arlo_sincos(134217720.0f, &s, &c);
    TEST_ASSERT_FALSE_MESSAGE(isnan(s) || isinf(s), "sin(2^27-8) finite");
    TEST_ASSERT_FALSE_MESSAGE(isnan(c) || isinf(c), "cos(2^27-8) finite");
}

/* ==================== Part 2: fixed-dt integrator ======================== */

/* Protocol §4.1(5) pose bound for the circular reference trajectory and
 * every case class: max abs error <= 1e-3 m per x, y and <= 1e-3 rad for
 * theta, against a double + libm ground-truth integration of the same
 * frozen §4.1(4) midpoint model. */
#define ODOM_BOUND 1e-3
/* Forward-conversion bound: float rounding only (values here are O(1)). */
#define VW_BOUND 1e-6
#define GT_TWO_PI (2.0 * TEST_PI_D)

/* Kinematic parameters (test-authored values; E5's config store supplies
 * the real kin.* keys): r = 50 mm, L = 150 mm, cpr = 2000 x4 counts/rev. */
static const arlo_odom_params_t odom_params = {0.05f, 0.15f, 2000.0f};

/* Ground-truth heading wrap to (-pi, pi] in double (same convention the
 * core normalizes to, protocol §4.1(4)). */
static void gt_wrap_pi(double *t) {
    while (*t > TEST_PI_D) {
        *t -= GT_TWO_PI;
    }
    while (*t <= -TEST_PI_D) {
        *t += GT_TWO_PI;
    }
}

/* One ground-truth tick: §4.1(4) midpoint rule, double arithmetic, libm
 * trig, fed the same integer count deltas the core saw. */
static void gt_tick(int32_t dl, int32_t dr, double *x, double *y, double *th) {
    double k = GT_TWO_PI * (double)odom_params.r / (double)odom_params.cpr;
    double dd_l = k * (double)dl;
    double dd_r = k * (double)dr;
    double dd = (dd_l + dd_r) / 2.0;
    double dth = (dd_r - dd_l) / (double)odom_params.L;
    *x += dd * cos(*th + dth / 2.0);
    *y += dd * sin(*th + dth / 2.0);
    *th += dth;
    gt_wrap_pi(th);
}

/* Fold an angle difference into [-pi, pi] so a comparison across the
 * +-pi seam measures the short way around. */
static double ang_diff(double a) {
    while (a > TEST_PI_D) {
        a -= GT_TWO_PI;
    }
    while (a < -TEST_PI_D) {
        a += GT_TWO_PI;
    }
    return a;
}

/* One pose bound check against the ground truth. */
static void check_pose_vs_gt(const arlo_odom_t *o, double gx, double gy, double gth,
                             const char *where) {
    char msg[160];
    double ex = fabs((double)o->x - gx);
    double ey = fabs((double)o->y - gy);
    double et = fabs(ang_diff((double)o->theta - gth));
    if (ex > worst_pose_err) {
        worst_pose_err = ex;
    }
    if (ey > worst_pose_err) {
        worst_pose_err = ey;
    }
    if (et > worst_pose_err) {
        worst_pose_err = et;
    }
    snprintf(msg, sizeof msg, "%s: ex=%.3e ey=%.3e et=%.3e", where, ex, ey, et);
    TEST_ASSERT_TRUE_MESSAGE(ex <= ODOM_BOUND, msg);
    TEST_ASSERT_TRUE_MESSAGE(ey <= ODOM_BOUND, msg);
    TEST_ASSERT_TRUE_MESSAGE(et <= ODOM_BOUND, msg);
}

/* theta is reported normalized to (-pi, pi] (§4.1(4)). */
static void check_theta_range(const arlo_odom_t *o) {
    char msg[96];
    snprintf(msg, sizeof msg, "theta=%.9g in (-pi,pi]", (double)o->theta);
    TEST_ASSERT_TRUE_MESSAGE((double)o->theta > -TEST_PI_D, msg);
    TEST_ASSERT_TRUE_MESSAGE((double)o->theta <= TEST_PI_D, msg);
}

/* ------------------------------------------------ case class 1: straight -- */

/* Equal counts both wheels: straight line along +x, theta pinned at 0.
 * Checked per tick against the ground truth and against the closed form
 * (total distance = 2*pi*r*N_total/cpr) plus the instantaneous v/w. */
void test_odom_straight_line(void) {
    arlo_odom_t o;
    double gx = 0.0, gy = 0.0, gth = 0.0;
    int32_t l = 0, r = 0;
    int i;
    arlo_odom_init(&o, &odom_params);
    for (i = 0; i < 100; i++) {
        l += 10;
        r += 10;
        arlo_odom_update(&o, l, r);
        gt_tick(10, 10, &gx, &gy, &gth);
        check_pose_vs_gt(&o, gx, gy, gth, "straight");
        check_theta_range(&o);
    }
    {
        double dist = GT_TWO_PI * 0.05 * (double)(100 * 10) / 2000.0; /* pi/2 m */
        double vgt = 0.05 * GT_TWO_PI * 500.0 / 2000.0;               /* cps=500 */
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)o.x - dist) <= ODOM_BOUND, "x == distance");
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)o.y) <= ODOM_BOUND, "y == 0");
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)o.theta) <= ODOM_BOUND, "theta == 0");
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)o.v - vgt) <= 1e-5, "v matches cps->v");
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)o.w) <= 1e-5, "w == 0");
    }
}

/* ------------------------------------------------ case class 2: rotation -- */

/* Opposite counts (dd = 0 exactly): pure in-place rotation (CCW: left
 * wheel back, right wheel forward), x and y stay bit-exactly zero, theta
 * integrates dtheta = (dd_r - dd_l)/L. */
void test_odom_pure_rotation(void) {
    arlo_odom_t o;
    double gx = 0.0, gy = 0.0, gth = 0.0;
    int32_t l = 0, r = 0;
    int i;
    arlo_odom_init(&o, &odom_params);
    for (i = 0; i < 100; i++) {
        l -= 12;
        r += 12;
        arlo_odom_update(&o, l, r);
        gt_tick(-12, 12, &gx, &gy, &gth);
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, o.x, "pure rotation x == 0 exactly");
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, o.y, "pure rotation y == 0 exactly");
        check_pose_vs_gt(&o, gx, gy, gth, "rotation");
        check_theta_range(&o);
    }
    {
        /* cps_l = -600, cps_r = +600 -> v = 0, w > 0 (CCW). */
        double wgt = 0.05 * (GT_TWO_PI * 600.0 / 2000.0 - GT_TWO_PI * -600.0 / 2000.0) / 0.15;
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)o.v) <= 1e-5, "v == 0");
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)o.w - wgt) <= 1e-5, "w matches cps->w");
    }
}

/* -------------------------------------------------- case class 3: arc ---- */

/* Unequal same-sign counts: an arc. Per-tick ground-truth comparison
 * (midpoint rule keeps the per-tick chord error second order). */
void test_odom_arc(void) {
    arlo_odom_t o;
    double gx = 0.0, gy = 0.0, gth = 0.0;
    int32_t l = 0, r = 0;
    int i;
    arlo_odom_init(&o, &odom_params);
    for (i = 0; i < 60; i++) {
        l += 10;
        r += 15;
        arlo_odom_update(&o, l, r);
        gt_tick(10, 15, &gx, &gy, &gth);
        check_pose_vs_gt(&o, gx, gy, gth, "arc");
        check_theta_range(&o);
    }
}

/* --------------------------------------- case class 4: theta wrap at pi --- */

/* Rotate past +pi: theta must wrap onto the negative side, stay in
 * (-pi, pi] every tick, and keep matching the ground truth across the seam
 * (compared folded, so the wrap itself is what is checked). Also pins the
 * (-pi, pi] endpoint convention: a pose sitting at exactly -pi normalizes
 * to +pi on the next (zero-count) tick. */
void test_odom_theta_wrap_at_pi(void) {
    arlo_odom_t o;
    double gx = 0.0, gy = 0.0, gth = 0.0;
    int32_t l = 0, r = 0;
    int i;
    int wrapped = 0;
    float prev = 0.0f;
    arlo_odom_init(&o, &odom_params);
    for (i = 0; i < 160; i++) { /* ~0.0251 rad/tick CCW -> crosses +pi near tick 125 */
        l -= 12;
        r += 12;
        arlo_odom_update(&o, l, r);
        gt_tick(-12, 12, &gx, &gy, &gth);
        check_pose_vs_gt(&o, gx, gy, gth, "wrap-at-pi");
        check_theta_range(&o);
        if (prev > 3.0f && o.theta < -3.0f) {
            wrapped = 1; /* the +pi -> -pi seam crossing happened */
        }
        prev = o.theta;
    }
    TEST_ASSERT_TRUE_MESSAGE(wrapped, "theta actually wrapped past +pi");
    /* (-pi, pi] endpoint: park theta at exactly -pi, integrate a zero
     * tick, expect the +pi representative. */
    o.theta = -TEST_PI;
    arlo_odom_update(&o, l, r);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(TEST_PI, o.theta, "-pi normalizes to +pi");
}

/* ------------------------------------------- case class 5: negative counts */

/* 5a: driving backwards — straight line along -x. */
void test_odom_negative_counts(void) {
    arlo_odom_t o;
    double gx = 0.0, gy = 0.0, gth = 0.0;
    int32_t l = 0, r = 0;
    int i;
    arlo_odom_init(&o, &odom_params);
    for (i = 0; i < 100; i++) {
        l -= 10;
        r -= 10;
        arlo_odom_update(&o, l, r);
        gt_tick(-10, -10, &gx, &gy, &gth);
        check_pose_vs_gt(&o, gx, gy, gth, "negative");
        check_theta_range(&o);
    }
    {
        double dist = GT_TWO_PI * 0.05 * (double)(100 * 10) / 2000.0;
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)o.x + dist) <= ODOM_BOUND, "x == -distance");
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)o.y) <= ODOM_BOUND, "y == 0");
    }
}

/* 5b: wrap-safe i32 delta math — the same count-delta sequence started at
 * 0 and started just below INT32_MAX (so the counters roll over) must give
 * bit-identical poses: dN = (int32_t)(now - last) is overflow-immune.
 * The rolled-over counters advance through uint32_t so the test itself
 * has no signed overflow (the hardware counter wraps the same way). */
static int32_t cnt_add(int32_t c, int32_t d) {
    return (int32_t)((uint32_t)c + (uint32_t)d);
}

void test_odom_i32_counter_rollover(void) {
    arlo_odom_t a;
    arlo_odom_t b;
    int32_t la = 0, ra = 0;
    int32_t lb = INT32_MAX - 500, rb = INT32_MAX - 900;
    int i;
    arlo_odom_init(&a, &odom_params);
    arlo_odom_init(&b, &odom_params);
    /* b's counters were already running when the integrator started
     * tracking: install the rolled-over baseline directly. */
    b.enc_l = lb;
    b.enc_r = rb;
    for (i = 0; i < 100; i++) {
        la += 10;
        ra += 14;
        lb = cnt_add(lb, 10); /* rolls both b counters past INT32_MAX */
        rb = cnt_add(rb, 14);
        arlo_odom_update(&a, la, ra);
        arlo_odom_update(&b, lb, rb);
        TEST_ASSERT_EQUAL_FLOAT(a.x, b.x);
        TEST_ASSERT_EQUAL_FLOAT(a.y, b.y);
        TEST_ASSERT_EQUAL_FLOAT(a.theta, b.theta);
    }
    /* And the rolled-over run still matches the ground truth. */
    {
        double gx = 0.0, gy = 0.0, gth = 0.0;
        int j;
        for (j = 0; j < 100; j++) {
            gt_tick(10, 14, &gx, &gy, &gth);
        }
        check_pose_vs_gt(&b, gx, gy, gth, "rollover");
    }
}

/* ------------------------------------- circular reference trajectory ------ */

/* The protocol §4.1(5) acceptance trajectory: dN = (10, 15) per tick makes
 * dtheta = 2*pi/1200 rad per tick exactly, so 1200 ticks (24 s at the
 * 20 ms tick) close one full circle of radius 0.375 m. The float core is
 * compared to the double + libm ground truth every tick; the worst error
 * must stay inside the 1e-3 m / 1e-3 rad bound. */
void test_odom_circular_vs_libm(void) {
    arlo_odom_t o;
    double gx = 0.0, gy = 0.0, gth = 0.0;
    int32_t l = 0, r = 0;
    int i;
    arlo_odom_init(&o, &odom_params);
    for (i = 0; i < 1200; i++) {
        l += 10;
        r += 15;
        arlo_odom_update(&o, l, r);
        gt_tick(10, 15, &gx, &gy, &gth);
        check_pose_vs_gt(&o, gx, gy, gth, "circle");
        check_theta_range(&o);
    }
    printf("  circular 1200 ticks: worst pose err=%.3e (bound %.0e)\n", worst_pose_err, ODOM_BOUND);
    /* Sanity: the ground-truth circle itself closes near the origin. */
    TEST_ASSERT_TRUE_MESSAGE(fabs(gx) < 1e-6 && fabs(gy) < 1e-6, "ground truth closes");
}

/* ------------------------------------------------ forward conversion ------ */

/* §4.1(2) cps -> v/w against libm double ground truth, incl. negative and
 * mixed-sign cps, plus the NULL guards. */
void test_odom_forward_conversion(void) {
    static const float cps[][2] = {{0.0f, 0.0f},      {100.0f, 100.0f}, {-100.0f, 100.0f},
                                   {500.0f, -250.0f}, {0.0f, -800.0f},  {-333.0f, -777.0f}};
    size_t i;
    for (i = 0; i < sizeof cps / sizeof cps[0]; i++) {
        char msg[96];
        float v, w;
        double wl = GT_TWO_PI * (double)cps[i][0] / 2000.0;
        double wr = GT_TWO_PI * (double)cps[i][1] / 2000.0;
        double vgt = 0.05 * (wl + wr) / 2.0;
        double wgt = 0.05 * (wr - wl) / 0.15;
        arlo_odom_cps_to_vw(&odom_params, cps[i][0], cps[i][1], &v, &w);
        snprintf(msg, sizeof msg, "cps=(%g,%g) v err=%.3e", (double)cps[i][0], (double)cps[i][1],
                 fabs((double)v - vgt));
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)v - vgt) <= VW_BOUND, msg);
        snprintf(msg, sizeof msg, "cps=(%g,%g) w err=%.3e", (double)cps[i][0], (double)cps[i][1],
                 fabs((double)w - wgt));
        TEST_ASSERT_TRUE_MESSAGE(fabs((double)w - wgt) <= VW_BOUND, msg);
    }
    /* NULL guards: skipped outputs, not dereferenced. */
    {
        float v = 0.0f;
        float w = 0.0f;
        arlo_odom_cps_to_vw(NULL, 1.0f, 2.0f, &v, &w); /* must not crash */
        arlo_odom_cps_to_vw(&odom_params, 100.0f, 200.0f, NULL, &w);
        TEST_ASSERT_TRUE(w != 0.0f);
        arlo_odom_cps_to_vw(&odom_params, 100.0f, 200.0f, &v, NULL);
        TEST_ASSERT_TRUE(v != 0.0f);
    }
}

/* ------------------------------------------------ fixed-dt skipped ticks -- */

/* Fixed-dt: a stall is N zero-count integrations, never one giant
 * step. Run A drives 100 ticks; run B drives 50, then receives NO new
 * counts for 7 ticks (the skipped-tick pattern), then the same remaining
 * 50 ticks. B's pose must not move at all during the stall (no giant
 * step), and the final poses must be bit-identical: N skipped ticks are
 * exactly N zero-count ticks.
 *
 * Plan/decision IDs: B10
 */
void test_odom_skipped_ticks(void) {
    arlo_odom_t a;
    arlo_odom_t b;
    int32_t l = 0, r = 0;
    int i;
    float x0, y0, th0;
    arlo_odom_init(&a, &odom_params);
    arlo_odom_init(&b, &odom_params);
    for (i = 0; i < 50; i++) {
        l += 10;
        r += 14;
        arlo_odom_update(&a, l, r);
        arlo_odom_update(&b, l, r);
    }
    x0 = b.x;
    y0 = b.y;
    th0 = b.theta;
    for (i = 0; i < 7; i++) { /* stall: same counts, 7 zero-count ticks */
        arlo_odom_update(&b, l, r);
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(x0, b.x, "no drift during stall (x)");
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(y0, b.y, "no drift during stall (y)");
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(th0, b.theta, "no drift during stall (theta)");
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, b.v, "stall measures v == 0");
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, b.w, "stall measures w == 0");
    }
    for (i = 0; i < 50; i++) {
        l += 10;
        r += 14;
        arlo_odom_update(&a, l, r);
        arlo_odom_update(&b, l, r);
    }
    TEST_ASSERT_EQUAL_FLOAT(a.x, b.x);
    TEST_ASSERT_EQUAL_FLOAT(a.y, b.y);
    TEST_ASSERT_EQUAL_FLOAT(a.theta, b.theta);
    TEST_ASSERT_EQUAL_FLOAT(a.v, b.v);
    TEST_ASSERT_EQUAL_FLOAT(a.w, b.w);
}

/* ------------------------------------------------ clear independence ------ */

/* ODOM_CLEAR zeroes x, y, theta, v, w and leaves the counters; ENC_CLEAR
 * zeroes the counters and leaves the pose (§4.1(1): independent). */
void test_odom_clears_independent(void) {
    arlo_odom_t o;
    int32_t l = 0, r = 0;
    int i;
    arlo_odom_init(&o, &odom_params);
    for (i = 0; i < 20; i++) {
        l += 10;
        r += 15;
        arlo_odom_update(&o, l, r);
    }
    TEST_ASSERT_TRUE(o.x != 0.0f && o.theta != 0.0f); /* drove somewhere */

    /* ODOM_CLEAR: pose zeroed, counters kept — the next tick with the
     * same counts integrates nothing (dN = 0 against the kept baseline). */
    arlo_odom_clear_pose(&o);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, o.x);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, o.y);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, o.theta);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, o.v);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, o.w);
    TEST_ASSERT_EQUAL_INT32(l, o.enc_l);
    TEST_ASSERT_EQUAL_INT32(r, o.enc_r);
    arlo_odom_update(&o, l, r);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, o.x);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, o.y);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, o.theta);

    /* Drive again, then ENC_CLEAR: counters zeroed, pose kept. */
    for (i = 0; i < 10; i++) {
        l += 10;
        r += 10;
        arlo_odom_update(&o, l, r);
    }
    {
        float x0 = o.x, y0 = o.y, th0 = o.theta;
        arlo_odom_clear_counters(&o);
        TEST_ASSERT_EQUAL_INT32(0, o.enc_l);
        TEST_ASSERT_EQUAL_INT32(0, o.enc_r);
        TEST_ASSERT_EQUAL_FLOAT(x0, o.x);
        TEST_ASSERT_EQUAL_FLOAT(y0, o.y);
        TEST_ASSERT_EQUAL_FLOAT(th0, o.theta);
    }
    /* After ENC_CLEAR the baseline restarts at 0: a fresh near-zero count
     * pair integrates only its own small delta (no giant dN from the old
     * baseline). */
    {
        float x0 = o.x;
        arlo_odom_update(&o, 5, 5);
        TEST_ASSERT_TRUE(o.x > x0);
        TEST_ASSERT_TRUE((double)(o.x - x0) < 0.01); /* one small tick, not 20 */
    }
    /* NULL guards across the integrator API. */
    arlo_odom_init(NULL, &odom_params);
    arlo_odom_update(NULL, 1, 1);
    arlo_odom_clear_pose(NULL);
    arlo_odom_clear_counters(NULL);
}

/* Documented failure mode (ADR-0013 amendment 2026-12-25, review P2):
 * a corrupted encoder delta large enough to push |dtheta| >= 2^27 (only
 * possible with a ~2^30 count jump — the config store bounds
 * track_width >= 0.05 m and cpr >= 100 make legal parameters unable to
 * reach it with physical counts) propagates NaN into x, y, theta with no
 * diagnostic. The call must RETURN (sincos is O(1) for every input — this
 * is the no-hang guard) and arlo_odom_clear_pose must recover. Worst-case
 * legal params r=0.5, L=0.05, cpr=100; +-2^30 count jump gives
 * |dtheta| ~ 1.3e9 >= 2^27. */
void test_odom_huge_dtheta_nan_pose_recovers(void) {
    arlo_odom_t o;
    arlo_odom_init(&o, &(arlo_odom_params_t){0.5f, 0.05f, 100.0f});
    arlo_odom_update(&o, -1073741824, 1073741824); /* +-2^30 jump */
    TEST_ASSERT_TRUE_MESSAGE(isnan(o.x), "huge dtheta: x is NaN");
    TEST_ASSERT_TRUE_MESSAGE(isnan(o.y), "huge dtheta: y is NaN");
    TEST_ASSERT_TRUE_MESSAGE(isnan(o.theta), "huge dtheta: theta is NaN");
    /* Recovery: clear pose, then a normal tick integrates finite again. */
    arlo_odom_clear_pose(&o);
    arlo_odom_update(&o, -1073741814, 1073741834); /* +10 counts each */
    TEST_ASSERT_FALSE_MESSAGE(isnan(o.x) || isinf(o.x), "recovered x finite");
    TEST_ASSERT_FALSE_MESSAGE(isnan(o.y) || isinf(o.y), "recovered y finite");
    TEST_ASSERT_FALSE_MESSAGE(isnan(o.theta) || isinf(o.theta), "recovered theta finite");
}

/* ------------------------------------------------------------- main ----- */

#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_sweep_neg_pi_to_pi);
    RUN_CASE(test_seeded_random_angles);
    RUN_CASE(test_edge_exact_values);
    RUN_CASE(test_wrap_just_past_pi);
    RUN_CASE(test_quadrant_monotonicity);
    RUN_CASE(test_odd_even_symmetry);
    RUN_CASE(test_null_output_guards);
    RUN_CASE(test_nonfinite_inputs);
    RUN_CASE(test_large_finite_angle);
    RUN_CASE(test_huge_finite_angle_returns_nan);
    RUN_CASE(test_odom_straight_line);
    RUN_CASE(test_odom_pure_rotation);
    RUN_CASE(test_odom_arc);
    RUN_CASE(test_odom_theta_wrap_at_pi);
    RUN_CASE(test_odom_negative_counts);
    RUN_CASE(test_odom_i32_counter_rollover);
    RUN_CASE(test_odom_circular_vs_libm);
    RUN_CASE(test_odom_forward_conversion);
    RUN_CASE(test_odom_skipped_ticks);
    RUN_CASE(test_odom_clears_independent);
    RUN_CASE(test_odom_huge_dtheta_nan_pose_recovers);
    return (int)UNITY_END();
}
