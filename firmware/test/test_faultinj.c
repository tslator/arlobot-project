/* test_faultinj.c — Unity suite for the sim fault-injection hooks
 * (cal-capture-v0 §10 fault case). Built only
 * with -DARLO_FAULT_INJECTION=1 (see firmware/CMakeLists.txt): the seeded
 * plant stall reproduces deterministically from the seed — same seed =>
 * same derived schedule and bit-identical plant replay — and the stall
 * window freezes the stalled wheel (omega/enc) while the PWM stays applied.
 * The default-binary symbol check is a separate CTest (faultinj_symbol_check).
 *
 * The plant-stall-only env pins (ARLO_SIM_STALL_START_MS
 * / ARLO_SIM_STALL_DURATION_MS) are covered here for parsing, precedence
 * and the unchanged seed envelope. The "pins alone do not arm the
 * superloop-hang fault" leg is not observable from this unit test (the
 * hang lives in main.c), so test/test_fi_stall_pin.py covers it
 * end-to-end: the fi build with only the pins set keeps its link up past
 * the pinned window with no wdt_reset FAULT frame.
 *
 * Spec scenario IDs: S5
 */
#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "faultinj.h"
#include "plant.h"
#include "unity.h"

/* Sim defaults (mirrors adapters/sim/main.c + test_plant.c). */
static const arlo_sim_plant_params_t plant_params = {
    9.0f, 60.0f, 20.0f, 1000.0f, 0.035f, 30.0f,
};

static arlo_sim_plant_t plant;

void setUp(void) {
    /* Keep the env self-arm from interfering with explicit test arms. */
    unsetenv("ARLO_SIM_STALL_SEED");
    unsetenv("ARLO_SIM_STALL_AFTER_MS");
    unsetenv("ARLO_SIM_STALL_START_MS");
    unsetenv("ARLO_SIM_STALL_DURATION_MS");
    unsetenv("ARLO_SIM_STALL_TRIGGER_CPS");
    arlo_faultinj_disarm();
    arlo_sim_plant_init(&plant, &plant_params);
}

void tearDown(void) {}

/* Mirror the main.c control_tick call order: plant step, then the hook
 * with the tick's pre-increment uptime (tick i runs at uptime i*20 ms). */
static void tick(arlo_sim_plant_t *p, uint32_t uptime_ms, int pwm_us) {
    arlo_sim_plant_step(p, pwm_us, pwm_us);
    arlo_faultinj_plant_hook(p, uptime_ms);
}

/* Replay n ticks of constant PWM under `seed` and report the end state. */
static void replay(uint32_t seed, int n, int pwm_us, int32_t *enc_l, int32_t *enc_r, float *cps_l,
                   float *cps_r) {
    arlo_sim_plant_t p;
    arlo_sim_plant_init(&p, &plant_params);
    arlo_faultinj_arm(seed, 0u);
    for (int i = 0; i < n; i++) {
        tick(&p, (uint32_t)i * 20u, pwm_us);
    }
    *enc_l = p.left.enc;
    *enc_r = p.right.enc;
    *cps_l = p.left.cps;
    *cps_r = p.right.cps;
}

/* The same seed derives the same stall schedule, run after run. */
void test_same_seed_same_schedule(void) {
    int w1, w2;
    uint32_t s1, d1, s2, d2;

    arlo_faultinj_arm(0xC0FFEEu, 0u);
    arlo_faultinj_schedule(&w1, &s1, &d1);
    arlo_faultinj_arm(0xC0FFEEu, 0u);
    arlo_faultinj_schedule(&w2, &s2, &d2);

    TEST_ASSERT_EQUAL_INT(w1, w2);
    TEST_ASSERT_EQUAL_UINT32(s1, s2);
    TEST_ASSERT_EQUAL_UINT32(d1, d2);
    /* Schedule stays inside the documented derivation ranges. */
    TEST_ASSERT_TRUE(w1 == 0 || w1 == 1);
    TEST_ASSERT_TRUE(s1 >= 500u && s1 <= 2500u);
    TEST_ASSERT_TRUE(d1 >= 200u && d1 <= 1000u);
}

/* The same seed replays bit-identically (encoders and lag states). */
void test_same_seed_bit_identical_replay(void) {
    int32_t a_l, a_r, b_l, b_r;
    float a_cl, a_cr, b_cl, b_cr;

    replay(42u, 300, 200, &a_l, &a_r, &a_cl, &a_cr);
    replay(42u, 300, 200, &b_l, &b_r, &b_cl, &b_cr);

    TEST_ASSERT_EQUAL_INT32(a_l, b_l);
    TEST_ASSERT_EQUAL_INT32(a_r, b_r);
    TEST_ASSERT_TRUE(a_cl == b_cl); /* exact float equality, not tolerance */
    TEST_ASSERT_TRUE(a_cr == b_cr);
}

/* The stall window freezes the seeded wheel (omega/cps/enc pinned) while
 * the PWM stays applied, and the other wheel keeps running. */
void test_stall_window_freezes_wheel(void) {
    int wheel;
    uint32_t start, dur;
    arlo_sim_plant_wheel_t *stalled;
    arlo_sim_plant_wheel_t *free_wheel;
    int32_t frozen_enc;

    arlo_faultinj_arm(7u, 100u); /* pin the start to 100 ms for the test */
    arlo_faultinj_schedule(&wheel, &start, &dur);
    TEST_ASSERT_EQUAL_UINT32(100u, start);

    /* Spin both wheels up before the window (uptime 0..80 ms). */
    for (int i = 0; i < 5; i++) {
        tick(&plant, (uint32_t)i * 20u, 200);
    }
    stalled = wheel == 0 ? &plant.left : &plant.right;
    free_wheel = wheel == 0 ? &plant.right : &plant.left;
    frozen_enc = stalled->enc;

    /* Five ticks inside the window (uptime 100..180 ms), PWM still 200. */
    for (int i = 0; i < 5; i++) {
        tick(&plant, 100u + (uint32_t)i * 20u, 200);
        TEST_ASSERT_EQUAL_FLOAT(0.0f, stalled->cps);
        TEST_ASSERT_EQUAL_FLOAT(0.0f, stalled->omega);
        TEST_ASSERT_EQUAL_FLOAT(0.0f, stalled->cps_meas);
        TEST_ASSERT_EQUAL_INT32(frozen_enc, stalled->enc);
    }
    /* The unstalled wheel keeps advancing (both wheels got the same PWM). */
    TEST_ASSERT_TRUE(free_wheel->enc > 0);
}

/* After the window the stalled wheel spins back up and its encoder
 * advances again (the stall is a window, not a permanent kill). */
void test_stall_releases_after_window(void) {
    int wheel;
    uint32_t start, dur;
    arlo_sim_plant_wheel_t *stalled;
    int32_t enc_at_release;

    arlo_faultinj_arm(7u, 100u);
    arlo_faultinj_schedule(&wheel, &start, &dur);

    for (uint32_t t = 0; t < start + dur; t += 20u) {
        tick(&plant, t, 200);
    }
    stalled = wheel == 0 ? &plant.left : &plant.right;
    enc_at_release = stalled->enc;

    for (int i = 0; i < 25; i++) { /* 500 ms past the window */
        tick(&plant, start + dur + (uint32_t)i * 20u, 200);
    }
    TEST_ASSERT_TRUE(stalled->cps > plant_params.floor_cps);
    TEST_ASSERT_TRUE(stalled->enc > enc_at_release);
}

/* Disarmed (the default posture, and the env-unset fi case): the hook is a
 * plant no-op — identical state to stepping the plant without the hook. */
void test_disarmed_hook_is_noop(void) {
    arlo_sim_plant_t reference;
    arlo_sim_plant_init(&reference, &plant_params);

    for (int i = 0; i < 50; i++) {
        tick(&plant, (uint32_t)i * 20u, 150);
        arlo_sim_plant_step(&reference, 150, 150);
    }
    TEST_ASSERT_EQUAL_INT32(reference.left.enc, plant.left.enc);
    TEST_ASSERT_EQUAL_INT32(reference.right.enc, plant.right.enc);
    TEST_ASSERT_TRUE(reference.left.cps == plant.left.cps);
    TEST_ASSERT_TRUE(reference.right.cps == plant.right.cps);
}

/* ---- plant-stall-only env pins ----------------------------------------
 * ARLO_SIM_STALL_START_MS (0..10000) / ARLO_SIM_STALL_DURATION_MS
 * (0..5000) pin the stall window without arming the superloop-hang
 * fault. That leg is covered by test/test_fi_stall_pin.py (not
 * observable here).
 *
 * Spec scenario IDs: S5
 */

/* Pinned start and duration override the seed-derived envelope. */
void test_env_pins_override_seed_envelope(void) {
    int wheel;
    uint32_t start, dur;

    setenv("ARLO_SIM_STALL_SEED", "7", 1);
    setenv("ARLO_SIM_STALL_START_MS", "3000", 1);
    setenv("ARLO_SIM_STALL_DURATION_MS", "1500", 1);
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_stall_pin_check());
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_rearm_from_env());
    arlo_faultinj_schedule(&wheel, &start, &dur);
    TEST_ASSERT_EQUAL_UINT32(3000u, start);
    TEST_ASSERT_EQUAL_UINT32(1500u, dur);
}

/* The pinned window reaches the plant: the stalled wheel freezes exactly
 * at the pinned start for the pinned duration. */
void test_env_pin_window_freezes_plant(void) {
    int wheel;
    uint32_t start, dur;
    arlo_sim_plant_wheel_t *stalled;
    int32_t frozen_enc;

    setenv("ARLO_SIM_STALL_SEED", "7", 1);
    setenv("ARLO_SIM_STALL_START_MS", "100", 1);
    setenv("ARLO_SIM_STALL_DURATION_MS", "100", 1);
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_rearm_from_env());
    arlo_faultinj_schedule(&wheel, &start, &dur);
    TEST_ASSERT_EQUAL_UINT32(100u, start);
    TEST_ASSERT_EQUAL_UINT32(100u, dur);

    /* Spin both wheels up before the window (uptime 0..80 ms). */
    for (int i = 0; i < 5; i++) {
        tick(&plant, (uint32_t)i * 20u, 200);
    }
    stalled = wheel == 0 ? &plant.left : &plant.right;
    frozen_enc = stalled->enc;

    /* Four ticks inside the window (uptime 100..160 ms): frozen stop. */
    for (int i = 0; i < 4; i++) {
        tick(&plant, 100u + (uint32_t)i * 20u, 200);
        TEST_ASSERT_EQUAL_FLOAT(0.0f, stalled->cps);
        TEST_ASSERT_EQUAL_INT32(frozen_enc, stalled->enc);
    }
}

void test_motion_trigger_waits_for_threshold_and_stalls_once(void) {
    uint32_t start, dur;
    int32_t frozen_enc;

    setenv("ARLO_SIM_STALL_SEED", "7", 1); /* left */
    setenv("ARLO_SIM_STALL_TRIGGER_CPS", "250", 1);
    setenv("ARLO_SIM_STALL_DURATION_MS", "200", 1);
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_stall_pin_check());
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_rearm_from_env());

    /* A long startup and a moving 1520 us point must not trigger the stall. */
    for (uint32_t t = 0; t < 20000u; t += 20u) {
        tick(&plant, t, t < 19000u ? 0 : 20);
    }
    TEST_ASSERT_TRUE(plant.left.cps > 30.0f);
    TEST_ASSERT_TRUE(plant.left.cps < 250.0f);

    uint32_t t = 20000u;
    while (plant.left.cps != 0.0f && t < 20500u) {
        tick(&plant, t, 40);
        t += 20u;
    }
    TEST_ASSERT_EQUAL_FLOAT(0.0f, plant.left.cps);
    arlo_faultinj_schedule(NULL, &start, &dur);
    TEST_ASSERT_TRUE(start >= 20000u && start < 20500u);
    TEST_ASSERT_EQUAL_UINT32(200u, dur);
    frozen_enc = plant.left.enc;
    for (; t < start + dur; t += 20u) {
        tick(&plant, t, 40);
        TEST_ASSERT_EQUAL_FLOAT(0.0f, plant.left.cps);
        TEST_ASSERT_EQUAL_INT32(frozen_enc, plant.left.enc);
    }
    for (; t < start + dur + 1000u; t += 20u) {
        tick(&plant, t, 40);
    }
    TEST_ASSERT_TRUE(plant.left.cps > 250.0f);
    TEST_ASSERT_TRUE(plant.left.enc > frozen_enc);
}

/* A pinned start of 0 is a real pin (unlike the arm() 0 sentinel): the
 * seed-derived start is 500..2500, so a reported 0 proves the pin took. */
void test_env_pin_start_zero_is_a_real_pin(void) {
    int wheel;
    uint32_t start, dur;

    setenv("ARLO_SIM_STALL_SEED", "7", 1);
    setenv("ARLO_SIM_STALL_START_MS", "0", 1);
    setenv("ARLO_SIM_STALL_DURATION_MS", "200", 1);
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_stall_pin_check());
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_rearm_from_env());
    arlo_faultinj_schedule(&wheel, &start, &dur);
    TEST_ASSERT_EQUAL_UINT32(0u, start);
    TEST_ASSERT_EQUAL_UINT32(200u, dur);
}

/* Range bounds are inclusive: start 10000 / duration 5000 pin cleanly. */
void test_env_pin_range_bounds(void) {
    int wheel;
    uint32_t start, dur;

    setenv("ARLO_SIM_STALL_SEED", "7", 1);
    setenv("ARLO_SIM_STALL_START_MS", "10000", 1);
    setenv("ARLO_SIM_STALL_DURATION_MS", "5000", 1);
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_stall_pin_check());
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_rearm_from_env());
    arlo_faultinj_schedule(&wheel, &start, &dur);
    TEST_ASSERT_EQUAL_UINT32(10000u, start);
    TEST_ASSERT_EQUAL_UINT32(5000u, dur);
}

/* The explicit start pin beats the legacy ARLO_SIM_STALL_AFTER_MS start
 * pin (which stays the superloop-hang arming path, unchanged).
 *
 * Spec scenario IDs: S5
 */
void test_env_pin_beats_stall_after_ms_start(void) {
    int wheel;
    uint32_t start, dur;

    setenv("ARLO_SIM_STALL_SEED", "7", 1);
    setenv("ARLO_SIM_STALL_AFTER_MS", "5000", 1);
    setenv("ARLO_SIM_STALL_START_MS", "300", 1);
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_rearm_from_env());
    arlo_faultinj_schedule(&wheel, &start, &dur);
    TEST_ASSERT_EQUAL_UINT32(300u, start);
}

/* With the new vars unset (or empty), the seed envelope is unchanged —
 * identical to the direct arm() derivation. */
void test_env_pins_unset_keep_seed_envelope(void) {
    int w_env, w_ref;
    uint32_t s_env, d_env, s_ref, d_ref;

    setenv("ARLO_SIM_STALL_SEED", "7", 1);
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_stall_pin_check());
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_rearm_from_env());
    arlo_faultinj_schedule(&w_env, &s_env, &d_env);
    arlo_faultinj_arm(7u, 0u);
    arlo_faultinj_schedule(&w_ref, &s_ref, &d_ref);
    TEST_ASSERT_EQUAL_INT(w_env, w_ref);
    TEST_ASSERT_EQUAL_UINT32(s_env, s_ref);
    TEST_ASSERT_EQUAL_UINT32(d_env, d_ref);
    TEST_ASSERT_TRUE(s_env >= 500u && s_env <= 2500u);
    TEST_ASSERT_TRUE(d_env >= 200u && d_env <= 1000u);

    /* Empty strings count as unset (the existing env-var convention). */
    setenv("ARLO_SIM_STALL_START_MS", "", 1);
    setenv("ARLO_SIM_STALL_DURATION_MS", "", 1);
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_stall_pin_check());
    TEST_ASSERT_EQUAL_INT(0, arlo_faultinj_rearm_from_env());
    arlo_faultinj_schedule(&w_env, &s_env, &d_env);
    TEST_ASSERT_EQUAL_UINT32(s_ref, s_env);
    TEST_ASSERT_EQUAL_UINT32(d_ref, d_env);
}

/* Invalid pin values: the startup check and the env arming both refuse
 * (nonzero), and the injection stays disarmed (plant no-op). */
void test_invalid_pin_values_rejected(void) {
    static const char *const bad_start[] = {
        "abc", "-1", "1.5", "12x", " ", "10001", "99999999999999999999"};
    static const char *const bad_dur[] = {
        "abc", "-1", "1.5", "12x", " ", "5001", "99999999999999999999"};
    static const char *const bad_trigger[] = {"abc", "-1", "0", "1.5", "8001"};
    arlo_sim_plant_t reference, injected;

    setenv("ARLO_SIM_STALL_SEED", "7", 1);
    for (size_t i = 0; i < sizeof(bad_start) / sizeof(bad_start[0]); i++) {
        setenv("ARLO_SIM_STALL_START_MS", bad_start[i], 1);
        unsetenv("ARLO_SIM_STALL_DURATION_MS");
        TEST_ASSERT_NOT_EQUAL(0, arlo_faultinj_stall_pin_check());
        TEST_ASSERT_NOT_EQUAL(0, arlo_faultinj_rearm_from_env());
    }
    for (size_t i = 0; i < sizeof(bad_dur) / sizeof(bad_dur[0]); i++) {
        unsetenv("ARLO_SIM_STALL_START_MS");
        setenv("ARLO_SIM_STALL_DURATION_MS", bad_dur[i], 1);
        TEST_ASSERT_NOT_EQUAL(0, arlo_faultinj_stall_pin_check());
        TEST_ASSERT_NOT_EQUAL(0, arlo_faultinj_rearm_from_env());
    }
    unsetenv("ARLO_SIM_STALL_DURATION_MS");
    for (size_t i = 0; i < sizeof(bad_trigger) / sizeof(bad_trigger[0]); i++) {
        setenv("ARLO_SIM_STALL_TRIGGER_CPS", bad_trigger[i], 1);
        TEST_ASSERT_NOT_EQUAL(0, arlo_faultinj_stall_pin_check());
        TEST_ASSERT_NOT_EQUAL(0, arlo_faultinj_rearm_from_env());
    }
    setenv("ARLO_SIM_STALL_TRIGGER_CPS", "250", 1);
    setenv("ARLO_SIM_STALL_START_MS", "100", 1);
    TEST_ASSERT_NOT_EQUAL(0, arlo_faultinj_stall_pin_check());
    TEST_ASSERT_NOT_EQUAL(0, arlo_faultinj_rearm_from_env());

    /* Disarmed posture after the refusals: the hook is a plant no-op. */
    arlo_sim_plant_init(&reference, &plant_params);
    arlo_sim_plant_init(&injected, &plant_params);
    for (int i = 0; i < 25; i++) {
        arlo_sim_plant_step(&reference, 200, 200);
        arlo_sim_plant_step(&injected, 200, 200);
        arlo_faultinj_plant_hook(&injected, (uint32_t)i * 20u);
    }
    TEST_ASSERT_EQUAL_INT32(reference.left.enc, injected.left.enc);
    TEST_ASSERT_EQUAL_INT32(reference.right.enc, injected.right.enc);
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_same_seed_same_schedule);
    RUN_CASE(test_same_seed_bit_identical_replay);
    RUN_CASE(test_stall_window_freezes_wheel);
    RUN_CASE(test_stall_releases_after_window);
    RUN_CASE(test_disarmed_hook_is_noop);
    RUN_CASE(test_env_pins_override_seed_envelope);
    RUN_CASE(test_env_pin_window_freezes_plant);
    RUN_CASE(test_motion_trigger_waits_for_threshold_and_stalls_once);
    RUN_CASE(test_env_pin_start_zero_is_a_real_pin);
    RUN_CASE(test_env_pin_range_bounds);
    RUN_CASE(test_env_pin_beats_stall_after_ms_start);
    RUN_CASE(test_env_pins_unset_keep_seed_envelope);
    RUN_CASE(test_invalid_pin_values_rejected);
    return (int)UNITY_END();
}
