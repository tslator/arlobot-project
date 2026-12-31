/* dbc_test_handler.h — shared DbC fault handler for host test binaries.
 *
 * Only the sim port provides arlo_dbc_fault (adapters/sim/dbc_sim.c), so a
 * host test that links arlobot_core needs its own handler or the link fails
 * the moment any core module raises a contract. This handler captures the
 * (module, kind, label) triple and longjmps back to a test-controlled arm
 * point — the pattern test_dbc.c uses to exercise the header itself — so a
 * violation never aborts the whole test binary.
 *
 * Policy:
 *  - armed: the triple is captured and control returns to the arm point.
 *    The test then decides whether the fault was expected
 *    (arlo_dbc_test_expect) or must not have happened
 *    (arlo_dbc_test_expect_none); a mismatch or unexpected fault fails the
 *    Unity test with the captured triple in the message.
 *  - unarmed: no arm point exists to resume into, so the handler prints the
 *    triple to stderr and exit(1)s — an unexpected violation fails the
 *    binary clearly instead of passing or hanging.
 */
#ifndef DBC_TEST_HANDLER_H_
#define DBC_TEST_HANDLER_H_

#include <stdint.h>

#include "dbc.h"

/* Capture of the most recent fault since the last reset. */
typedef struct {
    char const *module; /* DBC_MODULE_NAME of the faulting TU; NULL if none */
    int kind;           /* arlo_dbc_kind_t as int; -1 until a fault fires   */
    uint16_t label;
    int fired; /* faults captured since the last reset                      */
} arlo_dbc_test_fault_t;

extern arlo_dbc_test_fault_t arlo_dbc_test_fault;

/* Clear the capture and disarm. Call from setUp(). */
void arlo_dbc_test_reset(void);

/* Arm point: returns 0 on the direct path and 1 when a captured fault
 * longjmps back here. Keep the arm/disarm pair tightly around the statement
 * under test — the jmp_buf is only valid between the two calls. */
int arlo_dbc_test_arm(void);
void arlo_dbc_test_disarm(void);

/* Unity verdicts, called after the arm/disarm pair:
 *  expect_none — fail the current test if any fault fired (triple in the
 *                failure message);
 *  expect      — fail unless exactly one fault fired with this kind and
 *                label (mismatch reports the captured triple). */
void arlo_dbc_test_expect_none(void);
void arlo_dbc_test_expect(int kind, uint16_t label);

#endif /* DBC_TEST_HANDLER_H_ */
