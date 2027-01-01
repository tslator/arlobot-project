/* test_safety.c — Unity suite for the core safety monitor (safety-v0
 * §4–§7): latch semantics with
 * RESET-only recovery, the 5-consecutive-missed-tick loop_overrun rule
 * and the near-miss counter (incl. the sanctioned-blocker suspend
 * behavior + the C20 commit-window regression suite over the nvmcore
 * ops-table seam), §6 encoder substitute-previous + spike counting + the
 * 5-consecutive fault, §7 command-reject bookkeeping, and the since-boot
 * counter accumulation. Protocol wiring (NaN/inf payload detection, the
 * cmd_age_ms non-refresh, force-IDLE handover) is the dispatcher
 * integration's contract — the module-side contracts are what this suite
 * pins.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "caltab.h"
#include "dbc_test_handler.h"
#include "nvm.h"
#include "nvmcore.h"
#include "safety.h"
#include "unity.h"

/* nvmcore's default binding path (arlo_nvm_init with ops == NULL) calls the
 * ports/nvm.h global implementations; every test here injects its own ops
 * table, so these stubs exist only to satisfy the linker and must never be
 * reached (a call would mean a test forgot to inject). */
bool nvm_read(uint16_t off, uint8_t *buf, uint16_t len) {
    (void)off;
    (void)buf;
    (void)len;
    TEST_FAIL_MESSAGE("default nvm port used: tests must inject an ops table");
    return false;
}

bool nvm_write_rows(uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    (void)off;
    (void)buf;
    (void)n_rows;
    TEST_FAIL_MESSAGE("default nvm port used: tests must inject an ops table");
    return false;
}

bool nvm_erase_rows(uint16_t off, uint16_t n_rows) {
    (void)off;
    (void)n_rows;
    TEST_FAIL_MESSAGE("default nvm port used: tests must inject an ops table");
    return false;
}

void nvm_wdt_feed(void) {
    TEST_FAIL_MESSAGE("default nvm port used: tests must inject an ops table");
}

/* ports/fault.h low-voltage port: only nvmcore's default-ops binding
 * (arlobot-thlj.3) references it, and this suite always injects its own
 * ops table, so it is never called — the stub only closes the link. */
bool fault_lvd_event(void) {
    return false;
}

static arlo_safety_t saf;

/* ---- commit-window regression rig (ops-table seam, C20 / ADR-0030) -------
 * The sim integration wraps each synchronous NVRAM commit in
 * arlo_safety_set_suspend(1)/set_suspend(0) around the blob-core call
 * (adapters/sim/main.c). Those handlers are static in the sim binary and
 * their wire behavior is pinned by the sim smoke suite; this rig drives the
 * same wrapper around the REAL blob-core commits through an injected
 * arlo_nvm_ops_t, so the fake medium's row callbacks observe the monitor
 * DURING actual row work — proving the suspend window brackets the row
 * operations themselves (suspended == 1 in every write_rows/erase_rows
 * call), not just the call site. The fake medium advances a shared boot
 * clock by FAKE_ROW_LATENCY_MS per row (the worst-case program model), so
 * the first post-resume tick sees the full commit gap exactly like the
 * synchronous blocking-commit case in the field.
 */
#define FAKE_NVM_BYTES 2048U
#define FAKE_ROW_BYTES 16U
#define FAKE_ROW_LATENCY_MS 20U

typedef struct {
    uint8_t mem[FAKE_NVM_BYTES];
    unsigned row_ops;         /* write_rows/erase_rows callbacks seen */
    unsigned rows_done;       /* rows programmed/erased by those calls */
    unsigned ops_unsuspended; /* row ops that observed suspended == 0 (must stay 0) */
    unsigned ops_saw_overrun; /* row ops that saw any loop_overrun mask bit */
    int fail_at_op;           /* the Nth row op fails (1 = first; -1 = never) */
    int reenter_at_op;        /* re-entrant commit after the Nth write op (-1 = never) */
    const arlo_config_t *reenter_cfg;
    unsigned reenter_calls;
    unsigned reenter_suspended; /* suspended observed at the re-entrant BUSY */
    arlo_nvm_commit_result_t reenter_result;
} fake_nvm_t;

static fake_nvm_t fnvm;
static arlo_nvm_t fnvm_core;
static uint32_t fake_now; /* boot clock shared by the tick driver and the medium */

/* One blocking row operation: record what the monitor looked like from
 * INSIDE the medium, then burn the modeled row latency on the clock. */
static void fnvm_note_op(unsigned n_rows) {
    fnvm.row_ops++;
    fnvm.rows_done += n_rows;
    if (saf.suspended == 0U) {
        fnvm.ops_unsuspended++;
    }
    if ((saf.active_mask | saf.latched_mask) & ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN)) {
        fnvm.ops_saw_overrun++;
    }
    fake_now += FAKE_ROW_LATENCY_MS * n_rows;
}

static bool fnvm_read(void *user, uint16_t off, uint8_t *buf, uint16_t len) {
    (void)user;
    if ((size_t)off + (size_t)len > FAKE_NVM_BYTES) {
        return false;
    }
    memcpy(buf, fnvm.mem + off, len);
    return true;
}

static bool fnvm_write_rows(void *user, uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    (void)user;
    if ((size_t)off + (size_t)n_rows * FAKE_ROW_BYTES > FAKE_NVM_BYTES) {
        return false;
    }
    fnvm_note_op(n_rows);
    if (fnvm.fail_at_op >= 0 && fnvm.row_ops == (unsigned)fnvm.fail_at_op) {
        return false; /* device failure mid-commit (§4 write-failure path) */
    }
    memcpy(fnvm.mem + off, buf, (size_t)n_rows * FAKE_ROW_BYTES);
    if (fnvm.reenter_at_op >= 0 && fnvm.row_ops == (unsigned)fnvm.reenter_at_op &&
        fnvm.reenter_cfg != NULL) {
        /* Host retry mid-save (§4 step 6): the re-entrant commit returns
         * BUSY without touching NVRAM — but the suspend window was already
         * entered, and the wrapper must still resume afterwards. */
        fnvm.reenter_calls++;
        fnvm.reenter_result = arlo_nvm_commit_config(&fnvm_core, fnvm.reenter_cfg);
        fnvm.reenter_suspended = saf.suspended;
    }
    return true;
}

static bool fnvm_erase_rows(void *user, uint16_t off, uint16_t n_rows) {
    (void)user;
    if ((size_t)off + (size_t)n_rows * FAKE_ROW_BYTES > FAKE_NVM_BYTES) {
        return false;
    }
    fnvm_note_op(n_rows);
    if (fnvm.fail_at_op >= 0 && fnvm.row_ops == (unsigned)fnvm.fail_at_op) {
        return false;
    }
    memset(fnvm.mem + off, 0x00, (size_t)n_rows * FAKE_ROW_BYTES);
    return true;
}

static const arlo_nvm_ops_t k_fake_ops = {
    fnvm_read, fnvm_write_rows, fnvm_erase_rows, NULL, NULL, NULL, NULL, NULL};

static void fnvm_reset(void) {
    memset(&fnvm, 0, sizeof fnvm);
    memset(fnvm.mem, 0xFF, sizeof fnvm.mem); /* fresh EEPROM */
    fnvm.fail_at_op = -1;
    fnvm.reenter_at_op = -1;
    fnvm.reenter_cfg = NULL;
    fake_now = 1000U;
    arlo_nvm_init(&fnvm_core, &k_fake_ops);
}

/* The sim integration's wrapper (adapters/sim/main.c): suspend immediately
 * before the synchronous commit, resume immediately after it returns — so
 * every result path (OK, BUSY, NVM_ERROR, REJECT) resumes. */
static arlo_nvm_commit_result_t commit_cal_in_window(const uint8_t *body, size_t body_len) {
    arlo_nvm_commit_result_t rc;
    arlo_safety_set_suspend(&saf, 1U);
    rc = arlo_nvm_commit_cal(&fnvm_core, body, body_len);
    arlo_safety_set_suspend(&saf, 0U);
    return rc;
}

static arlo_nvm_commit_result_t commit_config_in_window(const arlo_config_t *cfg) {
    arlo_nvm_commit_result_t rc;
    arlo_safety_set_suspend(&saf, 1U);
    rc = arlo_nvm_commit_config(&fnvm_core, cfg);
    arlo_safety_set_suspend(&saf, 0U);
    return rc;
}

static bool erase_all_in_window(void) {
    bool ok;
    arlo_safety_set_suspend(&saf, 1U);
    ok = arlo_nvm_erase_all(&fnvm_core);
    arlo_safety_set_suspend(&saf, 0U);
    return ok;
}

/* Window hygiene after any wrapped operation: every row op ran with the
 * detector suspended, no loop_overrun bit was ever visible during row
 * work, the window is left resumed, and nothing latched. */
static void assert_window_hygiene(void) {
    TEST_ASSERT_EQUAL_UINT(0, fnvm.ops_unsuspended);
    TEST_ASSERT_EQUAL_UINT(0, fnvm.ops_saw_overrun);
    TEST_ASSERT_EQUAL_UINT(0, saf.suspended);
    TEST_ASSERT_EQUAL_UINT16(0, saf.active_mask);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(0, saf.event_count);
}

/* First tick after resume: its gap spans the sanctioned window and is
 * absorbed as a near-miss only (C20) — never a missed tick, never a fault. */
static void assert_resume_gap_absorbed(uint16_t expected_near_misses) {
    arlo_safety_tick(&saf, fake_now);
    TEST_ASSERT_EQUAL_UINT16(0, saf.active_mask);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(expected_near_misses, saf.near_miss_count);
}

/* Detection rearms from zero after the window: 4 fresh late ticks stay
 * clean and the 5th consecutive miss latches loop_overrun — the absorbed
 * blocker gap contributed nothing to the streak. */
static void assert_overrun_rearmed(void) {
    for (unsigned i = 0; i < 4; i++) {
        fake_now += 21;
        arlo_safety_tick(&saf, fake_now);
        TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    }
    fake_now += 21;
    arlo_safety_tick(&saf, fake_now);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN), saf.latched_mask);
    TEST_ASSERT_EQUAL_UINT16(1, saf.event_count);
}

/* A valid §6 cal body (n=2 per side, strictly increasing pwm in range) —
 * same construction as the test_nvram rig. */
static void make_cal_body(uint8_t *body) {
    arlo_cal_write_table_fields_t f;
    uint8_t arrays[128];
    size_t len = 0;
    size_t off = 0;
    unsigned i;
    memset(&f, 0, sizeof f);
    f.n_left = 2;
    f.n_right = 2;
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        f.pwm_l_us[i] = 1500;
        f.pwm_r_us[i] = 1500;
    }
    f.pwm_l_us[1] = 2000;
    f.pwm_r_us[1] = 2000;
    f.cps_l[1] = 8000;
    f.cps_r[1] = 8000;
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        arrays[off] = (uint8_t)f.pwm_l_us[i];
        arrays[off + 1] = (uint8_t)((uint16_t)f.pwm_l_us[i] >> 8);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        arrays[off] = (uint8_t)f.cps_l[i];
        arrays[off + 1] = (uint8_t)((uint16_t)f.cps_l[i] >> 8);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        arrays[off] = (uint8_t)f.pwm_r_us[i];
        arrays[off + 1] = (uint8_t)((uint16_t)f.pwm_r_us[i] >> 8);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        arrays[off] = (uint8_t)f.cps_r[i];
        arrays[off + 1] = (uint8_t)((uint16_t)f.cps_r[i] >> 8);
        off += 2;
    }
    f.table_crc = arlo_crc16_ccitt_false(arrays, off);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_cal_write_table_encode(&f, body, 134, &len),
                                  "cal encode");
    TEST_ASSERT_EQUAL_INT_MESSAGE(134, (int)len, "cal body len");
}

void setUp(void) {
    arlo_safety_init(&saf);
    arlo_dbc_test_reset();
    fnvm_reset();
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

/* §4 C20 resume-gap absorption — synchronous blocker model: a blocking
 * commit runs no control tick during the window, so the first post-
 * resume tick measures the entire commit gap. That gap must be absorbed:
 * near-miss only (visibility), never a missed tick. Pins the hazard the
 * absorption removes: 4 late ticks + a commit gap would otherwise sum
 * toward a streak of 5 (the streak-break on suspend entry plus resume
 * absorption keep the sanctioned window out of streak accounting
 * entirely).
 *
 * Spec scenario IDs: S17, S18 (safety-v0 Amendment C20, ADR-0030)
 */
void test_suspend_resume_gap_absorbed(void) {
    uint32_t now = 0;

    arlo_safety_tick(&saf, now); /* prime */
    run_ticks(&now, 5);          /* clean baseline */

    /* Four late ticks: streak 4, one short of the fault. */
    for (unsigned i = 0; i < 4; i++) {
        now += 21;
        arlo_safety_tick(&saf, now);
    }
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);

    /* Synchronous commit: suspend, 200 ms blocking write, resume — no
     * tick runs inside the window, so last_tick_ms still holds the
     * pre-blocker timestamp when the next tick arrives. */
    arlo_safety_set_suspend(&saf, 1U);
    now += 200;
    arlo_safety_set_suspend(&saf, 0U);

    arlo_safety_tick(&saf, now);                      /* first post-resume tick: gap = 200 */
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);    /* absorbed, not latched */
    TEST_ASSERT_EQUAL_UINT16(1, saf.near_miss_count); /* visibility retained */

    /* Detector rearms from zero: a fresh 4-miss run stays clean and the
     * 5th latches — the absorbed commit gap contributed no missed tick. */
    for (unsigned i = 0; i < 4; i++) {
        now += 21;
        arlo_safety_tick(&saf, now);
        TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    }
    now += 21;
    arlo_safety_tick(&saf, now);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN), saf.latched_mask);
}

/* C20 commit window, CAL_WRITE_TABLE path: the wrapped commit runs every
 * row write with the detector suspended (observed from inside the fake
 * medium), the worst-case commit gap (10 rows × 20 ms) is absorbed as a
 * near-miss on resume, and detection rearms from zero afterwards.
 *
 * Spec scenario IDs: S17, S18 (safety-v0 Amendment C20, ADR-0030)
 */
void test_commit_window_cal_success(void) {
    uint8_t body[ARLO_NVM_CAL_PAYLOAD];
    uint32_t gap_start;

    make_cal_body(body);
    arlo_safety_tick(&saf, fake_now); /* prime */
    run_ticks(&fake_now, 5);          /* clean baseline */

    gap_start = fake_now;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, commit_cal_in_window(body, sizeof body));
    /* 16 B header + 134 B payload = 10 blocking row writes, all bracketed
     * by the suspend window (ops_unsuspended stays 0 — asserted below). */
    TEST_ASSERT_EQUAL_UINT(10U, fnvm.row_ops);
    TEST_ASSERT_EQUAL_UINT(FAKE_ROW_LATENCY_MS * 10U, fake_now - gap_start);
    assert_window_hygiene();

    assert_resume_gap_absorbed(1); /* 200 ms commit gap: near-miss only */
    assert_overrun_rearmed();      /* a genuine 5-miss streak still latches */
}

/* C20 commit window, CFG_SAVE path: same contract through
 * arlo_nvm_commit_config (16 B header + 76 B payload = 6 rows).
 *
 * Spec scenario IDs: S17, S18
 */
void test_commit_window_config_success(void) {
    arlo_config_t cfg;
    uint32_t gap_start;

    arlo_config_init(&cfg);
    arlo_safety_tick(&saf, fake_now); /* prime */
    run_ticks(&fake_now, 5);

    gap_start = fake_now;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, commit_config_in_window(&cfg));
    TEST_ASSERT_EQUAL_UINT(6U, fnvm.row_ops);
    TEST_ASSERT_EQUAL_UINT(FAKE_ROW_LATENCY_MS * 6U, fake_now - gap_start);
    assert_window_hygiene();

    assert_resume_gap_absorbed(1);
    assert_overrun_rearmed();
}

/* C20 cleanup on mid-commit failure: the device dies on the 3rd row write,
 * the commit aborts with NVM_ERROR — but the wrapper still resumes (the
 * failure path is not allowed to leak the suspended state, which would
 * permanently disarm the detector), and detection rearms afterwards.
 *
 * Spec scenario IDs: S17, S18
 */
void test_commit_window_write_failure_resumes(void) {
    uint8_t body[ARLO_NVM_CAL_PAYLOAD];

    make_cal_body(body);
    fnvm.fail_at_op = 3; /* header + 2 payload rows land, the 3rd fails */
    arlo_safety_tick(&saf, fake_now);
    run_ticks(&fake_now, 5);

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, commit_cal_in_window(body, sizeof body));
    TEST_ASSERT_EQUAL_UINT(3U, fnvm.row_ops); /* aborted mid-way */
    assert_window_hygiene();
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&fnvm_core, ARLO_NVM_BLOB_CAL)); /* blob fault set */

    assert_resume_gap_absorbed(1);
    assert_overrun_rearmed();
}

/* C20 cleanup on REJECT: validation fails before any NVRAM access, so no
 * row op runs at all — the wrapper still leaves the monitor resumed, and
 * ordinary tick accounting is untouched (no gap, no near-miss).
 *
 * Spec scenario IDs: S17, S18
 */
void test_commit_window_reject_resumes(void) {
    uint8_t junk[ARLO_NVM_CAL_PAYLOAD];

    memset(junk, 0, sizeof junk); /* fails §6 validation */
    arlo_safety_tick(&saf, fake_now);
    run_ticks(&fake_now, 5);

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_REJECT, commit_cal_in_window(junk, sizeof junk));
    TEST_ASSERT_EQUAL_UINT(0U, fnvm.row_ops); /* NVRAM untouched */
    TEST_ASSERT_EQUAL_UINT(0U, saf.suspended);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);

    run_ticks(&fake_now, 1); /* clean tick: unchanged behavior outside a window */
    TEST_ASSERT_EQUAL_UINT16(0, saf.near_miss_count);
    TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
}

/* C20 BUSY path: a host retry mid-save re-enters the commit from inside a
 * row write; the re-entrant call returns BUSY without writing — while the
 * suspend window is still entered (observed from the callback) — and the
 * outer commit completes and resumes normally.
 *
 * Spec scenario IDs: S17, S18
 */
void test_commit_window_busy_reentry_resumes(void) {
    arlo_config_t cfg;

    arlo_config_init(&cfg);
    fnvm.reenter_at_op = 2;
    fnvm.reenter_cfg = &cfg;
    arlo_safety_tick(&saf, fake_now);
    run_ticks(&fake_now, 5);

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, commit_config_in_window(&cfg));
    TEST_ASSERT_EQUAL_UINT(1U, fnvm.reenter_calls);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_BUSY, fnvm.reenter_result);
    TEST_ASSERT_EQUAL_UINT(1U, fnvm.reenter_suspended); /* window already entered */
    TEST_ASSERT_EQUAL_UINT(6U, fnvm.row_ops);           /* the BUSY retry wrote nothing */
    assert_window_hygiene();

    assert_resume_gap_absorbed(1);
    assert_overrun_rearmed();
}

/* C20 erase window (NVM_ERASE): the 64-row × 20 ms worst case runs with
 * the detector suspended (observed inside erase_rows), the 1.3 s gap is
 * absorbed as a near-miss on resume, and a failing erase still resumes.
 *
 * Spec scenario IDs: S17, S18
 */
void test_erase_window_resume_guaranteed(void) {
    uint32_t gap_start;

    arlo_safety_tick(&saf, fake_now);
    run_ticks(&fake_now, 5);

    gap_start = fake_now;
    TEST_ASSERT_TRUE(erase_all_in_window());
    TEST_ASSERT_EQUAL_UINT(64U, fnvm.rows_done);
    TEST_ASSERT_EQUAL_UINT(1280U, fake_now - gap_start); /* 64 rows × 20 ms */
    assert_window_hygiene();

    assert_resume_gap_absorbed(1);

    /* Erase failure: aborts mid-erase (the medium fails on the 40th row
     * of this window — the erase loop is row-granular since ADR-0031, so
     * a mid-loop failure is the realistic shape), still resumes (no leak)
     * and the ~780 ms gap is absorbed like the success window's. */
    fnvm.fail_at_op = (int)fnvm.row_ops + 40;
    TEST_ASSERT_FALSE(erase_all_in_window());
    TEST_ASSERT_EQUAL_UINT(0U, saf.suspended);
    assert_resume_gap_absorbed(2); /* the failed window's gap is absorbed too */
    assert_overrun_rearmed();
}

/* C20 streak-break at suspend entry: a partial pre-commit streak (4 late
 * ticks — one short of the fault) must not combine with the commit gap or
 * post-resume ticks. Through the real commit path: the wrapped commit
 * breaks the streak, the resume gap is absorbed (near-miss only), and the
 * detector rearms from zero.
 *
 * Spec scenario IDs: S17, S18
 */
void test_commit_window_partial_streak_breaks(void) {
    uint8_t body[ARLO_NVM_CAL_PAYLOAD];

    make_cal_body(body);
    arlo_safety_tick(&saf, fake_now); /* prime */
    for (unsigned i = 0; i < 4; i++) {
        fake_now += 21;
        arlo_safety_tick(&saf, fake_now); /* streak 4, one short */
        TEST_ASSERT_EQUAL_UINT16(0, saf.latched_mask);
    }

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, commit_cal_in_window(body, sizeof body));
    assert_window_hygiene();

    assert_resume_gap_absorbed(1); /* commit gap: near-miss only, no latch */
    assert_overrun_rearmed();      /* rearmed from zero, streak did not carry */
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

/* ---- Fault-mask invariant (DBC_INVARIANT, "safety" label 100) ----------
 * check_invariants runs at the exit of arlo_safety_reset,
 * arlo_safety_boot_latch, arlo_safety_tick and arlo_safety_enc_sample
 * (after their NULL guards): (active_mask & ~latched_mask) == 0 — a bit
 * may be active only if it is also latched. The state struct is exposed
 * in safety.h, so violation cases corrupt active_mask directly and drive
 * one entry point with an operation that changes nothing relevant (a tick
 * with a clean gap, a plausible sample, a boot latch of a different
 * valid code): the captured fault is the corruption itself, not a side
 * effect of the call. reset zeroes both masks, so its exit check can
 * never fire and is not exercised as a violation path. */

/* Verdict for the armed call: exactly one safety/INVARIANT fault with
 * label 100; resets the capture so a test can chain cases. */
static void expect_invariant_fault(void) {
    arlo_dbc_test_disarm();
    TEST_ASSERT_EQUAL_STRING("safety", arlo_dbc_test_fault.module);
    arlo_dbc_test_expect((int)DBC_KIND_INVARIANT, 100U);
    arlo_dbc_test_reset();
}

static void test_invariant_active_bit_without_latch(void) {
    /* 100: an active bit with no matching latch trips the exit check of
     * every mask-changing entry point. */
    /* tick exit: prime the time base, then a clean 20 ms gap clears only
     * the (unset) loop active bit — the corrupted encoder bit is what
     * trips the check. */
    arlo_safety_tick(&saf, 0U);
    saf.active_mask = ARLO_FAULT_BIT(ARLO_FAULT_ENCODER_IMPLAUSIBLE);
    if (arlo_dbc_test_arm() == 0) {
        arlo_safety_tick(&saf, 20U);
    }
    expect_invariant_fault();

    /* enc_sample exit: a plausible sample clears the (unset) encoder
     * active bit and leaves the corrupted loop bit untouched. */
    arlo_safety_init(&saf);
    saf.active_mask = ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN);
    if (arlo_dbc_test_arm() == 0) {
        arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 100, 20U);
    }
    expect_invariant_fault();

    /* boot_latch exit: latching a different valid code does not cover
     * the corrupted encoder bit. */
    arlo_safety_init(&saf);
    saf.active_mask = ARLO_FAULT_BIT(ARLO_FAULT_ENCODER_IMPLAUSIBLE);
    if (arlo_dbc_test_arm() == 0) {
        arlo_safety_boot_latch(&saf, ARLO_FAULT_LOOP_OVERRUN);
    }
    expect_invariant_fault();
}

static void test_invariant_quiet_on_legal_transitions(void) {
    /* Every legal mask transition — overrun latch then streak-broken
     * clear, encoder spike run then recovery, boot latch, RESET — keeps
     * each active bit latched, so the exit checks stay silent. */
    uint32_t t = 0U;
    if (arlo_dbc_test_arm() == 0) {
        arlo_safety_tick(&saf, t); /* prime */
        for (unsigned i = 0; i < ARLO_SAFETY_OVERRUN_TICKS; i++) {
            t += 100U; /* gap > MISSED_TICK_MS: streak grows to the latch */
            arlo_safety_tick(&saf, t);
        }
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN), saf.latched_mask,
                                         "overrun latched");
        /* Streak broken: active clears, latch stays — still consistent. */
        t += 20U;
        arlo_safety_tick(&saf, t);
        /* Encoder spike run raises the fault (active + latched), then a
         * plausible sample clears only the active bit. */
        for (unsigned i = 0; i < ARLO_SAFETY_ENC_FAULT_RUN; i++) {
            arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 100000, 1U);
        }
        arlo_safety_enc_sample(&saf, ARLO_SAFETY_WHEEL_LEFT, 100, 20U);
        arlo_safety_boot_latch(&saf, ARLO_FAULT_NVM_ERASE_FAILED);
        arlo_safety_reset(&saf);
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(0U, saf.active_mask, "RESET clears masks");
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none();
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
    RUN_CASE(test_suspend_resume_gap_absorbed);
    RUN_CASE(test_commit_window_cal_success);
    RUN_CASE(test_commit_window_config_success);
    RUN_CASE(test_commit_window_write_failure_resumes);
    RUN_CASE(test_commit_window_reject_resumes);
    RUN_CASE(test_commit_window_busy_reentry_resumes);
    RUN_CASE(test_erase_window_resume_guaranteed);
    RUN_CASE(test_commit_window_partial_streak_breaks);
    RUN_CASE(test_encoder_substitute_and_spikes);
    RUN_CASE(test_encoder_five_consecutive_fault);
    RUN_CASE(test_cmd_reject_bookkeeping);
    RUN_CASE(test_counters_accumulate_since_boot);
    RUN_CASE(test_invariant_active_bit_without_latch);
    RUN_CASE(test_invariant_quiet_on_legal_transitions);
    return (int)UNITY_END();
}
