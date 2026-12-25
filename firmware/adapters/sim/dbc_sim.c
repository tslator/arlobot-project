/* dbc_sim.c — sim-port implementation of the DbC fault handler (dbc.h).
 *
 * The sim is a dev/debug tool, so the handler maximizes diagnosability:
 * print the (module, kind, label) triple to stderr and abort() so the
 * core dump / sanitizer report lands exactly at the violation. The
 * firmware port replaces this with the halt-and-watchdog policy that
 * dbc.h documents (no stdio, ISR-safe).
 */
#include <stdio.h>
#include <stdlib.h>

#include "dbc.h"

DBC_NORETURN void arlo_dbc_fault(char const *module, arlo_dbc_kind_t kind, uint16_t label) {
    static char const *const kind_names[] = {"assert", "require", "ensure", "invariant",
                                             "unreachable"};
    char const *kind_name =
        ((int)kind >= 0 && (size_t)kind < sizeof(kind_names) / sizeof(kind_names[0]))
            ? kind_names[kind]
            : "unknown";
    fprintf(stderr, "DBC fault: module=%s kind=%s label=%u\n", module, kind_name, (unsigned)label);
    abort();
}
