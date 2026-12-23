/* test_plant.c — Unity suite for the sim motor plant (bead
 * arlobot-v71.1.4.1, S1-iv-a; cal-capture-v0 §10): the first-order step
 * response converges to the ground-truth PWM->CPS curve within tolerance,
 * and the encoder quantization floor behaves per §10 (30-cps absolute
 * floor: sub-floor rates never advance the counters).
 */
#include <stdint.h>
#include <stdio.h>

#include "plant.h"
#include "unity.h"

/* Sim defaults (mirrors adapters/sim/main.c): full-scale +-500 us at
 * ~4500 cps, tau = 60 ms, 20 ms tick, cpr = 1000, r = 0.035 m. */
static const arlo_sim_plant_params_t plant_params = {
    9.0f, 60.0f, 20.0f, 1000.0f, 0.035f, 30.0f,
};

static arlo_sim_plant_t plant;

void setUp(void) {
    arlo_sim_plant_init(&plant, &plant_params);
}

void tearDown(void) {}

/* Run n ticks of constant PWM on the left wheel. */
static void step_left(int pwm_us, int n) {
    for (int i = 0; i < n; i++) {
        arlo_sim_plant_step(&plant, pwm_us, 0);
    }
}

/* A zero command from rest is a fixed point (the robot stands still). */
void test_zero_input_stays_still(void) {
    step_left(0, 100);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, plant.left.cps);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, plant.left.cps_meas);
    TEST_ASSERT_EQUAL_INT(0, plant.left.enc);
    TEST_ASSERT_EQUAL_INT(0, plant.right.enc);
}

/* Step response: a held PWM converges to the ground-truth curve
 * cps_ss = k * pwm within the cal-capture recovery tolerance (max(2 %,
 * 50 cps)) after ~5 tau, and the approach is monotone. */
void test_step_response_converges(void) {
    const int pwm = 200; /* ground truth: 9 * 200 = 1800 cps */
    const float truth = 1800.0f;
    const float tol = 50.0f; /* max(2 % of 1800 = 36, 50) = 50 cps */
    float prev = -1.0f;

    for (int i = 0; i < 25; i++) { /* 500 ms = 8.3 tau */
        arlo_sim_plant_step(&plant, pwm, 0);
        TEST_ASSERT_TRUE(plant.left.cps >= prev); /* monotone rise */
        prev = plant.left.cps;
    }
    TEST_ASSERT_FLOAT_WITHIN(tol, truth, plant.left.cps);
    /* omega is the cps->rad/s forward conversion of §4.1(2). */
    TEST_ASSERT_TRUE(plant.left.omega > 0.0f);
}

/* The floor: a steady rate below 30 cps reports zero and never advances
 * the integer counters (cal-capture §10 / §4 quantization floor). */
void test_quantization_floor_blocks_counts(void) {
    /* k=9 cps/us: 3 us -> 27 cps steady state, under the 30-cps floor. */
    step_left(3, 500);                        /* 10 s: fully settled */
    TEST_ASSERT_TRUE(plant.left.cps > 20.0f); /* physics still spins */
    TEST_ASSERT_TRUE(plant.left.cps < plant_params.floor_cps);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, plant.left.cps_meas);
    TEST_ASSERT_EQUAL_INT(0, plant.left.enc);
}

/* Just above the floor the counts advance at the measured rate: 5 us ->
 * 45 cps -> 0.9 counts/tick, so 100 ticks (2 s) accumulate ~90 counts
 * (quantization drops at most one count per tick of remainder carry). */
void test_counts_advance_above_floor(void) {
    step_left(5, 100);
    int expected = (int)(45.0f * 2.0f); /* cps * seconds */
    TEST_ASSERT_TRUE(plant.left.enc > expected - 10);
    TEST_ASSERT_TRUE(plant.left.enc < expected + 10);
    TEST_ASSERT_TRUE(plant.left.cps_meas >= plant_params.floor_cps);
}

/* Negative PWM drives the counter down (forward = increasing, §4.1(1)). */
void test_negative_pwm_runs_backward(void) {
    step_left(-200, 25);
    TEST_ASSERT_TRUE(plant.left.enc < 0);
    TEST_ASSERT_TRUE(plant.left.cps < 0.0f);
}

/* Determinism: the same command sequence yields bit-identical state
 * (cal-capture CI replays depend on it — no RNG in the plant). */
void test_deterministic_replay(void) {
    arlo_sim_plant_t other;
    arlo_sim_plant_init(&other, &plant_params);
    const int seq[] = {0, 100, 300, 500, 500, 250, -120, 0};
    for (int i = 0; i < 8; i++) {
        arlo_sim_plant_step(&plant, seq[i], -seq[i]);
        arlo_sim_plant_step(&other, seq[i], -seq[i]);
    }
    TEST_ASSERT_EQUAL_INT(plant.left.enc, other.left.enc);
    TEST_ASSERT_EQUAL_INT(plant.right.enc, other.right.enc);
    TEST_ASSERT_EQUAL_FLOAT(plant.left.cps, other.left.cps);
    TEST_ASSERT_EQUAL_FLOAT(plant.right.cps, other.right.cps);
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_zero_input_stays_still);
    RUN_CASE(test_step_response_converges);
    RUN_CASE(test_quantization_floor_blocks_counts);
    RUN_CASE(test_counts_advance_above_floor);
    RUN_CASE(test_negative_pwm_runs_backward);
    RUN_CASE(test_deterministic_replay);
    return (int)UNITY_END();
}
