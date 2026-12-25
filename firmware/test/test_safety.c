/* test_safety.c — Unity suite for the core safety monitor (safety-v0
 * §4–§7): latch semantics with
 * RESET-only recovery, the 5-consecutive-missed-tick loop_overrun rule
 * and the near-miss counter (incl. the sanctioned-blocker suspend
 * behavior), §6 encoder substitute-previous + spike counting + the
 * 5-consecutive fault, §7 command-reject bookkeeping, and the since-boot
 * counter accumulation. Protocol wiring (NaN/inf payload detection, the
 * cmd_age_ms non-refresh, force-IDLE handover) is the dispatcher
 * integration's contract — the module-side contracts are what this suite
 * pins.
 */
#include <stdint.h>
#include <stdio.h>

#include "safety.h"
#include "unity.h"

static arlo_safety_t saf;

void setUp(void) {
    arlo_safety_init(&saf);
}

void tearDown(void) {}

/* Drive n clean 50 Hz ticks (exactly 20 ms apart) starting from the
 * priming tick. */
static void run_ticks(uint32_t *now_ms, unsigned n) {
    for (unsigned i = 0; i < n; i++) {
        *now_ms += 20U;
        arlo_safety_tick(&saf, *now_ms);
    }
}

/* init: clean slate — no faults, no counters, no pending event. */
void test_init_clean(void) {
    TEST_ASSERT_EQUAL_UINT16(0, saf.active_mask);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(0, saf.event_count);
    TEST_ASSERT_EQUAL_UINT16(0, saf.near_miss_count);
    TEST_ASSERT_EQUAL_UINT16(0, saf.enc_spike_count);
    TEST_ASSERT_EQUAL_UINT16(0, saf.cmd_reject_count);
    TEST_ASSERT_EQUAL_UINT(0, arlo_safety_take_mask_changed(&saf));
}

/* §5 latch semantics: boot-cause faults latch active, fire exactly one
 * event, persist across any number of ticks, and clear ONLY through
 * arlo_safety_reset (RESET-magic primitive) — while the since-boot
 * counters survive the recovery. */
void test_latch_reset_only_recovery(void) {
    uint32_t now = 1000;

    arlo_safety_boot_latch(&saf, ARLO_FAULT_WDT_RESET);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_WDT_RESET), saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_WDT_RESET), saf.active_mask);
    TEST_ASSERT_EQUAL_UINT16(1, saf.event_count);
    TEST_ASSERT_EQUAL_UINT(1, arlo_safety_take_mask_changed(&saf));
    TEST_ASSERT_EQUAL_UINT(0, arlo_safety_take_mask_changed(&saf));

    /* Re-latching the same code is not a new event and changes nothing. */
    arlo_safety_boot_latch(&saf, ARLO_FAULT_WDT_RESET);
    TEST_ASSERT_EQUAL_UINT16(1, saf.event_count);
    TEST_ASSERT_EQUAL_UINT(0, arlo_safety_take_mask_changed(&saf));

    /* A second, distinct code latches independently (bit c-1 mapping). */
    arlo_safety_boot_latch(&saf, ARLO_FAULT_HARD_FAULT);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_WDT_RESET) |
                                 ARLO_FAULT_BIT(ARLO_FAULT_HARD_FAULT),
                             saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(2, saf.event_count);
    TEST_ASSERT_TRUE(arlo_safety_fault_latched(&saf, ARLO_FAULT_WDT_RESET));
    TEST_ASSERT_FALSE(arlo_safety_fault_latched(&saf, ARLO_FAULT_LOOP_OVERRUN));

    /* No live clear: clean ticks never recover the latch. */
    arlo_safety_tick(&saf, now);
    run_ticks(&now, 100);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_WDT_RESET) |
                                 ARLO_FAULT_BIT(ARLO_FAULT_HARD_FAULT),
                             saf.latched_mask);

    /* RESET-magic recovery clears the latches (and flags the mask
     * change) but keeps the since-boot counters. */
    arlo_safety_reset(&saf);
    TEST_ASSERT_EQUAL_UINT16(0, saf.active_mask);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(2, saf.event_count);
    TEST_ASSERT_EQUAL_UINT(1, arlo_safety_take_mask_changed(&saf));
}

/* §4: exactly 5 consecutive missed ticks raise loop_overrun — the 4th
 * miss is still clean, the 5th latches once, active follows the streak
 * (clears when the loop recovers, latched stays until RESET). */
void test_loop_overrun_five_ticks(void) {
    uint32_t now = 0;

    arlo_safety_tick(&saf, now); /* prime */
    for (unsigned i = 1; i <= 4; i++) {
        now += 21; /* delta > 20 → one missed tick each */
        arlo_safety_tick(&saf, now);
        TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
        TEST_ASSERT_EQUAL_UINT16(0, saf.near_miss_count); /* 21 <= 50 */
    }
    now += 21;
    arlo_safety_tick(&saf, now); /* 5th consecutive miss */
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN), saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN), saf.active_mask);
    TEST_ASSERT_EQUAL_UINT16(1, saf.event_count);
    TEST_ASSERT_EQUAL_UINT(1, arlo_safety_take_mask_changed(&saf));

    /* Continued starvation: no second event, active stays set. */
    now += 21;
    arlo_safety_tick(&saf, now);
    TEST_ASSERT_EQUAL_UINT16(1, saf.event_count);
    TEST_ASSERT_EQUAL_UINT(0, arlo_safety_take_mask_changed(&saf));

    /* Loop recovers: active clears (mask change fires the FAULT push),
     * latched stays until RESET. */
    run_ticks(&now, 1);
    TEST_ASSERT_EQUAL_UINT16(0, saf.active_mask);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN), saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT(1, arlo_safety_take_mask_changed(&saf));
}

/* §4 near-miss: a gap > 50 ms without a missed-tick fault counts once;
 * a gap of exactly 50 ms does not; a single long stall is one near-miss
 * and one missed tick, not a fault.
 *
 * Spec scenario IDs: S3
 */
void test_near_miss_counters(void) {
    uint32_t now = 0;

    arlo_safety_tick(&saf, now); /* prime */
    now += 50;
    arlo_safety_tick(&saf, now); /* exactly 50: not a near-miss */
    TEST_ASSERT_EQUAL_UINT16(0, saf.near_miss_count);

    now += 51;
    arlo_safety_tick(&saf, now); /* 51 > 50: near-miss, streak 1 */
    TEST_ASSERT_EQUAL_UINT16(1, saf.near_miss_count);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);

    now += 150;
    arlo_safety_tick(&saf, now); /* 150 ms block → one more */
    TEST_ASSERT_EQUAL_UINT16(2, saf.near_miss_count);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
}

/* §4 suspend: during a sanctioned NVRAM commit/erase window the
 * loop_overrun detector is inert even for a 1.3 s erase gap, but the
 * near-miss counter still increments; a partial pre-suspend streak is
 * broken (no retroactive fault on resume), and normal operation after
 * resume is clean.
 *
 * Spec scenario IDs: S17, S18
 */
void test_suspend_behavior(void) {
    uint32_t now = 0;

    arlo_safety_tick(&saf, now); /* prime */
    now += 21;
    arlo_safety_tick(&saf, now); /* one miss before the blocker */
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);

    arlo_safety_set_suspend(&saf, 1U);
    now += 1300; /* NVM_ERASE worst case */
    arlo_safety_tick(&saf, now);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(1, saf.near_miss_count); /* still counted */
    now += 200;                                       /* CAL_WRITE_TABLE worst case */
    arlo_safety_tick(&saf, now);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(2, saf.near_miss_count);
    arlo_safety_set_suspend(&saf, 0U);

    /* Resume: the pre-suspend streak was broken, so clean ticks stay
     * clean and even a fresh 4-miss run does not fault yet. */
    run_ticks(&now, 10);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    for (unsigned i = 0; i < 4; i++) {
        now += 21;
        arlo_safety_tick(&saf, now);
    }
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    now += 21; /* the 5th fresh miss faults: suspend did not disarm */
    arlo_safety_tick(&saf, now);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN), saf.latched_mask);
}

/* §6: a plausible sample passes through and becomes the substitute
 * baseline; a single implausible sample returns the previous rate and
 * bumps enc_spike_count (motion unaffected); the bound is inclusive
 * at +-8000; dt_ms == 0 and extreme i32 deltas are implausible, never
 * UB (64-bit intermediate).
 *
 * Spec scenario IDs: S9
 */
void test_encoder_substitute_and_spikes(void) {
    /* 100 counts / 20 ms = 5000 cps: plausible, becomes the baseline. */
    TEST_ASSERT_EQUAL_INT32(5000, arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 100, 20));
    /* Boundary: exactly 8000 cps (160 counts / 20 ms) is plausible. */
    TEST_ASSERT_EQUAL_INT32(8000, arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 160, 20));
    TEST_ASSERT_EQUAL_UINT16(0, saf.enc_spike_count);

    /* Spike: 1000 counts / 20 ms = 50000 cps → substitute 8000 (the
     * last plausible rate), spike counter++, no fault. */
    TEST_ASSERT_EQUAL_INT32(8000, arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 1000, 20));
    TEST_ASSERT_EQUAL_UINT16(1, saf.enc_spike_count);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);

    /* Negative direction works and substitutes symmetrically. */
    TEST_ASSERT_EQUAL_INT32(-4000, arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, -80, 20));
    TEST_ASSERT_EQUAL_INT32(-4000,
                            arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, -100000, 20));
    TEST_ASSERT_EQUAL_UINT16(2, saf.enc_spike_count);

    /* dt_ms == 0: no division, treated as implausible (substitute -4000,
     * spike++). */
    TEST_ASSERT_EQUAL_INT32(-4000, arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 5, 0));
    TEST_ASSERT_EQUAL_UINT16(3, saf.enc_spike_count);

    /* INT32_MIN delta at dt=1: the 64-bit intermediate keeps the math
     * defined; the rate is wildly implausible → substitute + spike. */
    TEST_ASSERT_EQUAL_INT32(-4000,
                            arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, INT32_MIN, 1));
    TEST_ASSERT_EQUAL_UINT16(4, saf.enc_spike_count);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);

    /* A plausible sample resets the spike run and the baseline. */
    TEST_ASSERT_EQUAL_INT32(100, arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 2, 20));
    TEST_ASSERT_EQUAL_UINT16(4, saf.enc_spike_count); /* counters never reset */
}

/* §6: 4 consecutive implausible samples are spikes only; the 5th
 * consecutive raises encoder_implausible (active + latched, one event);
 * a plausible sample in between breaks the run; wheels are independent;
 * recovery un-fires active but the latch needs RESET. */
void test_encoder_five_consecutive_fault(void) {
    for (unsigned i = 1; i <= 4; i++) {
        arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_RIGHT, 100000, 20);
        TEST_ASSERT_EQUAL_UINT16(i, saf.enc_spike_count);
        TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    }
    /* A plausible sample breaks the consecutive run. */
    TEST_ASSERT_EQUAL_INT32(50, arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_RIGHT, 1, 20));
    for (unsigned i = 1; i <= 4; i++) {
        arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_RIGHT, 100000, 20);
        TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    }
    /* Wheels are independent: left spikes do not extend the right run. */
    arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 100000, 20);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);

    /* 5th consecutive on the right: fault latches, one event. */
    arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_RIGHT, 100000, 20);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_ENCODER_IMPLAUSIBLE), saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_ENCODER_IMPLAUSIBLE), saf.active_mask);
    TEST_ASSERT_EQUAL_UINT16(1, saf.event_count);
    TEST_ASSERT_EQUAL_UINT(1, arlo_safety_take_mask_changed(&saf));

    /* A plausible left sample cannot un-fire while the right run holds;
     * a plausible right sample does (active clears, latch stays). */
    arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 1, 20);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_ENCODER_IMPLAUSIBLE), saf.active_mask);
    arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_RIGHT, 1, 20);
    TEST_ASSERT_EQUAL_UINT16(0, saf.active_mask);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_ENCODER_IMPLAUSIBLE), saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT(1, arlo_safety_take_mask_changed(&saf));
}

/* §7: every rejected NaN/inf CMD_VEL bumps cmd_reject_count and nothing
 * else — no fault, no mask change (the NACK + cmd_age_ms non-refresh are
 * the dispatcher's contract). */
void test_cmd_reject_bookkeeping(void) {
    for (unsigned i = 1; i <= 3; i++) {
        arlo_safety_cmd_reject(&saf);
        TEST_ASSERT_EQUAL_UINT16(i, saf.cmd_reject_count);
    }
    TEST_ASSERT_EQUAL_UINT16(0, saf.active_mask);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(0, saf.event_count);
    TEST_ASSERT_EQUAL_UINT(0, arlo_safety_take_mask_changed(&saf));
}

/* §5.1: all four counters accumulate since boot across mixed events and
 * survive arlo_safety_reset (boot statistics, not fault state). */
void test_counters_accumulate_since_boot(void) {
    uint32_t now = 0;

    arlo_safety_tick(&saf, now); /* prime */
    now += 60;
    arlo_safety_tick(&saf, now);                                      /* near-miss 1 */
    arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 100000, 20); /* spike 1 */
    arlo_safety_cmd_reject(&saf);                                     /* reject 1 */
    arlo_safety_boot_latch(&saf, ARLO_FAULT_HARD_FAULT);              /* event 1 */

    arlo_safety_reset(&saf); /* RESET-magic recovery */
    arlo_safety_tick(&saf, now);
    now += 60;
    arlo_safety_tick(&saf, now);                                       /* near-miss 2 */
    arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_RIGHT, 100000, 20); /* spike 2 */
    arlo_safety_cmd_reject(&saf);                                      /* reject 2 */
    arlo_safety_boot_latch(&saf, ARLO_FAULT_WDT_RESET);                /* event 2 */

    TEST_ASSERT_EQUAL_UINT16(2, saf.near_miss_count);
    TEST_ASSERT_EQUAL_UINT16(2, saf.enc_spike_count);
    TEST_ASSERT_EQUAL_UINT16(2, saf.cmd_reject_count);
    TEST_ASSERT_EQUAL_UINT16(2, saf.event_count);
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_init_clean);
    RUN_CASE(test_latch_reset_only_recovery);
    RUN_CASE(test_loop_overrun_five_ticks);
    RUN_CASE(test_near_miss_counters);
    RUN_CASE(test_suspend_behavior);
    RUN_CASE(test_encoder_substitute_and_spikes);
    RUN_CASE(test_encoder_five_consecutive_fault);
    RUN_CASE(test_cmd_reject_bookkeeping);
    RUN_CASE(test_counters_accumulate_since_boot);
    return (int)UNITY_END();
}
