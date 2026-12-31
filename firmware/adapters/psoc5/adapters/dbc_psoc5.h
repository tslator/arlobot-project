/* dbc_psoc5.h — PSoC 5LP DbC fault handler port (bead arlobot-5ud7.2).
 * Real implementation of the core/dbc.h handler contract on the target
 * (policy and safety argument in docs/adr/0045-psoc5-dbc-fault-policy.md):
 * mask interrupts, open the HB-25 power relay directly, persist the
 * (module, kind, label) triple in a .noinit record channel, set the
 * shared hard-fault marker, then spin unfed for the WDT. This header
 * carries only the boot-time reader for the persisted record; the
 * handler itself is declared by core/dbc.h.
 */
#ifndef ARLO_PSOC5_DBC_PSOC5_H
#define ARLO_PSOC5_DBC_PSOC5_H

#include <stdbool.h>
#include <stdint.h>

#include "dbc.h"

/* Boot-time read of the last DbC violation triple (safety §5 code 3
 * triage detail: the hard-fault marker says "a fault reset happened",
 * this record says which contract broke). Take-once like
 * fault_marker_take: a valid record is consumed by the read so one
 * violation is reported on exactly one boot, and a power-off clears the
 * channel naturally. Returns true and fills every out-param on a valid
 * record; returns false and leaves the out-params untouched otherwise
 * (no record, or RAM content rejected by the magic guard). The module
 * pointer points into firmware flash (the DBC_MODULE_NAME string of the
 * faulting TU) and stays valid for the same firmware image. */
bool arlo_dbc_fault_record_take(char const **module, arlo_dbc_kind_t *kind, uint16_t *label);

#endif /* ARLO_PSOC5_DBC_PSOC5_H */
