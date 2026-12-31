/* test_dbc_host.c — Unity suite for the shared host-test DbC handler
 * (dbc_test_handler.c).
 *
 * Proves the two acceptance properties of the shared handler:
 *  - a violation raised through a DBC macro is captured with its
 *    (module, kind, label) triple and control returns to the test's arm
 *    point (the binary keeps running);
 *  - an unexpected violation fails the test instead of passing or hanging.
 *
 * The failure paths cannot be shown inside the parent suite (a failing
 * Unity case would fail this very binary), so each runs in a forked child
 * that redirects its output to /dev/null; the parent asserts the child
 * exited nonzero. The unarmed path triggers arlo_dbc_fault directly,
 * mirroring how test_dbc.c exercises the handler contract.
 */
#define _POSIX_C_SOURCE 200809L /* fork, waitpid, _exit */

#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "dbc.h"
#include "dbc_test_handler.h"
#include "unity.h"

DBC_MODULE_NAME("test_dbc_host")

void setUp(void) {
    arlo_dbc_test_reset();
}

void tearDown(void) {}

/* ---- capture + return-to-arm (in-process) ---------------------------------- */

static void test_no_fault_leaves_capture_clean(void) {
    if (arlo_dbc_test_arm() == 0) {
        DBC_ASSERT(1U, 1 == 1);
        DBC_REQUIRE(2U, 2 + 2 == 4);
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none();
    TEST_ASSERT_EQUAL_INT(0, arlo_dbc_test_fault.fired);
}

static void test_fault_is_captured_and_returns_control(void) {
    int reached_after = 0;
    if (arlo_dbc_test_arm() == 0) {
        DBC_REQUIRE(101U, 1 == 0);
        reached_after = 1; /* must not run: the handler longjmps back */
    }
    arlo_dbc_test_disarm();
    TEST_ASSERT_EQUAL_INT(0, reached_after);
    TEST_ASSERT_EQUAL_INT(1, arlo_dbc_test_fault.fired);
    TEST_ASSERT_EQUAL_STRING("test_dbc_host", arlo_dbc_test_fault.module);
    TEST_ASSERT_EQUAL_INT((int)DBC_KIND_REQUIRE, arlo_dbc_test_fault.kind);
    TEST_ASSERT_EQUAL_INT(101, (int)arlo_dbc_test_fault.label);
    arlo_dbc_test_expect((int)DBC_KIND_REQUIRE, 101U);
}

/* ---- failure paths (each in a forked child that must exit nonzero) ---------- */

/* Silence the child's reports so the parent's log stays readable. */
static void child_quiet(void) {
    (void)freopen("/dev/null", "w", stdout);
    (void)freopen("/dev/null", "w", stderr);
}

/* Run fn in a child and return its exit status (-1 if it did not exit).
 * The child runners return their intended exit code (the Unity suites
 * return UNITY_END()'s failure count, per the repo exit-code convention). */
static int child_exit_status(int (*fn)(void)) {
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        child_quiet();
        _exit(fn());
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* Child case: a fault fires while armed but the test did not expect one,
 * so expect_none must fail the Unity case (UNITY_END returns 1). */
static void case_unexpected_armed_fault(void) {
    if (arlo_dbc_test_arm() == 0) {
        DBC_ASSERT(201U, 1 == 0);
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none(); /* must fail: a fault fired */
}

static int child_unexpected_armed_fault(void) {
    UNITY_BEGIN();
    UnityDefaultTestRun(case_unexpected_armed_fault, "case_unexpected_armed_fault", __LINE__);
    return (int)UNITY_END();
}

static void test_unexpected_armed_fault_fails_the_test(void) {
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, child_exit_status(child_unexpected_armed_fault),
                                  "unexpected armed fault must fail");
}

/* Child case: a fault fires with a different label than the test expects,
 * so the expect() verdict must fail with the captured triple. */
static void case_mismatched_fault(void) {
    if (arlo_dbc_test_arm() == 0) {
        DBC_ASSERT(301U, 1 == 0);
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect((int)DBC_KIND_ASSERT, 999U); /* wrong label: must fail */
}

static int child_mismatched_fault(void) {
    UNITY_BEGIN();
    UnityDefaultTestRun(case_mismatched_fault, "case_mismatched_fault", __LINE__);
    return (int)UNITY_END();
}

static void test_mismatched_fault_fails_the_test(void) {
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, child_exit_status(child_mismatched_fault),
                                  "mismatched fault must fail");
}

/* A fault with no arm point active: the handler cannot resume, so it must
 * report on stderr and exit(1) — never return, never hang. */
static int child_unarmed_fault(void) {
    arlo_dbc_test_reset();
    arlo_dbc_fault("test_dbc_host_child", DBC_KIND_INVARIANT, 999U);
    _exit(0); /* unreachable: the handler exits(1) */
}

static void test_unarmed_fault_exits_nonzero(void) {
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, child_exit_status(child_unarmed_fault),
                                  "unarmed fault must exit(1)");
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_no_fault_leaves_capture_clean);
    RUN_CASE(test_fault_is_captured_and_returns_control);
    RUN_CASE(test_unexpected_armed_fault_fails_the_test);
    RUN_CASE(test_mismatched_fault_fails_the_test);
    RUN_CASE(test_unarmed_fault_exits_nonzero);
    return (int)UNITY_END();
}
