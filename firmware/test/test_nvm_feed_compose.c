/* test_nvm_feed_compose.c — composed-path watchdog-feed proof (bead
 * arlobot-kalu.1, ADR-0031 addendum): the production DEFAULT composition
 * (arlo_nvm_init with ops == NULL, exactly like psoc_main.c) drives the
 * blob core over the real PSoC adapter (adapters/psoc5/adapters/
 * nvm_eeprom.c) against the mocked SPC/EEPROM medium, and the ONLY feed
 * source is the core's own loop discipline:
 *
 *   core commit/erase loop → ops.feed → default_feed → nvm_wdt_feed
 *     (nvm_eeprom.c) → fault_wdt_feed (stubbed here, counted)
 *
 * The adapter performs no feeding of its own (pinned by
 * test_nvm_eeprom.c), so these tests prove the end-to-end invariant:
 * exactly one feed per successfully completed row, none after a failed
 * row, none inside a row operation (lock/unlock pair). The mid-loop
 * failed-row schedule at row N > 1 is pinned core-level by test_nvram.c
 * (test_feed_hook_failed_row_no_feed); the mock here injects per call
 * site, not per row, so this suite covers first-row failure.
 */
#include <string.h>

#include "config.h"
#include "fault.h"
#include "mock_cyspc.h"
#include "nvm.h"
#include "nvmcore.h"
#include "unity.h"

/* The fault-seam WDT reload (ports/fault.h): the single feed sink of the
 * default composition. Counted AND logged into the mock call log so feed
 * placement can be asserted against the lock/unlock boundaries. */
static unsigned g_feeds;

void fault_wdt_feed(void) {
    g_feeds++;
    mock_cyspc_record_feed();
}

/* ports/fault.h LVD latch: the default composition ships lvd_event NULL
 * and polls this; the stub keeps the link closed and reports "no event". */
bool fault_lvd_event(void) {
    return false;
}

static arlo_nvm_t g_nvm;

void setUp(void) {
    mock_cyspc_reset();
    g_feeds = 0u;
}

void tearDown(void) {}

/* Walk the mock call log: no MOCK_CYSPC_FEED may sit between a LOCK and
 * its UNLOCK (a feed inside a row operation), and the total feed count
 * must equal `expected`. */
static void assert_feeds_between_rows(unsigned expected) {
    unsigned feeds = 0u;
    int inside_row = 0;
    for (unsigned i = 0; i < mock_cyspc_log_len; i++) {
        const int event = mock_cyspc_log[i].event;
        if (event == MOCK_CYSPC_LOCK) {
            inside_row = 1;
        }
        if (event == MOCK_CYSPC_FEED) {
            TEST_ASSERT_EQUAL_INT_MESSAGE(0, inside_row, "feed inside a row");
            feeds++;
        }
        if (event == MOCK_CYSPC_UNLOCK) {
            inside_row = 0;
        }
    }
    TEST_ASSERT_EQUAL_UINT(expected, feeds);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(g_feeds, expected, "feed counter vs log");
}

/* Count completed row commands (write or erase) in the log. */
static unsigned count_row_ops(void) {
    unsigned n = 0u;
    for (unsigned i = 0; i < mock_cyspc_log_len; i++) {
        if (mock_cyspc_log[i].event == MOCK_CYSPC_WRITE_ROW ||
            mock_cyspc_log[i].event == MOCK_CYSPC_ERASE_ROW) {
            n++;
        }
    }
    return n;
}

/* Boot over the default composition (ops == NULL): the erased medium
 * classifies both blobs FACTORY, and boot is read-only — no feeds. */
static void boot_default(void) {
    arlo_nvm_init(&g_nvm, NULL);
    arlo_nvm_boot(&g_nvm);
}

static void test_boot_default_composition_does_not_feed(void) {
    boot_default();
    TEST_ASSERT_EQUAL_UINT(0u, g_feeds);
}

/* Config commit = header row + 5 payload rows = 6 one-row writes:
 * exactly 6 feeds, each strictly between rows. */
static void test_commit_config_one_feed_per_row(void) {
    arlo_config_t cfg;
    boot_default();
    arlo_config_init(&cfg);
    g_feeds = 0u;
    mock_cyspc_reset();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_EQUAL_UINT(6u, count_row_ops());
    assert_feeds_between_rows(6u);
}

/* Second commit lands in the backup slot with the same schedule: the
 * feed count is per operation, not per medium state. */
static void test_commit_config_second_slot_same_schedule(void) {
    arlo_config_t cfg;
    boot_default();
    arlo_config_init(&cfg);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    g_feeds = 0u;
    mock_cyspc_reset();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_EQUAL_UINT(6u, count_row_ops());
    assert_feeds_between_rows(6u);
}

/* S18 budget: erase_all walks all 64 blob rows one row per call —
 * exactly 64 feeds, none inside a row, and the operation completes. */
static void test_erase_all_one_feed_per_row(void) {
    boot_default();
    g_feeds = 0u;
    mock_cyspc_reset();
    TEST_ASSERT_TRUE(arlo_nvm_erase_all(&g_nvm));
    TEST_ASSERT_EQUAL_UINT(64u, count_row_ops());
    assert_feeds_between_rows(64u);
}

/* A failed row gets no feed: with the post-command status poisoned, the
 * header row fails and the commit aborts with zero feeds (the loop exits
 * before the feed call). */
static void test_failed_row_no_feed(void) {
    arlo_config_t cfg;
    boot_default();
    arlo_config_init(&cfg);
    g_feeds = 0u;
    mock_cyspc_reset(); /* reset disarms injections — arm AFTER it */
    mock_cyspc_inject(MOCK_CYSPC_SITE_STATUS, 1 /* any non-SUCCESS code */);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_EQUAL_UINT(0u, g_feeds);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_boot_default_composition_does_not_feed);
    RUN_TEST(test_commit_config_one_feed_per_row);
    RUN_TEST(test_commit_config_second_slot_same_schedule);
    RUN_TEST(test_erase_all_one_feed_per_row);
    RUN_TEST(test_failed_row_no_feed);
    /* UNITY_END evaluates to the failure count — returning it is what makes
     * a failing suite exit nonzero (and ctest fail); a bare call would
     * always exit 0. */
    return UNITY_END();
}
