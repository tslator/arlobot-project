/* test_nvm_boot.c — Unity tests for boot classification read-failure
 * reporting (nvram-blob-v0 §5 Amendment A6, ADR-0037; bead arlobot-54n.10).
 *
 * A failed slot classification read (header row or payload) alongside a
 * VALID sibling must surface via the blob fault / STATUS.nvm_error instead
 * of being silently swallowed: the readable slot still loads (robot stays
 * usable), the failed slot is reported INVALID (no READ_ERROR state), and
 * the fault is set. The commit path (A4 abort, A3 verify) is exercised in
 * test_nvram.c; this suite pins the boot-side behavior only.
 *
 * The rig is a RAM medium with a one-shot read-failure knob (fail the first
 * read at one offset), so failures land on exactly one slot's header or
 * payload read. Whether real PSoC reads can fail stays unverified (adapter
 * pending, F2); the guard is defensive against the port's bool contract.
 *
 * The second half of the suite pins the ADR-0031 inter-row watchdog feed
 * contract on the PRODUCTION DEFAULT composition (arlobot-thlj.2): init
 * with ops == NULL binds nvmcore's default_ops onto the ports/nvm.h
 * globals below, so the fake port doubles as the linked adapter and an
 * ordered row/feed event log proves the core feeds after every successful
 * row of a full erase and a commit — and never after a failed row, before
 * the first row, or inside a row operation.
 */
#include <string.h>

#include "config.h"
#include "nvm.h"
#include "nvmcore.h"
#include "unity.h"

/* Region map (§2): config blob at 0x0000, cal at 0x0200; 256 B slots. */
#define MED_BYTES 0x400U
#define CFG_SLOT0 0x000U
#define CFG_SLOT1 0x100U
#define HDR_BYTES 16U
#define ROW_BYTES 16U
#define NO_FAIL 0xFFFFU

static arlo_nvm_t g_nvm;
static uint8_t g_med[MED_BYTES];

/* ---- one-shot failure knobs (reset by rig_reset) -------------------------- */
static uint16_t g_fail_off; /* reads starting at this offset fail once */
static int g_fail_armed;
static uint16_t g_fail_write_off; /* default-port: write_rows at this off fails once */
static uint16_t g_fail_erase_off; /* default-port: erase_rows at this off fails once */
static int g_fail_write_armed;
static int g_fail_erase_armed;

/* ---- ordered row/feed event log (default-port rig) ------------------------
 * 'W' = nvm_write_rows call, 'E' = nvm_erase_rows call, 'F' = nvm_wdt_feed.
 * Row events record the requested byte offset; feed events use -1. The log
 * pins the exact interleave of row operations and watchdog feeds. */
#define EVT_CAP 256U
static struct {
    char kind;
    int off;
} g_evt[EVT_CAP];
static size_t g_nevt;
static int g_feed_count;

static void evt_push(char kind, int off) {
    TEST_ASSERT_TRUE_MESSAGE(g_nevt < EVT_CAP, "event log overflow");
    g_evt[g_nevt].kind = kind;
    g_evt[g_nevt].off = off;
    g_nevt++;
}

static void rig_reset(void) {
    g_fail_off = NO_FAIL;
    g_fail_armed = 0;
    g_fail_write_off = NO_FAIL;
    g_fail_write_armed = 0;
    g_fail_erase_off = NO_FAIL;
    g_fail_erase_armed = 0;
    g_nevt = 0;
    g_feed_count = 0;
}

/* ---- ops rig over the RAM medium ------------------------------------------ */
static bool rig_read(void *user, uint16_t off, uint8_t *buf, uint16_t len) {
    (void)user;
    TEST_ASSERT_TRUE_MESSAGE((size_t)off + len <= MED_BYTES, "read past medium");
    if (g_fail_armed && off == g_fail_off) {
        g_fail_armed = 0; /* one-shot: only the armed classification sees it */
        return false;
    }
    memcpy(buf, g_med + off, len);
    return true;
}

static bool rig_write(void *user, uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    (void)user;
    TEST_ASSERT_TRUE_MESSAGE((size_t)off + (size_t)n_rows * ROW_BYTES <= MED_BYTES,
                             "write past medium");
    memcpy(g_med + off, buf, (size_t)n_rows * ROW_BYTES);
    return true;
}

static bool rig_erase(void *user, uint16_t off, uint16_t n_rows) {
    (void)user;
    TEST_ASSERT_TRUE_MESSAGE((size_t)off + (size_t)n_rows * ROW_BYTES <= MED_BYTES,
                             "erase past medium");
    memset(g_med + off, 0x00, (size_t)n_rows * ROW_BYTES); /* PSoC erased = 0x00 */
    return true;
}

static const arlo_nvm_ops_t k_ops = {rig_read, rig_write, rig_erase, NULL, NULL, NULL, NULL, NULL};

/* ---- default-port rig: the ports/nvm.h globals ----------------------------
 * arlo_nvm_init with ops == NULL binds nvmcore's default_ops onto these
 * globals — the production PSoC composition (psoc_main.c passes
 * cfg.nvm_ops = NULL). The rig serves the same RAM medium as k_ops and
 * logs every row call and feed in order. The row-op fakes NEVER call
 * nvm_wdt_feed themselves (the guard assertion proves it): only the core's
 * inter-row feed hook may append an 'F' event. */
bool nvm_read(uint16_t off, uint8_t *buf, uint16_t len) {
    if ((uint32_t)off + len > MED_BYTES) {
        return false;
    }
    memcpy(buf, g_med + off, len);
    return true;
}

bool nvm_write_rows(uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    const int feeds_before = g_feed_count;
    if ((uint32_t)off + (uint32_t)n_rows * ROW_BYTES > MED_BYTES) {
        return false;
    }
    evt_push('W', (int)off); /* records the attempt, incl. injected failures */
    if (g_fail_write_armed && off == g_fail_write_off) {
        g_fail_write_armed = 0;
        TEST_ASSERT_EQUAL_INT_MESSAGE(feeds_before, g_feed_count, "row op must not feed");
        return false;
    }
    memcpy(g_med + off, buf, (size_t)n_rows * ROW_BYTES);
    TEST_ASSERT_EQUAL_INT_MESSAGE(feeds_before, g_feed_count, "row op must not feed");
    return true;
}

bool nvm_erase_rows(uint16_t off, uint16_t n_rows) {
    const int feeds_before = g_feed_count;
    if ((uint32_t)off + (uint32_t)n_rows * ROW_BYTES > MED_BYTES) {
        return false;
    }
    evt_push('E', (int)off);
    if (g_fail_erase_armed && off == g_fail_erase_off) {
        g_fail_erase_armed = 0;
        TEST_ASSERT_EQUAL_INT_MESSAGE(feeds_before, g_feed_count, "row op must not feed");
        return false;
    }
    memset(g_med + off, 0x00, (size_t)n_rows * ROW_BYTES); /* PSoC erased = 0x00 */
    TEST_ASSERT_EQUAL_INT_MESSAGE(feeds_before, g_feed_count, "row op must not feed");
    return true;
}

/* The linked adapter's watchdog reload (ports/nvm.h): the core's default
 * binding calls it between rows; every call is logged so the suite can pin
 * the feed placement exactly. */
void nvm_wdt_feed(void) {
    g_feed_count++;
    evt_push('F', -1);
}

/* ports/fault.h low-voltage port (arlobot-thlj.3): reached only through
 * nvmcore's default-ops inter-row poll; this suite never arms a low-
 * voltage event, so the latch reads false (link-closure stub). */
bool fault_lvd_event(void) {
    return false;
}

void setUp(void) {
    memset(g_med, 0x00, sizeof g_med); /* factory medium (§3.1 A1: erased 0x00) */
    rig_reset();
}

void tearDown(void) {}

/* Boot a fresh core view over the current medium contents. */
static void boot_core(void) {
    rig_reset();
    arlo_nvm_init(&g_nvm, &k_ops);
    arlo_nvm_boot(&g_nvm);
}

/* Reboot with the first read at `fail_off` failing (models a degraded
 * medium during boot classification only; later ops work again). */
static void boot_core_fail_read_at(uint16_t fail_off) {
    rig_reset();
    arlo_nvm_init(&g_nvm, &k_ops);
    g_fail_off = fail_off;
    g_fail_armed = 1;
    arlo_nvm_boot(&g_nvm);
}

/* ---- helpers --------------------------------------------------------------- */

/* Config payload with every value at `frac` between its ROM min and max
 * (inclusive → always inside bounds), except key `key` at `key_frac` —
 * same pattern as test_nvram.c so distinct saves are distinguishable. */
static void config_variant(arlo_config_t *c, uint16_t key, float key_frac) {
    unsigned i;
    arlo_config_init(c);
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        float lo = arlo_config_keys[i].min_value;
        float hi = arlo_config_keys[i].max_value;
        c->values[i] = lo + (hi - lo) * 0.5f;
    }
    if (key != 0U) {
        int idx = arlo_config_index(key);
        TEST_ASSERT_TRUE_MESSAGE(idx >= 0, "key index");
        c->values[idx] =
            arlo_config_keys[idx].min_value +
            (arlo_config_keys[idx].max_value - arlo_config_keys[idx].min_value) * key_frac;
    }
}

static void config_assert_eq(const arlo_config_t *a, const arlo_config_t *b) {
    unsigned i;
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(a->values[i], b->values[i], "config value");
    }
}

/* Save two distinct configs across reboots → both config slots VALID:
 * slot 0 seq 1 (variant a), slot 1 seq 2 (variant b). */
static void save_two_configs(arlo_config_t *a, arlo_config_t *b) {
    config_variant(a, ARLO_CFG_PID_KP_L, 0.25f);
    config_variant(b, ARLO_CFG_PID_KP_L, 0.75f);
    boot_core(); /* factory boot so commits start from a booted core */
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, a));
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, b));
}

/* ---- A6: boot classification read failure → fault, not swallow ------------ */

/* Header read of the lower-seq VALID slot fails; the sibling is VALID.
 * §5 A6: sibling image loads, failed slot reported INVALID, fault set. */
void test_boot_header_read_fail_sibling_valid_faults(void) {
    arlo_config_t a, b;
    save_two_configs(&a, &b);

    boot_core_fail_read_at(CFG_SLOT0); /* slot 0 header read fails at boot */

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_VALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    /* readable slot (seq 2, variant b) still loaded — state selection unchanged */
    config_assert_eq(arlo_nvm_config_image(&g_nvm), &b);
}

/* Payload read of the higher-seq VALID slot fails; the sibling is VALID.
 * Both read arms count (A6 mirrors A4): same outcome, lower-seq slot loads. */
void test_boot_payload_read_fail_sibling_valid_faults(void) {
    arlo_config_t a, b;
    save_two_configs(&a, &b);

    boot_core_fail_read_at((uint16_t)(CFG_SLOT1 + HDR_BYTES)); /* slot 1 payload */

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_VALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    /* readable slot (seq 1, variant a) still loaded */
    config_assert_eq(arlo_nvm_config_image(&g_nvm), &a);
}

/* Read failure with the sibling ERASED (single save): no VALID slot remains
 * → INVALID branch, defaults + fault (pre-A6 behavior, pinned). */
void test_boot_read_fail_sibling_erased_invalid(void) {
    arlo_config_t a;
    config_variant(&a, ARLO_CFG_PID_KP_L, 0.25f);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &a));

    boot_core_fail_read_at(CFG_SLOT0);

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_INVALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
}

/* The fault is per blob (§5): a config read failure leaves the untouched
 * cal blob FACTORY and fault-free. */
void test_boot_read_fail_scoped_to_one_blob(void) {
    arlo_config_t a, b;
    save_two_configs(&a, &b);

    boot_core_fail_read_at(CFG_SLOT0);

    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
}

/* ---- unchanged baselines: normal boots stay fault-free --------------------- */

/* Two VALID slots, no read failure: VALID, highest seq loaded, no fault. */
void test_boot_two_valid_no_fault(void) {
    arlo_config_t a, b;
    save_two_configs(&a, &b);

    boot_core();

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_VALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_VALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
    config_assert_eq(arlo_nvm_config_image(&g_nvm), &b);
}

/* Fresh medium: both blobs FACTORY, defaults, no fault (§5, §6). */
void test_boot_factory_no_fault(void) {
    boot_core();

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
}

/* A good commit after a faulted boot clears the fault (§5 lifecycle): the
 * read failure was transient, the retry verifies byte-exact (A3). */
void test_fault_cleared_by_good_commit(void) {
    arlo_config_t a, b, c;
    save_two_configs(&a, &b);

    boot_core_fail_read_at(CFG_SLOT0);
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));

    config_variant(&c, ARLO_CFG_PID_KP_L, 0.5f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &c));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
}

/* ---- default-ops composition: inter-row WDT feed (arlobot-thlj.2) ---------
 * Production PSoC composes with cfg.nvm_ops = NULL, so the core's row
 * loops run on default_ops: read/write/erase bound to the ports/nvm.h
 * globals above and feed bound to nvm_wdt_feed. The contract (nvmcore.h,
 * ADR-0031): a feed after every successfully completed row — never after
 * a failed row, never before the first row, never inside a row op. */

/* Boot a fresh core view over the default (ports/nvm.h) composition. */
static void boot_core_default(void) {
    rig_reset();
    arlo_nvm_init(&g_nvm, NULL);
    arlo_nvm_boot(&g_nvm);
}

/* Pin the exact alternating row/feed log: n_rows row events of `kind`,
 * starting at `base`, each immediately followed by one feed — so the log
 * is exactly 2*n_rows long (nothing before the first row, nothing after
 * the last feed) and the feed count matches. */
static void assert_row_feed_pattern(size_t n_rows, char kind, uint16_t base) {
    size_t i;
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U * (unsigned)n_rows, (unsigned)g_nevt, "event log length");
    for (i = 0; i < n_rows; i++) {
        TEST_ASSERT_EQUAL_CHAR_MESSAGE(kind, g_evt[2 * i].kind, "row event kind");
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)(base + (uint16_t)(i * ROW_BYTES)), g_evt[2 * i].off,
                                      "row offset");
        TEST_ASSERT_EQUAL_CHAR_MESSAGE('F', g_evt[2 * i + 1].kind, "feed after each row");
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)n_rows, g_feed_count, "one feed per row");
}

/* Full NVM_ERASE (64 rows, one erase_rows call each): a feed after every
 * row bounds the inter-feed gap to one row (≤ 20 ms ≪ 200 ms WDT window).
 * Before the fix default_ops.feed was NULL → zero feeds over the whole
 * erase (the regression this bead pins). */
void test_default_ops_erase_all_feeds_after_every_row(void) {
    boot_core_default();

    TEST_ASSERT_TRUE(arlo_nvm_erase_all(&g_nvm));

    assert_row_feed_pattern(64U, 'E', 0U);
    /* the medium really was wiped row by row */
    for (uint16_t i = 0; i < MED_BYTES; i++) {
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(0x00, g_med[i], "medium erased");
    }
}

/* Config commit: header row + ceil(76/16) = 5 payload rows into slot 0,
 * one write_rows call each, each followed by a feed. */
void test_default_ops_commit_feeds_after_every_row(void) {
    arlo_config_t c;
    config_variant(&c, ARLO_CFG_PID_KP_L, 0.25f);
    boot_core_default();

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &c));

    assert_row_feed_pattern(6U, 'W', CFG_SLOT0);
}

/* Erase row failure (row 3): the loop stops at the first failed row and
 * must NOT feed after it — the last event is the failed erase. */
void test_default_ops_erase_failure_no_feed_after_failed_row(void) {
    boot_core_default();
    g_fail_erase_off = 48U; /* row 3 */
    g_fail_erase_armed = 1;

    TEST_ASSERT_FALSE(arlo_nvm_erase_all(&g_nvm));

    /* E@0 F E@16 F E@32 F E@48(fail) — 3 feeds, none after the failure */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(7U, (unsigned)g_nevt, "log stops at the failed row");
    TEST_ASSERT_EQUAL_CHAR('E', g_evt[6].kind);
    TEST_ASSERT_EQUAL_INT(48, g_evt[6].off);
    TEST_ASSERT_EQUAL_CHAR('F', g_evt[5].kind);
    TEST_ASSERT_EQUAL_INT(3, g_feed_count);
}

/* Commit write failure (second payload row): same contract — the commit
 * aborts with NVM_ERROR and the last event is the failed write, no feed
 * after it. */
void test_default_ops_commit_failure_no_feed_after_failed_row(void) {
    arlo_config_t c;
    config_variant(&c, ARLO_CFG_PID_KP_L, 0.25f);
    boot_core_default();
    g_fail_write_off = (uint16_t)(CFG_SLOT0 + 2U * ROW_BYTES); /* second payload row */
    g_fail_write_armed = 1;

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, arlo_nvm_commit_config(&g_nvm, &c));

    /* W@0 F W@16 F W@32(fail) — 2 feeds, none after the failure */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(5U, (unsigned)g_nevt, "log stops at the failed row");
    TEST_ASSERT_EQUAL_CHAR('W', g_evt[4].kind);
    TEST_ASSERT_EQUAL_INT((int)(CFG_SLOT0 + 2U * ROW_BYTES), g_evt[4].off);
    TEST_ASSERT_EQUAL_CHAR('F', g_evt[3].kind);
    TEST_ASSERT_EQUAL_INT(2, g_feed_count);
}

/* ---- main ------------------------------------------------------------------ */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    UnityBegin("test/test_nvm_boot.c");
    RUN_CASE(test_boot_header_read_fail_sibling_valid_faults);
    RUN_CASE(test_boot_payload_read_fail_sibling_valid_faults);
    RUN_CASE(test_boot_read_fail_sibling_erased_invalid);
    RUN_CASE(test_boot_read_fail_scoped_to_one_blob);
    RUN_CASE(test_boot_two_valid_no_fault);
    RUN_CASE(test_boot_factory_no_fault);
    RUN_CASE(test_fault_cleared_by_good_commit);
    RUN_CASE(test_default_ops_erase_all_feeds_after_every_row);
    RUN_CASE(test_default_ops_commit_feeds_after_every_row);
    RUN_CASE(test_default_ops_erase_failure_no_feed_after_failed_row);
    RUN_CASE(test_default_ops_commit_failure_no_feed_after_failed_row);
    return UnityEnd();
}
