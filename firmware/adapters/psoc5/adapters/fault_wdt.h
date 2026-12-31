/* fault_wdt.h — PSoC 5LP watchdog/fault port boot entry (beads
 * arlobot-6toi stub, real wiring arlobot-j8og).
 *
 * Real implementation of the frozen ports/fault.h seam: WDT armed at the
 * closest realizable window (CYWDT_128_TICKS, 256–384 ms — the four
 * fixed PSoC 5LP intervals make the spec's 200 ms unrealizable), DLVI
 * interrupt-mode latch polled from fault_lvd_event(), RESC reset-cause
 * decode, and the .noinit marker channel. Debug safety: fault_wdt_boot()
 * skips CyWdtStart while a debugger has DHCSR.C_DEBUGEN set, because an
 * enabled WDT cannot be disabled again and would reset the chip
 * mid-single-step (owner decision 2026-12-28). See fault_wdt.c for the
 * full delta list and bead arlobot-437s for the DLVI ISR follow-up.
 *
 * This header carries the boot-table entry and the reboot entry, matching
 * the other adapters; the port contract itself lives in ports/fault.h.
 */
#ifndef ARLO_PSOC5_FAULT_WDT_H
#define ARLO_PSOC5_FAULT_WDT_H

#include <stdbool.h>
#include <stdint.h>

#include "fault.h"

/* Boot-table row for the fault/watchdog seam (safety §3 order: after the
 * 1 kHz tick, where wdt_enable() would sit in the frozen table). Decodes
 * the reset cause, installs the HardFault/NMI handler, configures the
 * DLVI, and conditionally arms the WDT. Call exactly once, from the boot
 * table only — arming the WDT is irreversible until the next reset. */
void fault_wdt_boot(void);

/* Boot-cause classification (safety §2/§5), pure so the host test can
 * pin the priority: marker-first — hard-fault marker → code 3, else
 * nvm-erase marker → code 6, else WDT reset cause → code 2, else 0 (no
 * latched fault). The §2 hard-fault pattern always produces a WDT reset
 * AND the marker together, so the marker must own the code. */
uint16_t fault_wdt_boot_code(reset_cause_t cause, bool marker_hard, bool marker_nvm);

/* RESC bit decode (CyResetStatus latch → reset_cause_t). Exposed for the
 * host regression test only — the device path calls it from
 * fault_wdt_boot(); nothing else should. */
reset_cause_t fault_wdt_decode_reset_cause(uint8_t raw);

/* Physical-reset entry for a reboot request the superloop took from the
 * core (protocol §4 RESET / NVM_ERASE): the core has already committed
 * the ACK and drained TX (C21) before arlo_app_step() reported it. A
 * boot code of ARLO_FAULT_NVM_ERASE_FAILED first writes the .noinit
 * erase marker — the only carrier across a warm reset, so the next
 * boot's marker-first classification re-presents code 6 (safety-v0 §4
 * C21, §5). Any other code writes nothing: CySoftwareReset() then latches
 * CY_RESET_SW, which decodes to RESET_CAUSE_SOFTWARE and classifies to
 * boot code 0 — the §5 RESET-only latch clear — and the natural boot
 * sequence runs with every peripheral reset and the USB link severed
 * (a newcomer must HELLO again). Never returns. */
void fault_wdt_reboot(uint16_t boot_code);

/* 1 when the WDT was armed this boot, 0 when the debugger-attached check
 * skipped it. Debugger live-watch aid (bench verification); firmware
 * never reads it. */
extern volatile unsigned char arlo_wdt_enabled;

#endif /* ARLO_PSOC5_FAULT_WDT_H */
