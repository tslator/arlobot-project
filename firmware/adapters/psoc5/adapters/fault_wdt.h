/* fault_wdt.h — PSoC 5LP watchdog/fault port stub entry point (bead
 * arlobot-6toi).
 *
 * Link-satisfying implementation of the frozen ports/fault.h seam while
 * the hardware WDT is deliberately OFF during the Creator integration
 * sequence (owner decision 2026-12-28: a live watchdog resets the chip
 * mid-single-step and would poison every verification cycle). The real
 * WDT/LVD/.noinit-marker wiring is follow-up bead arlobot-j8og, gated on
 * full core integration; until then this adapter's contract is "never
 * interfere": no hardware is touched, no reset is ever caused, and no
 * fault is ever reported.
 *
 * This header carries only the boot-table entry, matching the other
 * adapters; the port contract itself lives in ports/fault.h.
 */
#ifndef ARLO_PSOC5_FAULT_WDT_H
#define ARLO_PSOC5_FAULT_WDT_H

/* Boot-table row for the fault/watchdog seam (safety §3 order: after the
 * 1 kHz tick, where wdt_enable() would sit in the frozen table). The stub
 * initializes only its own software state and enables NO hardware, so it
 * is safe to call from the boot table and from tests at any point. Call
 * exactly once, from the boot table only. */
void fault_wdt_boot(void);

#endif /* ARLO_PSOC5_FAULT_WDT_H */
