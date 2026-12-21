/* test_odom.c — Unity suite for the core odom module (bead arlobot-x85.5.2,
 * E4-i; ADR-0013 decision A6, protocol §4.1(4)-(5)).
 *
 * Enforces the ADR-0013 accuracy bound — max absolute error <= 5e-7 per
 * component — against libm, which is linked in THIS test binary only
 * (the core stays libm-free):
 *  - dense sweep of [-pi, pi] at 0.0005 rad (half the ADR's 0.001 max step),
 *  - 100k seeded random angles over [-2pi, 2pi] (exercises the wrap path;
 *    the single two-pi subtraction is exact over this range),
 *  - edge cases: exact 0, +-pi/2, +-pi, +-2pi and values just past +-pi,
 *  - quadrant monotonicity of the computed sin/cos,
 *  - exact structural properties: odd/even symmetry, NULL-output guards.
 *
 * The coefficients deviate from the ADR's 7th-order prescription (9th
 * order) — see odom.h for the proof summary and approval record.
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

/* ------------------------------------------------------------- main ----- */

#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    UNITY_BEGIN();
    RUN_CASE(test_sweep_neg_pi_to_pi);
    RUN_CASE(test_seeded_random_angles);
    RUN_CASE(test_edge_exact_values);
    RUN_CASE(test_wrap_just_past_pi);
    RUN_CASE(test_quadrant_monotonicity);
    RUN_CASE(test_odd_even_symmetry);
    RUN_CASE(test_null_output_guards);
    return (int)UNITY_END();
}
