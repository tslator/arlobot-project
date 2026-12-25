/* test_dbc_disabled.c — companion to test_dbc.c: the same header compiled
 * with -DDBC_DISABLE (separate CMake target).
 *
 * This TU deliberately does NOT define arlo_dbc_fault: if any "inactive"
 * macro still referenced the handler, the link would fail — that is the
 * compile-time half of the gate. The runtime half checks:
 *  - ASSERT/REQUIRE/ENSURE/INVARIANT/UNREACHABLE evaluate nothing;
 *  - ALLEGE still evaluates its expression (its documented exception);
 *  - DBC_STATIC_ASSERT stays active (zero runtime cost, always on).
 */
#include <stdint.h>

#include "dbc.h"
#include "unity.h"

DBC_MODULE_NAME("test_dbc_disabled")

static int eval_count;

static int counted_true(void) {
    eval_count++;
    return 1;
}

void setUp(void) {
    eval_count = 0;
}

void tearDown(void) {}

static void test_contracts_compile_out(void) {
    int reached = 0;
    DBC_ASSERT(1U, counted_true() == 1);
    DBC_REQUIRE(2U, counted_true() == 1);
    DBC_ENSURE(3U, counted_true() == 1);
    DBC_INVARIANT(4U, counted_true() == 1);
    DBC_UNREACHABLE(5U);
    reached = 1;
    TEST_ASSERT_EQUAL_INT(1, reached);
    TEST_ASSERT_EQUAL_INT(0, eval_count); /* nothing was evaluated */
}

static void test_allege_still_evaluates(void) {
    DBC_ALLEGE(6U, counted_true() == 1);
    TEST_ASSERT_EQUAL_INT(1, eval_count);
}

DBC_STATIC_ASSERT(sizeof(uint16_t) == 2U, "static assert active when disabled");

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    UNITY_BEGIN();
    RUN_CASE(test_contracts_compile_out);
    RUN_CASE(test_allege_still_evaluates);
    return (int)UNITY_END();
}
