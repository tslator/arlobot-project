/* test_dbc.c — Unity suite for the core design-by-contract header (dbc.h).
 *
 * The suite defines the port-side fault handler itself: it records the
 * (module, kind, label) triple and longjmps back to the test, which is
 * how a _Noreturn handler is exercised without killing the test binary.
 *
 * Case classes:
 *  - success path: a true predicate never calls the handler;
 *  - each macro class reports its own kind with the author's label and
 *    the TU module name (assert / require / ensure / invariant /
 *    unreachable);
 *  - the checked expression is evaluated exactly once on the enabled
 *    path and short-circuits (no double side effects);
 *  - a false predicate always faults, including inside a switch default.
 *
 * The DBC_DISABLE companion suite lives in test_dbc_disabled.c (separate
 * CMake target compiled with -DDBC_DISABLE).
 */
#include <setjmp.h>
#include <stdint.h>

#include "dbc.h"
#include "unity.h"

DBC_MODULE_NAME("test_dbc")

/* ---- fault handler under test --------------------------------------------- */

static jmp_buf fault_jmp;
static char const *fault_module;
static int fault_kind;
static uint16_t fault_label;
static int fault_count;

DBC_NORETURN void arlo_dbc_fault(char const *module, arlo_dbc_kind_t kind, uint16_t label) {
    fault_module = module;
    fault_kind = (int)kind;
    fault_label = label;
    fault_count++;
    longjmp(fault_jmp, 1); /* never returns: consistent with _Noreturn */
}

void setUp(void) {
    fault_module = NULL;
    fault_kind = -1;
    fault_label = 0U;
    fault_count = 0;
}

void tearDown(void) {}

/* Run stmt_; if it faults, capture lands in the fault_* globals; if it
 * does not, fault_count stays 0 and the assertions below fail. */
#define EXPECT_FAULT(stmt_, exp_kind_, exp_label_)                                                 \
    do {                                                                                           \
        if (setjmp(fault_jmp) == 0) {                                                              \
            stmt_;                                                                                 \
        }                                                                                          \
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, fault_count, "handler called once");                      \
        TEST_ASSERT_EQUAL_STRING_MESSAGE("test_dbc", fault_module, "module name");                 \
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)(exp_kind_), fault_kind, "kind");                       \
        TEST_ASSERT_EQUAL_INT_MESSAGE((exp_label_), fault_label, "label");                         \
    } while (0)

/* ---- success path ---------------------------------------------------------- */

static void test_true_predicate_no_fault(void) {
    int reached = 0;
    DBC_ASSERT(1U, 1 == 1);
    DBC_REQUIRE(2U, 2 + 2 == 4);
    DBC_ENSURE(3U, 3 == 3);
    DBC_INVARIANT(4U, 4 == 4);
    reached = 1;
    TEST_ASSERT_EQUAL_INT(1, reached);
    TEST_ASSERT_EQUAL_INT(0, fault_count);
}

/* ---- one case per contract class ------------------------------------------- */

static void test_assert_failure_reports_kind_and_label(void) {
    EXPECT_FAULT(DBC_ASSERT(11U, 1 == 0), DBC_KIND_ASSERT, 11U);
}

static void test_require_failure_reports_kind(void) {
    EXPECT_FAULT(DBC_REQUIRE(12U, 1 == 0), DBC_KIND_REQUIRE, 12U);
}

static void test_ensure_failure_reports_kind(void) {
    EXPECT_FAULT(DBC_ENSURE(13U, 1 == 0), DBC_KIND_ENSURE, 13U);
}

static void test_invariant_failure_reports_kind(void) {
    EXPECT_FAULT(DBC_INVARIANT(14U, 1 == 0), DBC_KIND_INVARIANT, 14U);
}

static void test_unreachable_reports_kind(void) {
    /* The forbidden-path form: a switch default that must never run. */
    EXPECT_FAULT(DBC_UNREACHABLE(15U), DBC_KIND_UNREACHABLE, 15U);
}

/* ---- expression evaluation semantics --------------------------------------- */

static int eval_count;

static int counted_true(void) {
    eval_count++;
    return 1;
}

static int counted_false(void) {
    eval_count++;
    return 0;
}

static void test_expression_evaluated_exactly_once(void) {
    eval_count = 0;
    DBC_ASSERT(21U, counted_true() == 1);
    TEST_ASSERT_EQUAL_INT(1, eval_count);

    eval_count = 0;
    if (setjmp(fault_jmp) == 0) {
        DBC_REQUIRE(22U, counted_false() == 1);
    }
    TEST_ASSERT_EQUAL_INT(1, eval_count);
    TEST_ASSERT_EQUAL_INT(1, fault_count);
}

static void test_allege_enabled_behaves_like_assert(void) {
    eval_count = 0;
    DBC_ALLEGE(23U, counted_true() == 1);
    TEST_ASSERT_EQUAL_INT(1, eval_count);
    TEST_ASSERT_EQUAL_INT(0, fault_count);

    eval_count = 0;
    if (setjmp(fault_jmp) == 0) {
        DBC_ALLEGE(24U, counted_false() == 1);
    }
    TEST_ASSERT_EQUAL_INT(1, eval_count);
    TEST_ASSERT_EQUAL_INT(1, fault_count);
    TEST_ASSERT_EQUAL_INT((int)DBC_KIND_ASSERT, fault_kind);
}

/* ---- compile-time contract -------------------------------------------------- */

DBC_STATIC_ASSERT(sizeof(uint16_t) == 2U, "label domain is uint16_t");
DBC_STATIC_ASSERT(DBC_KIND_UNREACHABLE == 4, "kind enum is stable");

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_true_predicate_no_fault);
    RUN_CASE(test_assert_failure_reports_kind_and_label);
    RUN_CASE(test_require_failure_reports_kind);
    RUN_CASE(test_ensure_failure_reports_kind);
    RUN_CASE(test_invariant_failure_reports_kind);
    RUN_CASE(test_unreachable_reports_kind);
    RUN_CASE(test_expression_evaluated_exactly_once);
    RUN_CASE(test_allege_enabled_behaves_like_assert);
    return (int)UNITY_END();
}
