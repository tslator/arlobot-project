/* dbc_test_handler.c — shared DbC fault handler for host test binaries.
 *
 * Implements the port contract from dbc.h with the longjmp discipline
 * test_dbc.c uses for the header suite: a fault is captured into
 * arlo_dbc_test_fault and control returns to the test's arm point when one
 * is armed. When no arm point is active the violation is unexpected by
 * definition, so the handler reports the triple on stderr and exit(1)s —
 * a clear failure rather than a silent pass or a hang.
 *
 * Linked into every host test target that compiles core code (see the
 * arlobot_core-linked targets in firmware/CMakeLists.txt). Never link this
 * into the sim binary (it has dbc_sim.c) or into a TU that defines its own
 * arlo_dbc_fault (test_dbc.c).
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>

#include "dbc_test_handler.h"
#include "unity.h"

arlo_dbc_test_fault_t arlo_dbc_test_fault = {NULL, -1, 0U, 0};

static jmp_buf fault_jmp;
static int fault_armed;

static char const *kind_name(int kind) {
    static char const *const names[] = {"assert", "require", "ensure", "invariant", "unreachable"};
    return ((int)kind >= 0 && (size_t)kind < sizeof(names) / sizeof(names[0])) ? names[kind]
                                                                               : "unknown";
}

DBC_NORETURN void arlo_dbc_fault(char const *module, arlo_dbc_kind_t kind, uint16_t label) {
    arlo_dbc_test_fault.module = module;
    arlo_dbc_test_fault.kind = (int)kind;
    arlo_dbc_test_fault.label = label;
    arlo_dbc_test_fault.fired++;
    if (fault_armed) {
        longjmp(fault_jmp, 1); /* never returns: consistent with _Noreturn */
    }
    fprintf(stderr, "unexpected DbC fault: module=%s kind=%s label=%u\n", module,
            kind_name((int)kind), (unsigned)label);
    exit(1);
}

void arlo_dbc_test_reset(void) {
    fault_armed = 0;
    arlo_dbc_test_fault.module = NULL;
    arlo_dbc_test_fault.kind = -1;
    arlo_dbc_test_fault.label = 0U;
    arlo_dbc_test_fault.fired = 0;
}

int arlo_dbc_test_arm(void) {
    fault_armed = 1;
    return setjmp(fault_jmp);
}

void arlo_dbc_test_disarm(void) {
    fault_armed = 0;
}

void arlo_dbc_test_expect_none(void) {
    if (arlo_dbc_test_fault.fired == 0) {
        return;
    }
    char msg[160];
    snprintf(msg, sizeof(msg), "unexpected DbC fault: module=%s kind=%s label=%u",
             arlo_dbc_test_fault.module ? arlo_dbc_test_fault.module : "(null)",
             kind_name(arlo_dbc_test_fault.kind), (unsigned)arlo_dbc_test_fault.label);
    TEST_FAIL_MESSAGE(msg);
}

void arlo_dbc_test_expect(int kind, uint16_t label) {
    char msg[192];
    if (arlo_dbc_test_fault.fired != 1) {
        snprintf(msg, sizeof(msg), "expected exactly one DbC fault, captured %d",
                 arlo_dbc_test_fault.fired);
        TEST_FAIL_MESSAGE(msg);
    }
    if (arlo_dbc_test_fault.kind != kind || arlo_dbc_test_fault.label != label) {
        snprintf(msg, sizeof(msg),
                 "DbC fault mismatch: expected kind=%s label=%u, captured module=%s kind=%s "
                 "label=%u",
                 kind_name(kind), (unsigned)label,
                 arlo_dbc_test_fault.module ? arlo_dbc_test_fault.module : "(null)",
                 kind_name(arlo_dbc_test_fault.kind), (unsigned)arlo_dbc_test_fault.label);
        TEST_FAIL_MESSAGE(msg);
    }
}
