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
 * Plus the physical-reset reboot entry (fault_wdt_reboot): the act is a
 * CySoftwareReset (escaped via the mock event hook), the erase-failure
 * code rides the marker BEFORE the reset, and a software cause
 * classifies to boot code 0 (the §5 RESET-only latch clear).
 */
#define _POSIX_C_SOURCE 200809L

#include <setjmp.h>
#include <signal.h>
#include <string.h>
#include <sys/time.h>

#include "fault.h"
#include "fault_wdt.h"
#include "mock_psoc5.h"
#include "safety.h"
#include "unity.h"

/* Escape plumbing for the never-returning fault_wdt_reboot: the mock
 * event hook siglongjmps back at the exact CySoftwareReset boundary; a
 * short SIGALRM is the backstop escape if the reset is never issued
 * (contract violation — run_reboot then fails). */
static sigjmp_buf s_escape;
static volatile sig_atomic_t s_escape_armed = 0;

static void alarm_handler(int sig) {
    (void)sig;
    if (s_escape_armed) {
        s_escape_armed = 0;
        siglongjmp(s_escape, 1);
    }
}

static void reset_event_hook(int event) {
    if (s_escape_armed && event == MOCK_PSOC_SOFTWARE_RESET) {
        s_escape_armed = 0;
        siglongjmp(s_escape, 2);
    }
}

void setUp(void) {
    mock_psoc_reset();
    /* The .noinit marker channel is process-static across tests; drain
     * both bits so each test starts from "no marker". */
    (void)fault_marker_take(FAULT_MARKER_HARD_FAULT);
    (void)fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = alarm_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    TEST_ASSERT_EQUAL_INT(0, sigaction(SIGALRM, &sa, NULL));
    mock_psoc_event_hook = reset_event_hook;
    s_escape_armed = 0;
}

void tearDown(void) {}

/* Call fault_wdt_reboot and escape at the reset boundary. Returns 0 on
 * the expected escape (CySoftwareReset reached), -1 if the function
 * returned at all (contract violation → caller fails). */
static int run_reboot(uint16_t boot_code) {
    if (sigsetjmp(s_escape, 1) == 0) {
        s_escape_armed = 1;
        struct itimerval it;
        it.it_interval.tv_sec = 0;
        it.it_interval.tv_usec = 0;
        it.it_value.tv_sec = 0;
        it.it_value.tv_usec = 2000; /* fires only if the reset never comes */
        setitimer(ITIMER_REAL, &it, NULL);
        fault_wdt_reboot(boot_code);
        return -1; /* unreachable if the contract holds */
    }
    struct itimerval off;
    memset(&off, 0, sizeof off);
    setitimer(ITIMER_REAL, &off, NULL);
    return 0;
}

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

/* ---- physical-reset reboot entry (psoc_main RESET / NVM_ERASE act) ------
 * The reboot act is a real CySoftwareReset, not a software re-init: the
 * software cause must classify to boot code 0 (the §5 RESET-only latch
 * clear), and only the erase-failure code rides the marker across. */

/* The RESC decode half of the chain: CY_RESET_SW alone maps to
 * RESET_CAUSE_SOFTWARE; a co-set WDT bit still outranks it (a WDT reset
 * must latch code 2 no matter what else fired). */
void test_decode_software_bit(void) {
    TEST_ASSERT_EQUAL_INT(RESET_CAUSE_SOFTWARE, fault_wdt_decode_reset_cause(CY_RESET_SW));
    TEST_ASSERT_EQUAL_INT(RESET_CAUSE_WDT,
                          fault_wdt_decode_reset_cause((uint8_t)(CY_RESET_SW | CY_RESET_WD)));
}

/* Full classification chain for a clean command reboot: software cause,
 * no marker → code 0, i.e. the rebooted app runs the §5 latch clear and
 * is NOT IDLE-blocked. */
void test_software_cause_classifies_clean(void) {
    TEST_ASSERT_EQUAL_UINT16(
        0u, fault_wdt_boot_code(fault_wdt_decode_reset_cause(CY_RESET_SW), false, false));
}

/* fault_wdt_reboot(0): the act reaches CySoftwareReset (escaped at the
 * boundary) and writes nothing to the marker channel — the next boot
 * (software cause, no marker) classifies clean. */
void test_reboot_clean_code_issues_physical_reset(void) {
    TEST_ASSERT_EQUAL_INT(0, run_reboot(0u));
    TEST_ASSERT_EQUAL_UINT(1u, mock_psoc_software_reset_count);
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_HARD_FAULT));
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED));
}

/* fault_wdt_reboot(code 6): the erase marker is set BEFORE the reset
 * (the escape point is the reset itself, and the marker is already
 * present there), so the next boot's marker-first classification owns
 * code 6 across the software cause — the §4 C21 contract survives the
 * physical reset. */
void test_reboot_nvm_code_marks_before_reset(void) {
    TEST_ASSERT_EQUAL_INT(0, run_reboot(ARLO_FAULT_NVM_ERASE_FAILED));
    TEST_ASSERT_EQUAL_UINT(1u, mock_psoc_software_reset_count);
    TEST_ASSERT_TRUE(fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED));
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED)); /* take-once */
    TEST_ASSERT_EQUAL_UINT16(
        ARLO_FAULT_NVM_ERASE_FAILED,
        fault_wdt_boot_code(fault_wdt_decode_reset_cause(CY_RESET_SW), false, true));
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
    RUN_TEST(test_decode_software_bit);
    RUN_TEST(test_software_cause_classifies_clean);
    RUN_TEST(test_reboot_clean_code_issues_physical_reset);
    RUN_TEST(test_reboot_nvm_code_marks_before_reset);
    return (int)UNITY_END();
}
