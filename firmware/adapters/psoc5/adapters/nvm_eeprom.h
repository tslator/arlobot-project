/* nvm_eeprom.h — PSoC 5LP NVRAM adapter entry points (bead arlobot-v1o.2.3.1).
 *
 * The adapter binds the frozen ports/nvm.h seam (nvm_read / nvm_write_rows /
 * nvm_erase_rows) to the on-die 2 KB emulated-EEPROM block through the raw
 * CySpc and CyFlash row APIs; the port calls are declared in ports/nvm.h and
 * defined in nvm_eeprom.c. This header carries the boot-table entry and the
 * optional inter-row feed hook so psoc_main.c (the composition root) can
 * sequence init without pulling in the generated SPC/Flash APIs itself.
 * Normative design: docs/design/psoc5-adapter-mapping.md §9.5.
 */
#ifndef ARLO_PSOC5_NVM_EEPROM_H
#define ARLO_PSOC5_NVM_EEPROM_H

#include <stdbool.h>

/* Bring-up for the EEPROM block (safety §3 boot table, position: after WDT
 * enable, before arlo_nvm_boot — boot reads the medium, and any erase/commit
 * loop needs the watchdog already live; mapping §9.5.3). Order: CySetTemp()
 * (fills the dieTemperature[2] the row write/erase commands require), then
 * CyEEPROM_Start() (powers the block; memory-mapped reads are unavailable
 * before this, and the 5 µs settle before the first write is trivially met
 * because init runs in the boot table long before any commit). Call exactly
 * once, from the boot table only — wiring the boot row itself is psoc_main.c
 * work under the F2 epic, not this header's contract. */
void nvm_eeprom_init(void);

/* Optional inter-row watchdog feed (mapping §9.5.4 belt-and-braces): invoked
 * between successfully completed rows of nvm_write_rows/nvm_erase_rows,
 * never inside a row busy-wait. This is DISTINCT from the core-owned
 * arlo_nvm_ops_t.feed path (ADR-0031): when the loops are driven through
 * core/nvmcore.c with an injected ops table the core already feeds after
 * each completed row and this hook is redundant (double-feeding is
 * harmless — a WDT reload is idempotent). With the DEFAULT composition
 * (ops == NULL) the core's own feed binding — nvm_wdt_feed, ports/nvm.h,
 * defined in nvm_eeprom.c — routes through this same seam, so binding it
 * in the composition root covers both the core loops and direct ports/nvm.h
 * global use outside the core. Pass NULL to disable (the default after
 * reset). */
typedef void (*nvm_eeprom_feed_fn)(void);

void nvm_eeprom_set_feed(nvm_eeprom_feed_fn feed);

#endif /* ARLO_PSOC5_NVM_EEPROM_H */
