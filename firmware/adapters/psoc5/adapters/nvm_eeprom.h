/* nvm_eeprom.h — PSoC 5LP NVRAM adapter entry points (bead arlobot-v1o.2.3.1).
 *
 * The adapter binds the frozen ports/nvm.h seam (nvm_read / nvm_write_rows /
 * nvm_erase_rows) to the on-die 2 KB emulated-EEPROM block through the raw
 * CySpc and CyFlash row APIs; the port calls are declared in ports/nvm.h and
 * defined in nvm_eeprom.c. This header carries the boot-table entry so
 * psoc_main.c (the composition root) can sequence init without pulling in
 * the generated SPC/Flash APIs itself.
 *
 * Watchdog feeding (arlobot-kalu.1, ADR-0031 addendum): the adapter never
 * feeds the watchdog itself. The owner of the row loop owns the feed — for
 * all core-driven operations that is core/nvmcore.c via the composition's
 * feed binding (default composition: nvm_wdt_feed in ports/nvm.h, defined
 * in nvm_eeprom.c, forwarding straight to the fault-seam WDT reload). A
 * direct multi-row ports/nvm.h call outside the core is unfed and the
 * caller's responsibility; prefer single-row calls through nvmcore.
 * Normative design: docs/design/psoc5-adapter-mapping.md §9.5.
 */
#ifndef ARLO_PSOC5_NVM_EEPROM_H
#define ARLO_PSOC5_NVM_EEPROM_H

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

#endif /* ARLO_PSOC5_NVM_EEPROM_H */
