/* fault_wdt.c — PSoC 5LP watchdog / reset-cause / fault-marker port (bead
 * arlobot-j8og, replacing the arlobot-6toi stub).
 *
 * Implements ports/fault.h on the real hardware per the frozen safety §2
 * config, with two documented deltas from the spec text (owner accepted
 * 2026-12-28, see also docs/runbooks/psoc5-core-integration.md):
 *
 * 1. Interval: the PSoC 5LP WDT offers only four fixed windows — 4–6,
 *    32–48, 256–384, 2048–3072 ms (CyLib.h CYWDT_*_TICKS). The frozen
 *    200 ms is not realizable; CYWDT_128_TICKS (256–384 ms) is the
 *    closest above spec and still bounds the NVRAM row-write gap budget
 *    (≤ 20 ms per row, nvram §4).
 * 2. DLVI latch: the spec says "interrupt, not reset". The droop/LVD
 *    interrupt is hard-wired to vector 0 (AN54460 Table 1), which PSoC
 *    Creator already assigns to Left_QuadDec_isr, so this slice POLLS
 *    the sticky status bit instead: CyVdStickyStatus(CY_VD_LVID) reads
 *    and clears the same latch the ISR would, and the bit persists
 *    until read, so no event is missed between polls. Follow-up bead
 *    arlobot-437s restores the literal interrupt wiring by moving the
 *    QuadDec ISR off vector 0. Side effect while polling: a droop event
 *    pends vector 0, so the QuadDec ISR runs one extra (harmless — it
 *    re-reads the hardware counter) time per event.
 *
 * Hard-fault path (safety §2): fault_wdt_boot() installs
 * arlo_fault_handler into RAM vector slots 2/3 (NMI/HardFault); it sets
 * the .noinit marker and spins unfed so the WDT resets the device and
 * the next boot reports §5 code 3. Boot-code priority is marker-first
 * (fault_wdt_boot_code) because that pattern always co-produces a WDT
 * reset and the marker.
 *
 * Reboot entry (fault_wdt_reboot): the superloop's RESET / NVM_ERASE act
 * is a physical CySoftwareReset, not a software re-init — peripherals
 * reset and the USB link severs with them; an erase-failure code rides
 * the .noinit marker across, and the software cause classifies to a
 * clean boot (safety-v0 §5 RESET-only latch clear).
 *
 * Debug safety (owner requirement): the WDT cannot be disabled or
 * reconfigured once CyWdtStart has run, so a live WDT would reset the
 * chip mid-single-step. fault_wdt_boot() therefore reads the ARM DHCSR
 * C_DEBUGEN bit and skips CyWdtStart entirely when a debugger has
 * enabled debug. Standalone runs always get the WDT. The skip is
 * visible to the debugger as `arlo_wdt_enabled` (1 = armed).
 *
 * Reset-cause note: RESC bits (CyResetStatus, latched by the Creator
 * startup code before main) are the ONLY reset provenance that survives
 * a reset; the RESET_SR0 sticky bits are cleared by voltage resets.
 * CY_RESET_HVIA (overvoltage) maps to RESET_CAUSE_BROWNOUT here — the
 * port enum has no separate supply-anomaly value and the core treats
 * both identically (no v0 fault code; §5 taxonomy has none).
 */
#include <stdbool.h>
#include <stdint.h>

#include "project.h"

#include "fault.h"
#include "safety.h"

#include "fault_wdt.h"

/* Frozen safety §2 choices, expressed in the hardware's vocabulary:
 * CYWDT_128_TICKS = 256–384 ms window (delta 1 above); DLVI threshold
 * 0101b ≈ 2.95 V, interrupt mode (reset argument 0). */
#define ARLO_WDT_INTERVAL CYWDT_128_TICKS
#define ARLO_DLVI_THRESHOLD 5u

/* ARM Cortex-M3 Debug Halting Control and Status Register. C_DEBUGEN is
 * set only while a debugger has the debug interface enabled, so a plain
 * standalone boot reads 0 and arms the WDT. */
#define ARLO_DHCSR (*(volatile uint32_t *)0xE000EDF0u)
#define ARLO_DHCSR_C_DEBUGEN 0x00000001u

/* RAM vector table defined by the generated Cm3Start.c; the NVIC is
 * pointed at it before main() (Cm3Start.c:483), so overwriting entries
 * here is how user code claims exception slots the ROM table hard-codes
 * to IntDefaultHandler (generated files must not be edited). */
extern cyisraddress CyRamVectors[];

/* .noinit marker channel (safety §2): two words survive every warm
 * reset because the startup code never touches .noinit (cm3gcc.ld
 * NOLOAD section); a power-off leaves them random, and the magic word
 * rejects random content. Never cleared by fault_wdt_boot(). */
#define ARLO_MARKER_MAGIC 0xA7B5C3D1u
static CY_NOINIT uint32_t arlo_marker_magic;
static CY_NOINIT uint32_t arlo_marker_bits;

/* Reset cause decoded once at boot (ports/fault.h: stable for the run). */
static reset_cause_t arlo_reset_cause = RESET_CAUSE_UNKNOWN;

/* 1 = WDT armed this boot; live-watch in the debugger to confirm the
 * debug-skip path on a debug probe session. */
volatile uint8_t arlo_wdt_enabled;

void fault_wdt_feed(void) {
    /* Reload the WDT counter. Harmless when the WDT was skipped for a
     * debugger session: writing the feed bit to a disabled WDT does
     * nothing. */
    CyWdtClear();
}

reset_cause_t fault_reset_cause(void) {
    return arlo_reset_cause;
}

void fault_marker_set(fault_marker_t marker) {
    const uint32_t bit = 1u << (uint32_t)marker;
    if (arlo_marker_magic != ARLO_MARKER_MAGIC) {
        /* First set since power-on (or RAM was random): start the
         * channel fresh so unrelated .noinit garbage cannot masquerade
         * as a marker. */
        arlo_marker_bits = 0u;
        arlo_marker_magic = ARLO_MARKER_MAGIC;
    }
    arlo_marker_bits |= bit;
}

bool fault_marker_take(fault_marker_t marker) {
    const uint32_t bit = 1u << (uint32_t)marker;
    if (arlo_marker_magic != ARLO_MARKER_MAGIC) {
        return false; /* no valid channel: no marker */
    }
    const bool was_set = (arlo_marker_bits & bit) != 0u;
    arlo_marker_bits &= ~bit; /* take-once semantics per port */
    return was_set;
}

bool fault_lvd_event(void) {
    /* Polling twin of the frozen DLVI interrupt latch (delta 2 above):
     * reads AND clears the sticky bit, so exactly one true per event. */
    return CyVdStickyStatus(CY_VD_LVID) != 0u;
}

/* Safety §2 hard-fault pattern: record the marker, then spin without
 * feeding — the armed WDT resets the chip and the next boot reports
 * fw_fault(hard_fault) (§5 code 3). Installed by fault_wdt_boot() into
 * RAM vector slots 2 (NMI) and 3 (HardFault), which the ROM table
 * otherwise pins to the spin-only IntDefaultHandler. fault_marker_set is
 * ISR-safe per ports/fault.h (one write to pre-assigned .noinit RAM).
 * Debugger caveat: when the WDT was debug-skipped this spin never ends;
 * the debugger simply halts in the handler with the marker set. */
CY_ISR(arlo_fault_handler) {
    fault_marker_set(FAULT_MARKER_HARD_FAULT);
    for (;;) {
        /* Spin without feeding: the WDT window (256–384 ms) expires
         * and resets the device. */
    }
}

uint16_t fault_wdt_boot_code(reset_cause_t cause, bool marker_hard, bool marker_nvm) {
    /* Marker-first priority per safety §2/§5: the §2 hard-fault pattern
     * (write marker → spin unfed → WDT reset) always produces a WDT
     * reset AND the marker together, so the marker must own the code —
     * otherwise every hard fault is misreported as a bare wdt_reset.
     * §5: code 3's trigger is unconditionally "marker present at boot";
     * code 2 is the fallback for a WDT boot with no marker. The code-6
     * erase-failure path reboots by software (§4 C21), so it never
     * co-occurs with a WDT cause, but marker-first is consistent. */
    if (marker_hard) {
        return ARLO_FAULT_HARD_FAULT;
    }
    if (marker_nvm) {
        return ARLO_FAULT_NVM_ERASE_FAILED;
    }
    if (cause == RESET_CAUSE_WDT) {
        return ARLO_FAULT_WDT_RESET;
    }
    return 0u;
}

reset_cause_t fault_wdt_decode_reset_cause(uint8_t raw) {
    /* RESC bit map from CyLib.h (CY_RESET_*). Order matters: a WDT reset
     * can coexist with supply bits if the droop caused the stall, and
     * WDT is the cause the core must latch (safety §5 code 2). */
    if ((raw & CY_RESET_WD) != 0u) {
        return RESET_CAUSE_WDT;
    }
    if ((raw & (CY_RESET_LVID | CY_RESET_LVIA | CY_RESET_HVIA)) != 0u) {
        return RESET_CAUSE_BROWNOUT;
    }
    if ((raw & CY_RESET_SW) != 0u) {
        return RESET_CAUSE_SOFTWARE;
    }
    if ((raw & (CY_RESET_GPIO0 | CY_RESET_GPIO1)) != 0u) {
        return RESET_CAUSE_EXTERNAL;
    }
    if (raw == 0u) {
        return RESET_CAUSE_POR;
    }
    return RESET_CAUSE_UNKNOWN;
}

void fault_wdt_boot(void) {
    /* 1. Reset cause: CyResetStatus was latched from RESC by the
     * Creator startup code before main(); reading it here is just a RAM
     * read. */
    arlo_reset_cause = fault_wdt_decode_reset_cause(CyResetStatus);

    /* 2. Marker channel: deliberately NOT touched — a warm reset must
     * carry the marker through. Invalid magic already reads as "no
     * marker" (see set/take). */

    /* 2b. Exception vectors: claim NMI (slot 2) and HardFault (slot 3)
     * for arlo_fault_handler (safety §2 hard-fault pattern). Installed
     * before the WDT is armed so a fault immediately after arming is
     * still marked, and unconditionally — the handler is harmless under
     * a debugger (see its caveat above). */
    CyRamVectors[2] = arlo_fault_handler;
    CyRamVectors[3] = arlo_fault_handler;

    /* 3. DLVI: interrupt-mode (reset=0) digital LVI at ≈2.95 V, per the
     * frozen §2 config. The call also clears any stale sticky bit so a
     * droop that caused THIS reset is not double-reported. */
    CyVdLvDigitEnable(0u, ARLO_DLVI_THRESHOLD);

    /* 4. WDT, debug-skipped. CyWdtStart is one-way (no disable/reload
     * short of a reset), so the debugger check must happen before it.
     * The WDT counts from the ILO 1 kHz, which the TRM says is on by
     * default; CyILO_Start1K() makes the dependency explicit and is
     * idempotent. */
    if ((ARLO_DHCSR & ARLO_DHCSR_C_DEBUGEN) == 0u) {
        CyILO_Start1K();
        CyWdtStart(ARLO_WDT_INTERVAL, CYWDT_LPMODE_NOCHANGE);
        arlo_wdt_enabled = 1u;
    } else {
        arlo_wdt_enabled = 0u;
    }
}

void fault_wdt_reboot(uint16_t boot_code) {
    /* The erase-failure taxonomy must survive the reset: the .noinit
     * marker channel is the only carrier across a warm reset, and the
     * marker-first boot classification turns it back into code 6 on the
     * next boot (safety-v0 §4 C21, §5). A clean RESET-command boot
     * (code 0) deliberately writes nothing: the CY_RESET_SW cause then
     * classifies to 0 and the §5 RESET-only latch clear runs. */
    if (boot_code == ARLO_FAULT_NVM_ERASE_FAILED) {
        fault_marker_set(FAULT_MARKER_NVM_ERASE_FAILED);
    }
    CySoftwareReset();
    /* Unreachable on device: CySoftwareReset never returns. If the reset
     * somehow failed to fire, stop here without feeding — an armed WDT
     * takes the same boot path shortly, with the marker (if any) still
     * set; with the debug-skipped WDT the debugger simply halts here. */
    for (;;) {
        /* spin without feeding: see comment above */
    }
}

/* [] END OF FILE */
