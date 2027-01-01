/* test_nvm_eeprom.c — Unity suite for the PSoC 5LP NVRAM adapter (bead
 * arlobot-v1o.2.3.1): adapters/psoc5/adapters/nvm_eeprom.c compiled on the
 * host against the mocked SPC/Flash APIs in test/mocks/cyspc/ (L2 layer,
 * docs/design/psoc5-adapter-mapping.md §9.2). Discharges the §9.2 test
 * matrix / §9.3 checklist C1–C6, C8: command selection, alignment/bounds
 * rejection with zero SPC calls, row iteration + addressing, feed absence
 * (the adapter never feeds — arlobot-kalu.1), the nvm_wdt_feed forwarding
 * seam, dieTemperature ordering, error propagation at every call
 * site, and durability (read-back equals the image after true; erase state
 * 0x00). Asserts on the recorded call sequence and medium contents only —
 * never on timing. This is L2 evidence only: it proves adapter logic
 * against mocks, never silicon behavior (L3/F4 not discharged here).
 *
 * Command-selection note (C1, risk R1): the mock tree exposes no
 * cy_em_eeprom entry point and no CySpcLoadMultiByte/program-only command,
 * so any use of a banned path would fail the link, and the exact-log
 * assertions below prove the row flow uses only load/write/erase.
 */
#include <string.h>

#include "CyFlash.h"
#include "fault.h"
#include "mock_cyspc.h"
#include "nvm.h"
#include "nvm_eeprom.h"
#include "unity.h"

#define DIE_TEMP_ARGS ((MOCK_CYSPC_DIE_TEMP0 << 8) | MOCK_CYSPC_DIE_TEMP1)

/* ports/fault.h WDT reload stub: nvm_wdt_feed forwards straight here
 * (arlobot-kalu.1). Counts calls so the forwarding test can pin the seam. */
static unsigned g_fault_wdt_feed_calls;

void fault_wdt_feed(void) {
    g_fault_wdt_feed_calls++;
}

void setUp(void) {
    mock_cyspc_reset();
    g_fault_wdt_feed_calls = 0u;
}

void tearDown(void) {}

/* Fill buf with a recognizable per-byte pattern (row r starts with
 * 0x10+r so load events can be traced to their buffer slice). */
static void fill_pattern(uint8_t *buf, unsigned len) {
    for (unsigned i = 0; i < len; i++) {
        buf[i] = (uint8_t)(0x10u + i / NVM_ROW_SIZE * 0x20u + i % NVM_ROW_SIZE);
    }
}

/* Assert the recorded log equals the expected (event, value, aux) triples. */
static void assert_log(const int (*expected)[3], unsigned n) {
    TEST_ASSERT_EQUAL_UINT_MESSAGE(n, mock_cyspc_log_len, "call log length");
    for (unsigned i = 0; i < n; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected[i][0], mock_cyspc_log[i].event, "log event");
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected[i][1], mock_cyspc_log[i].value, "log value");
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected[i][2], mock_cyspc_log[i].aux, "log aux");
    }
}

/* Count events of one kind. */
static unsigned count_event(int event) {
    unsigned n = 0u;
    for (unsigned i = 0; i < mock_cyspc_log_len; i++) {
        if (mock_cyspc_log[i].event == event) {
            n++;
        }
    }
    return n;
}

/* --- init (mapping §9.5.3) -------------------------------------------------- */

/* CySetTemp() first (dieTemperature must exist before any row op), then
 * CyEEPROM_Start(); nothing else. */
static void test_init_settemp_then_eeprom_start(void) {
    static const int expected[][3] = {
        {MOCK_CYSPC_SETTEMP, -1, -1},
        {MOCK_CYSPC_EEPROM_START, -1, -1},
    };
    nvm_eeprom_init();
    assert_log(expected, 2);
    TEST_ASSERT_EQUAL_UINT8(MOCK_CYSPC_DIE_TEMP0, dieTemperature[0]);
    TEST_ASSERT_EQUAL_UINT8(MOCK_CYSPC_DIE_TEMP1, dieTemperature[1]);
}

/* --- command selection (C1) -------------------------------------------------- */

/* Single-row write: exactly the §9.5.1 row flow — one CySetTemp, one
 * lock/load/write/unlock cycle with the row-buffer load carrying the data
 * and the dieTemperature pair on the write command. No multi-byte or
 * program-only command exists in the mock tree (R1 link proof). */
static void test_write_single_row_command_sequence(void) {
    uint8_t buf[NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    static const int expected[][3] = {
        {MOCK_CYSPC_SETTEMP, -1, -1},    {MOCK_CYSPC_LOCK, -1, -1},
        {MOCK_CYSPC_LOAD_ROW, 0x10, 16}, {MOCK_CYSPC_WRITE_ROW, 0, DIE_TEMP_ARGS},
        {MOCK_CYSPC_UNLOCK, -1, -1},
    };
    TEST_ASSERT_TRUE(nvm_write_rows(0, buf, 1));
    assert_log(expected, 5);
}

/* --- alignment/bounds rejection (C2): zero SPC calls -------------------- */

static void test_write_rejects_unaligned_offset(void) {
    uint8_t buf[NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    TEST_ASSERT_FALSE(nvm_write_rows(8, buf, 1));
    TEST_ASSERT_EQUAL_UINT(0u, mock_cyspc_log_len);
}

static void test_write_rejects_out_of_bounds(void) {
    uint8_t buf[2 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    TEST_ASSERT_FALSE(nvm_write_rows(2032, buf, 2)); /* 2032+32 > 2048 */
    TEST_ASSERT_FALSE(nvm_write_rows(0, buf, 129));  /* 129 rows > 2048 B */
    TEST_ASSERT_EQUAL_UINT(0u, mock_cyspc_log_len);
}

static void test_write_rejects_null_buffer(void) {
    TEST_ASSERT_FALSE(nvm_write_rows(0, NULL, 1));
    TEST_ASSERT_EQUAL_UINT(0u, mock_cyspc_log_len);
}

static void test_erase_rejects_bad_requests(void) {
    TEST_ASSERT_FALSE(nvm_erase_rows(8, 1));    /* unaligned */
    TEST_ASSERT_FALSE(nvm_erase_rows(2032, 2)); /* out of bounds */
    TEST_ASSERT_EQUAL_UINT(0u, mock_cyspc_log_len);
}

/* An empty request is trivially durable and touches nothing. */
static void test_zero_rows_is_noop_true(void) {
    uint8_t buf[NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    TEST_ASSERT_TRUE(nvm_write_rows(0, buf, 0));
    TEST_ASSERT_TRUE(nvm_erase_rows(0, 0));
    TEST_ASSERT_EQUAL_UINT(0u, mock_cyspc_log_len);
}

/* --- row iteration + addressing (C2/C3) -------------------------------------- */

/* 3-row write at off=32: one load+write per row, ascending row addresses
 * off/16+i = 2,3,4, each load carrying its own buffer slice. */
static void test_write_row_iteration_ascending_addresses(void) {
    uint8_t buf[3 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    static const int expected[][3] = {
        {MOCK_CYSPC_SETTEMP, -1, -1},    {MOCK_CYSPC_LOCK, -1, -1},
        {MOCK_CYSPC_LOAD_ROW, 0x10, 16}, {MOCK_CYSPC_WRITE_ROW, 2, DIE_TEMP_ARGS},
        {MOCK_CYSPC_UNLOCK, -1, -1},     {MOCK_CYSPC_LOCK, -1, -1},
        {MOCK_CYSPC_LOAD_ROW, 0x30, 16}, {MOCK_CYSPC_WRITE_ROW, 3, DIE_TEMP_ARGS},
        {MOCK_CYSPC_UNLOCK, -1, -1},     {MOCK_CYSPC_LOCK, -1, -1},
        {MOCK_CYSPC_LOAD_ROW, 0x50, 16}, {MOCK_CYSPC_WRITE_ROW, 4, DIE_TEMP_ARGS},
        {MOCK_CYSPC_UNLOCK, -1, -1},
    };
    TEST_ASSERT_TRUE(nvm_write_rows(32, buf, 3));
    assert_log(expected, 13);
}

/* --- Feed absence (C3, arlobot-kalu.1): the adapter never feeds ----------
 * The owner of the row loop owns the feed (ADR-0031 addendum): the core
 * feeds after each completed row of its one-row-per-call loops, and the
 * adapter performs no feeding at all — even for direct multi-row batches,
 * which are unfed by contract (ports/nvm.h: caller feeds around them).
 * These tests pin the absence; the composed one-feed-per-row schedule is
 * proven end-to-end by test_nvm_feed_compose.c. */

static void test_write_rows_never_feeds(void) {
    uint8_t buf[3 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    TEST_ASSERT_TRUE(nvm_write_rows(0, buf, 3));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, count_event(MOCK_CYSPC_FEED), "adapter fed (C3)");
}

static void test_erase_rows_never_feeds(void) {
    TEST_ASSERT_TRUE(nvm_erase_rows(0, 3));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, count_event(MOCK_CYSPC_FEED), "adapter fed (C3)");
}

/* The ports/nvm.h feed seam forwards straight to the fault-seam WDT
 * reload (nvm_wdt_feed → fault_wdt_feed), once per call, and the row
 * loops themselves never reach it. */
static void test_wdt_feed_forwards_to_fault_seam(void) {
    nvm_wdt_feed();
    nvm_wdt_feed();
    TEST_ASSERT_EQUAL_UINT(2u, g_fault_wdt_feed_calls);
    uint8_t buf[2 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    TEST_ASSERT_TRUE(nvm_write_rows(0, buf, 2));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2u, g_fault_wdt_feed_calls, "row loop fed from adapter");
}

/* --- dieTemperature ordering (C4) --------------------------------------------- */

/* Fresh adapter (no init): the batch itself refreshes die temperature —
 * exactly one CySetTemp, before the first row write, and the write command
 * carries dieTemperature[0], dieTemperature[1]. */
static void test_settemp_once_per_batch_before_first_write(void) {
    uint8_t buf[3 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    TEST_ASSERT_TRUE(nvm_write_rows(0, buf, 3));
    TEST_ASSERT_EQUAL_UINT(1u, count_event(MOCK_CYSPC_SETTEMP));
    /* SETTEMP is the very first event, hence before the first WRITE_ROW. */
    TEST_ASSERT_EQUAL_INT(MOCK_CYSPC_SETTEMP, mock_cyspc_log[0].event);
    for (unsigned i = 0; i < mock_cyspc_log_len; i++) {
        if (mock_cyspc_log[i].event == MOCK_CYSPC_WRITE_ROW) {
            TEST_ASSERT_EQUAL_INT(DIE_TEMP_ARGS, mock_cyspc_log[i].aux);
        }
    }
}

static void test_erase_settemp_once_per_batch(void) {
    TEST_ASSERT_TRUE(nvm_erase_rows(0, 2));
    TEST_ASSERT_EQUAL_UINT(1u, count_event(MOCK_CYSPC_SETTEMP));
    TEST_ASSERT_EQUAL_INT(MOCK_CYSPC_SETTEMP, mock_cyspc_log[0].event);
}

/* --- error propagation (C5): fail-stop, SPC released, no later rows ---------- */

/* Number of LOCK events after the first failure point must be 1 (the
 * failed row's own attempt) — no subsequent row is ever started. */
static void test_error_at_lock(void) {
    uint8_t buf[2 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    mock_cyspc_inject(MOCK_CYSPC_SITE_LOCK, (int)CYRET_LOCKED);
    TEST_ASSERT_FALSE(nvm_write_rows(0, buf, 2));
    /* Lock never acquired: no unlock (we do not release a lock we do not
     * hold), no load, no write. */
    static const int expected[][3] = {
        {MOCK_CYSPC_SETTEMP, -1, -1},
        {MOCK_CYSPC_LOCK, -1, -1},
    };
    assert_log(expected, 2);
}

static void test_error_at_load(void) {
    uint8_t buf[2 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    mock_cyspc_inject(MOCK_CYSPC_SITE_LOAD, (int)CYRET_UNKNOWN);
    TEST_ASSERT_FALSE(nvm_write_rows(0, buf, 2));
    /* SPC unlocked at the failed row; no write command, no second row. */
    static const int expected[][3] = {
        {MOCK_CYSPC_SETTEMP, -1, -1},
        {MOCK_CYSPC_LOCK, -1, -1},
        {MOCK_CYSPC_LOAD_ROW, 0x10, 16},
        {MOCK_CYSPC_UNLOCK, -1, -1},
    };
    assert_log(expected, 4);
}

static void test_error_at_write(void) {
    uint8_t buf[2 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    mock_cyspc_inject(MOCK_CYSPC_SITE_WRITE, (int)CYRET_UNKNOWN);
    TEST_ASSERT_FALSE(nvm_write_rows(0, buf, 2));
    static const int expected[][3] = {
        {MOCK_CYSPC_SETTEMP, -1, -1},    {MOCK_CYSPC_LOCK, -1, -1},
        {MOCK_CYSPC_LOAD_ROW, 0x10, 16}, {MOCK_CYSPC_WRITE_ROW, 0, DIE_TEMP_ARGS},
        {MOCK_CYSPC_UNLOCK, -1, -1},
    };
    assert_log(expected, 5);
}

/* Post-command status failure (SPC busy-wait reports an error): the first
 * status check (after the load) fails — unlock, false, no write command,
 * no subsequent row. */
static void test_error_at_status_read(void) {
    uint8_t buf[2 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    mock_cyspc_inject(MOCK_CYSPC_SITE_STATUS, (int)CY_SPC_STATUS_ROW_ID);
    TEST_ASSERT_FALSE(nvm_write_rows(0, buf, 2));
    static const int expected[][3] = {
        {MOCK_CYSPC_SETTEMP, -1, -1},
        {MOCK_CYSPC_LOCK, -1, -1},
        {MOCK_CYSPC_LOAD_ROW, 0x10, 16},
        {MOCK_CYSPC_UNLOCK, -1, -1},
    };
    assert_log(expected, 4);
}

static void test_error_at_erase(void) {
    mock_cyspc_inject(MOCK_CYSPC_SITE_ERASE, (int)CYRET_UNKNOWN);
    TEST_ASSERT_FALSE(nvm_erase_rows(0, 2));
    static const int expected[][3] = {
        {MOCK_CYSPC_SETTEMP, -1, -1},
        {MOCK_CYSPC_LOCK, -1, -1},
        {MOCK_CYSPC_ERASE_ROW, 0, DIE_TEMP_ARGS},
        {MOCK_CYSPC_UNLOCK, -1, -1},
    };
    assert_log(expected, 4);
    /* A failed erase leaves the medium untouched (see durability below). */
}

/* A failed row write must not alter the medium either (write-completion
 * semantics): with the status site armed, the operation reports failure
 * and the row keeps its previous contents. */
static void test_status_failure_leaves_medium_unchanged(void) {
    uint8_t buf[NVM_ROW_SIZE];
    uint8_t readback[NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    TEST_ASSERT_TRUE(nvm_write_rows(16, buf, 1)); /* seed row 1 */
    buf[0] = 0xEE;                                /* attempted overwrite */
    mock_cyspc_inject(MOCK_CYSPC_SITE_STATUS, (int)CY_SPC_STATUS_ROW_ID);
    TEST_ASSERT_FALSE(nvm_write_rows(16, buf, 1));
    TEST_ASSERT_TRUE(nvm_read(16, readback, NVM_ROW_SIZE));
    /* Row 1 keeps its pre-write content: the failed program changed nothing. */
    TEST_ASSERT_EQUAL_UINT8(0x10u, readback[0]);
}

/* --- durability (C6, A3) ------------------------------------------------------- */

/* After write_rows returns true, nvm_read reflects the full image — the
 * mock medium only changed when each row command completed. */
static void test_write_durability_readback_equals_image(void) {
    uint8_t buf[3 * NVM_ROW_SIZE];
    uint8_t readback[3 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    TEST_ASSERT_TRUE(nvm_write_rows(64, buf, 3));
    TEST_ASSERT_TRUE(nvm_read(64, readback, sizeof(readback)));
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(buf, readback, sizeof(readback), "read-back image");
    /* The medium itself (not a cache) holds the image. */
    TEST_ASSERT_EQUAL_MEMORY(buf, &mock_cyspc_medium[64], sizeof(buf));
}

/* erase_rows contract: true ⇒ every erased row reads 0x00 (PSoC erased
 * state), same durability wording as writes (C8). */
static void test_erase_durability_reads_zero(void) {
    uint8_t buf[2 * NVM_ROW_SIZE];
    uint8_t readback[2 * NVM_ROW_SIZE];
    fill_pattern(buf, sizeof(buf));
    TEST_ASSERT_TRUE(nvm_write_rows(0, buf, 2));
    TEST_ASSERT_TRUE(nvm_erase_rows(0, 2));
    TEST_ASSERT_TRUE(nvm_read(0, readback, sizeof(readback)));
    for (unsigned i = 0; i < sizeof(readback); i++) {
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0u, readback[i], "erased state must be 0x00");
    }
}

/* --- nvm_read ------------------------------------------------------------------ */

static void test_read_bounds_and_null(void) {
    uint8_t buf[NVM_ROW_SIZE];
    TEST_ASSERT_FALSE(nvm_read(2040, buf, 16)); /* 2040+16 > 2048 */
    TEST_ASSERT_FALSE(nvm_read(0, NULL, 4));
    TEST_ASSERT_TRUE(nvm_read(0, buf, 0));          /* empty read is fine */
    TEST_ASSERT_EQUAL_UINT(0u, mock_cyspc_log_len); /* reads never touch SPC */
}

static void test_read_is_memory_mapped(void) {
    uint8_t readback[4];
    mock_cyspc_medium[100] = 0xA5;
    mock_cyspc_medium[103] = 0x5A;
    TEST_ASSERT_TRUE(nvm_read(100, readback, 4));
    TEST_ASSERT_EQUAL_UINT8(0xA5, readback[0]);
    TEST_ASSERT_EQUAL_UINT8(0x00, readback[1]);
    TEST_ASSERT_EQUAL_UINT8(0x00, readback[2]);
    TEST_ASSERT_EQUAL_UINT8(0x5A, readback[3]);
    TEST_ASSERT_EQUAL_UINT(0u, mock_cyspc_log_len); /* no SPC involvement */
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_init_settemp_then_eeprom_start);
    RUN_TEST(test_write_single_row_command_sequence);
    RUN_TEST(test_write_rejects_unaligned_offset);
    RUN_TEST(test_write_rejects_out_of_bounds);
    RUN_TEST(test_write_rejects_null_buffer);
    RUN_TEST(test_erase_rejects_bad_requests);
    RUN_TEST(test_zero_rows_is_noop_true);
    RUN_TEST(test_write_row_iteration_ascending_addresses);
    RUN_TEST(test_write_rows_never_feeds);
    RUN_TEST(test_erase_rows_never_feeds);
    RUN_TEST(test_wdt_feed_forwards_to_fault_seam);
    RUN_TEST(test_settemp_once_per_batch_before_first_write);
    RUN_TEST(test_erase_settemp_once_per_batch);
    RUN_TEST(test_error_at_lock);
    RUN_TEST(test_error_at_load);
    RUN_TEST(test_error_at_write);
    RUN_TEST(test_error_at_status_read);
    RUN_TEST(test_error_at_erase);
    RUN_TEST(test_status_failure_leaves_medium_unchanged);
    RUN_TEST(test_write_durability_readback_equals_image);
    RUN_TEST(test_erase_durability_reads_zero);
    RUN_TEST(test_read_bounds_and_null);
    RUN_TEST(test_read_is_memory_mapped);
    /* UNITY_END evaluates to the failure count — returning it is what makes
     * a failing suite exit nonzero (and ctest fail); a bare call would
     * always exit 0. */
    return UNITY_END();
}
