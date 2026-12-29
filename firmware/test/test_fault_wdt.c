/* test_fault_wdt.c — Unity suite for the PSoC 5LP fault/watchdog adapter
 * (bead arlobot-b8eo.2): adapters/psoc5/adapters/fault_wdt.c compiled on
 * the host against the mocked Creator APIs in test/mocks/psoc5/ (L2
 * layer, docs/design/psoc5-adapter-mapping.md §12.6).
 *
 * Coverage (bead acceptance): the marker-first boot-code priority of
 * fault_wdt_boot_code() — the regression case is WDT cause + hard-fault
 * marker → code 3 (the §2 hard-fault pattern always co-produces both, so
 * the old WDT-wins ordering misreported every fault as a bare wdt_reset);
 * the full priority matrix; and fault_marker_take() take-once semantics
 * on the shared .noinit channel. fault_wdt_boot() itself is not called:
 * it reads the DHCSR debug register at a fixed address (device-only).
 */
#include "fault.h"
#include "fault_wdt.h"
#include "mock_psoc5.h"
#include "safety.h"
#include "unity.h"

void setUp(void) {
    mock_psoc_reset();
    /* The .noinit marker channel is process-static across tests; drain
     * both bits so each test starts from "no marker". */
    (void)fault_marker_take(FAULT_MARKER_HARD_FAULT);
    (void)fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED);
}

void tearDown(void) {}

/* The regression case (safety §2 pattern): the handler wrote the marker
 * then spun unfed, so the reset IS a WDT reset — code 3 must win. */
void test_wdt_cause_with_hard_marker_reports_hard_fault(void) {
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_HARD_FAULT,
                             fault_wdt_boot_code(RESET_CAUSE_WDT, true, false));
}

/* A WDT boot with no marker stays a plain wdt_reset (code 2). */
void test_wdt_cause_alone_reports_wdt_reset(void) {
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_WDT_RESET,
                             fault_wdt_boot_code(RESET_CAUSE_WDT, false, false));
}

void test_nvm_marker_with_wdt_cause_reports_nvm_failed(void) {
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_NVM_ERASE_FAILED,
                             fault_wdt_boot_code(RESET_CAUSE_WDT, false, true));
}

void test_hard_marker_alone_reports_hard_fault(void) {
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_HARD_FAULT,
                             fault_wdt_boot_code(RESET_CAUSE_POR, true, false));
}

void test_nvm_marker_alone_reports_nvm_failed(void) {
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_NVM_ERASE_FAILED,
                             fault_wdt_boot_code(RESET_CAUSE_SOFTWARE, false, true));
}

/* Both markers present: hard fault outranks the erase failure. */
void test_both_markers_hard_fault_wins(void) {
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_HARD_FAULT,
                             fault_wdt_boot_code(RESET_CAUSE_WDT, true, true));
}

void test_clean_boot_reports_no_code(void) {
    TEST_ASSERT_EQUAL_UINT16(0u, fault_wdt_boot_code(RESET_CAUSE_POR, false, false));
    TEST_ASSERT_EQUAL_UINT16(0u, fault_wdt_boot_code(RESET_CAUSE_UNKNOWN, false, false));
    TEST_ASSERT_EQUAL_UINT16(0u, fault_wdt_boot_code(RESET_CAUSE_BROWNOUT, false, false));
}

/* Take-once on the shared channel: set → first take true, second false,
 * and the other marker is untouched. */
void test_marker_take_once_hard(void) {
    fault_marker_set(FAULT_MARKER_HARD_FAULT);
    TEST_ASSERT_TRUE(fault_marker_take(FAULT_MARKER_HARD_FAULT));
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_HARD_FAULT));
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED));
}

void test_marker_take_once_nvm(void) {
    fault_marker_set(FAULT_MARKER_NVM_ERASE_FAILED);
    TEST_ASSERT_TRUE(fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED));
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED));
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_HARD_FAULT));
}

/* End-to-end of the §2 pattern as psoc_main wires it: set the marker
 * (handler), then classify from the takes — code 3 on this boot, code 0
 * on the next (marker consumed). */
void test_full_pattern_latches_code_3_then_clears(void) {
    fault_marker_set(FAULT_MARKER_HARD_FAULT);

    const bool marker_hard = fault_marker_take(FAULT_MARKER_HARD_FAULT);
    const bool marker_nvm = fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_HARD_FAULT,
                             fault_wdt_boot_code(RESET_CAUSE_WDT, marker_hard, marker_nvm));

    /* Next boot: the marker is gone, so only the raw reset cause can
     * speak (a bare WDT cause still reports code 2 by design). */
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_HARD_FAULT));
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED));
    TEST_ASSERT_EQUAL_UINT16(0u, fault_wdt_boot_code(RESET_CAUSE_POR, false, false));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_wdt_cause_with_hard_marker_reports_hard_fault);
    RUN_TEST(test_wdt_cause_alone_reports_wdt_reset);
    RUN_TEST(test_nvm_marker_with_wdt_cause_reports_nvm_failed);
    RUN_TEST(test_hard_marker_alone_reports_hard_fault);
    RUN_TEST(test_nvm_marker_alone_reports_nvm_failed);
    RUN_TEST(test_both_markers_hard_fault_wins);
    RUN_TEST(test_clean_boot_reports_no_code);
    RUN_TEST(test_marker_take_once_hard);
    RUN_TEST(test_marker_take_once_nvm);
    RUN_TEST(test_full_pattern_latches_code_3_then_clears);
    return (int)UNITY_END();
}
