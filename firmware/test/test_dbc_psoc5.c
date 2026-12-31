/* test_dbc_psoc5.c — Unity suite for the PSoC 5LP DbC fault handler
 * (bead arlobot-5ud7.2): adapters/psoc5/adapters/dbc_psoc5.c compiled on
 * the host against the mocked Creator APIs in test/mocks/psoc5/ (L2
 * layer, docs/design/psoc5-adapter-mapping.md §12.6), linked with the
 * real fault_wdt.c marker channel (fault_marker_set is linker-wrapped
 * only to log the call in the same ordered event log).
 *
 * The handler never returns (core/dbc.h contract), so each call escapes
 * the final spin two ways: a SIGALRM fires while the handler spins (full
 * run), or the mock event hook siglongjmps out at an exact event
 * boundary (ordering probes). The suite pins the contractual order —
 * interrupts off, relay open, record saved, marker set — and that the
 * spin never feeds the WDT.
 */
#define _POSIX_C_SOURCE 200809L

#include <setjmp.h>
#include <signal.h>
#include <string.h>
#include <sys/time.h>

#include "dbc.h"
#include "dbc_psoc5.h"
#include "fault.h"
#include "fault_wdt.h"
#include "mock_psoc5.h"
#include "safety.h"
#include "unity.h"

/* Escape plumbing: sigsetjmp arm point + either the SIGALRM handler
 * (escaped from the spin) or the mock event hook (escaped at an exact
 * logged event) longjmps back here. */
static sigjmp_buf s_escape;
static volatile sig_atomic_t s_escape_armed = 0;
static int s_abort_at_event = -1; /* -1 = only the spin-alarm escapes */

extern void __real_fault_marker_set(fault_marker_t marker);

/* Wrap so the marker write appears in the ordered log (and is an abort
 * boundary): dbc_psoc5.c calls fault_marker_set directly, which is a
 * plain .noinit write the mock cannot otherwise observe. Delegates to
 * the real channel afterwards, so marker semantics stay real. */
void __wrap_fault_marker_set(fault_marker_t marker) {
    mock_psoc_record_event(MOCK_PSOC_MARKER_SET, (int)marker);
    __real_fault_marker_set(marker);
}

static void alarm_handler(int sig) {
    (void)sig;
    if (s_escape_armed) {
        s_escape_armed = 0;
        siglongjmp(s_escape, 1);
    }
}

static void abort_at_event_hook(int event) {
    if (s_escape_armed && event == s_abort_at_event) {
        s_escape_armed = 0;
        siglongjmp(s_escape, 2);
    }
}

void setUp(void) {
    mock_psoc_reset();
    /* Drain the process-static .noinit channels so each test starts from
     * "no marker, no record". */
    (void)fault_marker_take(FAULT_MARKER_HARD_FAULT);
    (void)fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED);
    char const *module = NULL;
    arlo_dbc_kind_t kind = DBC_KIND_ASSERT;
    uint16_t label = 0U;
    (void)arlo_dbc_fault_record_take(&module, &kind, &label);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = alarm_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    TEST_ASSERT_EQUAL_INT(0, sigaction(SIGALRM, &sa, NULL));
    mock_psoc_event_hook = abort_at_event_hook;
    s_abort_at_event = -1;
    s_escape_armed = 0;
}

void tearDown(void) {}

/* Call the never-returning handler and escape from its spin. Returns 0
 * on a full run (escaped from the spin via SIGALRM), nonzero if the
 * handler unexpectedly returned (contract violation → caller fails). */
static int run_fault(char const *module, arlo_dbc_kind_t kind, uint16_t label) {
    if (sigsetjmp(s_escape, 1) == 0) {
        s_escape_armed = 1;
        struct itimerval it;
        it.it_interval.tv_sec = 0;
        it.it_interval.tv_usec = 0;
        it.it_value.tv_sec = 0;
        it.it_value.tv_usec = 2000; /* fires inside the spin */
        setitimer(ITIMER_REAL, &it, NULL);
        arlo_dbc_fault(module, kind, label);
        return -1; /* unreachable if the contract holds */
    }
    s_escape_armed = 0;
    struct itimerval off;
    memset(&off, 0, sizeof(off));
    setitimer(ITIMER_REAL, &off, NULL); /* cancel a still-pending alarm */
    return 0;
}

static void assert_log_prefix(unsigned count) {
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(count, mock_psoc_log_len);
    static int const expected_event[] = {MOCK_PSOC_GLOBAL_INT_DISABLE,
                                         MOCK_PSOC_LEFT_ENABLE_PIN_WRITE,
                                         MOCK_PSOC_RIGHT_ENABLE_PIN_WRITE, MOCK_PSOC_MARKER_SET};
    for (unsigned i = 0; i < count; i++) {
        TEST_ASSERT_EQUAL_INT(expected_event[i], mock_psoc_log[i].event);
    }
}

/* Full run: the complete contractual order in one log — interrupts off,
 * both relay pins low, record saved (proven by content), marker set —
 * then the spin with no WDT feed and no other side effects. */
void test_full_order_and_effects(void) {
    TEST_ASSERT_EQUAL_INT(0, run_fault("testmod", DBC_KIND_REQUIRE, 17U));

    TEST_ASSERT_EQUAL_UINT32(4U, mock_psoc_log_len);
    assert_log_prefix(4U);
    TEST_ASSERT_EQUAL_INT(0, mock_psoc_log[1].value); /* LEFT pin = 0 */
    TEST_ASSERT_EQUAL_INT(0, mock_psoc_log[2].value); /* RIGHT pin = 0 */
    TEST_ASSERT_EQUAL_INT(FAULT_MARKER_HARD_FAULT, mock_psoc_log[3].value);
    TEST_ASSERT_EQUAL_INT(0, mock_psoc_left_enable_pin);
    TEST_ASSERT_EQUAL_INT(0, mock_psoc_right_enable_pin);

    char const *module = NULL;
    arlo_dbc_kind_t kind = DBC_KIND_ASSERT;
    uint16_t label = 0U;
    TEST_ASSERT_TRUE(arlo_dbc_fault_record_take(&module, &kind, &label));
    TEST_ASSERT_EQUAL_STRING("testmod", module);
    TEST_ASSERT_EQUAL_INT(DBC_KIND_REQUIRE, (int)kind);
    TEST_ASSERT_EQUAL_UINT16(17U, label);

    /* The §2 hard-fault marker is set through the real channel. */
    TEST_ASSERT_TRUE(fault_marker_take(FAULT_MARKER_HARD_FAULT));

    /* Spin without feeding: no WDT clear, and nothing else ran. */
    TEST_ASSERT_EQUAL_UINT32(0U, mock_psoc_wdt_clear_count);
    TEST_ASSERT_EQUAL_UINT32(0U, mock_psoc_wdt_start_count);
    TEST_ASSERT_EQUAL_UINT32(0U, mock_psoc_ilo_start_count);
    TEST_ASSERT_EQUAL_INT(0xFFFF, mock_psoc_left_compare); /* PWM untouched */
    TEST_ASSERT_EQUAL_INT(0xFFFF, mock_psoc_right_compare);
}

/* Abort right after the last relay pin write: proves the relay opens
 * BEFORE the record is saved and the marker is set — a fault between
 * those points still leaves the machine de-powered. */
void test_relay_opens_before_record_and_marker(void) {
    s_abort_at_event = MOCK_PSOC_RIGHT_ENABLE_PIN_WRITE;
    TEST_ASSERT_EQUAL_INT(0, run_fault("mid", DBC_KIND_ASSERT, 3U));

    TEST_ASSERT_EQUAL_UINT32(3U, mock_psoc_log_len);
    assert_log_prefix(3U);

    char const *module = NULL;
    arlo_dbc_kind_t kind = DBC_KIND_ASSERT;
    uint16_t label = 0U;
    TEST_ASSERT_FALSE(arlo_dbc_fault_record_take(&module, &kind, &label));
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_HARD_FAULT));
}

/* Abort inside the marker call (before the real write): proves the
 * record is saved BEFORE the marker is set — a boot that sees the marker
 * can always read the triple too. */
void test_record_saved_before_marker(void) {
    s_abort_at_event = MOCK_PSOC_MARKER_SET;
    TEST_ASSERT_EQUAL_INT(0, run_fault("early", DBC_KIND_ENSURE, 42U));

    TEST_ASSERT_EQUAL_UINT32(4U, mock_psoc_log_len);
    assert_log_prefix(4U);

    char const *module = NULL;
    arlo_dbc_kind_t kind = DBC_KIND_ASSERT;
    uint16_t label = 0U;
    TEST_ASSERT_TRUE(arlo_dbc_fault_record_take(&module, &kind, &label));
    TEST_ASSERT_EQUAL_STRING("early", module);
    TEST_ASSERT_EQUAL_INT(DBC_KIND_ENSURE, (int)kind);
    TEST_ASSERT_EQUAL_UINT16(42U, label);

    /* The wrap aborted before __real: the marker itself was not set. */
    TEST_ASSERT_FALSE(fault_marker_take(FAULT_MARKER_HARD_FAULT));
}

/* Every contract kind and label round-trips through the record. */
void test_all_kinds_round_trip(void) {
    struct {
        arlo_dbc_kind_t kind;
        uint16_t label;
    } const cases[] = {{DBC_KIND_ASSERT, 1U},
                       {DBC_KIND_REQUIRE, 10U},
                       {DBC_KIND_ENSURE, 20U},
                       {DBC_KIND_INVARIANT, 30U},
                       {DBC_KIND_UNREACHABLE, 65535U}};
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char const name[] = "kinds";
        TEST_ASSERT_EQUAL_INT(0, run_fault(name, cases[i].kind, cases[i].label));
        char const *module = NULL;
        arlo_dbc_kind_t kind = DBC_KIND_ASSERT;
        uint16_t label = 0U;
        TEST_ASSERT_TRUE(arlo_dbc_fault_record_take(&module, &kind, &label));
        TEST_ASSERT_EQUAL_STRING(name, module);
        TEST_ASSERT_EQUAL_INT((int)cases[i].kind, (int)kind);
        TEST_ASSERT_EQUAL_UINT16(cases[i].label, label);
        (void)fault_marker_take(FAULT_MARKER_HARD_FAULT);
    }
}

/* Take-once on the record channel: a second read reports nothing, so one
 * violation is reported on exactly one boot (same rule as the marker). */
void test_record_take_once(void) {
    TEST_ASSERT_EQUAL_INT(0, run_fault("once", DBC_KIND_INVARIANT, 7U));

    char const *module = NULL;
    arlo_dbc_kind_t kind = DBC_KIND_ASSERT;
    uint16_t label = 0U;
    TEST_ASSERT_TRUE(arlo_dbc_fault_record_take(&module, &kind, &label));
    TEST_ASSERT_FALSE(arlo_dbc_fault_record_take(&module, &kind, &label));
}

/* End-to-end with the existing classification: the handler's marker
 * makes the next boot report §5 code 3 (hard_fault) on a WDT cause —
 * the DbC fault reuses the hard-fault path with no protocol change. */
void test_boot_classification_reuses_hard_fault_code(void) {
    TEST_ASSERT_EQUAL_INT(0, run_fault("cls", DBC_KIND_REQUIRE, 5U));

    const bool marker_hard = fault_marker_take(FAULT_MARKER_HARD_FAULT);
    const bool marker_nvm = fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED);
    TEST_ASSERT_EQUAL_UINT16(ARLO_FAULT_HARD_FAULT,
                             fault_wdt_boot_code(RESET_CAUSE_WDT, marker_hard, marker_nvm));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_full_order_and_effects);
    RUN_TEST(test_relay_opens_before_record_and_marker);
    RUN_TEST(test_record_saved_before_marker);
    RUN_TEST(test_all_kinds_round_trip);
    RUN_TEST(test_record_take_once);
    RUN_TEST(test_boot_classification_reuses_hard_fault_code);
    return (int)UNITY_END();
}
