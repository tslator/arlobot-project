/* ports/fault.h — watchdog / reset-cause / fault-marker port interface
 * (repo-plan §3.1: "wdt feed, reset-cause query, hard-fault marker";
 * mcu-firmware §4.1: "WDT feed, reset-cause query, `.noinit` hard-fault
 * marker").
 *
 * Header-only port (ports/nvm.h precedent). The port carries no watchdog
 * *logic* (mcu-firmware §4.1 design rule): the frozen policy — feed once per
 * superloop gated on control-task liveness, and only the NVRAM commit /
 * NVM_ERASE loops additionally feed between rows (safety §2) — lives above
 * the seam (adapter main / core). This seam exposes the primitives:
 *   - Linux sim: watchdog monitor thread with the same gating rule
 *     (adapters/sim/wdt.c; safety §2 sim twin)
 *   - PSoC 5LP: WDT (reset mode, 200 ms), RESC reset-cause bits, DLVI
 *     interrupt latch, .noinit marker word
 *     (adapters/psoc5/adapters/fault_hw.c, F2; safety §2 frozen config)
 */
#ifndef ARLO_PORTS_FAULT_H
#define ARLO_PORTS_FAULT_H

#include <stdbool.h>

/* Classification of the reset that started the current boot (safety §2
 * boot-time reset-cause detection). The adapter maps its hardware
 * reset-status register once at boot; the value is stable for the whole run.
 * RESET_CAUSE_UNKNOWN means the hardware could not distinguish the cause —
 * callers must treat it as "not WDT, not proven clean". */
typedef enum {
    RESET_CAUSE_UNKNOWN = 0,
    RESET_CAUSE_POR,      /* power-on reset (first power-up) */
    RESET_CAUSE_BROWNOUT, /* supply dropped below the reset threshold */
    RESET_CAUSE_WDT,      /* watchdog timeout reset — latches
                             fw_fault(wdt_reset), safety §2/§5 code 2 */
    RESET_CAUSE_SOFTWARE, /* firmware-requested reset (e.g. RESET command) */
    RESET_CAUSE_EXTERNAL  /* reset pin / debugger-driven reset */
} reset_cause_t;

/* Persistent fault markers sharing one `.noinit` RAM channel that survives
 * warm reset but is cleared by power-off (safety §2 hard-fault handler,
 * §4 C21 post-ACK erase-failure contract — "same channel as the hard-fault
 * marker"). Boot classification turns a present marker into the matching
 * latched fw_fault code (safety §5: code 3 hard_fault, code 6
 * nvm_erase_failed). */
typedef enum {
    FAULT_MARKER_HARD_FAULT = 0,      /* safety §5 code 3 */
    FAULT_MARKER_NVM_ERASE_FAILED = 1 /* safety §5 code 6 (§4 C21) */
} fault_marker_t;

/* Reload the hardware watchdog window (200 ms on PSoC, safety §2).
 * Nonblocking. Calling this at all is already a policy decision made above
 * the seam — see the header comment for the frozen feeding rule; the port
 * itself never decides when to feed. */
void fault_wdt_feed(void);

/* Return the cause of the reset that started this boot (safety §2). Safe to
 * call any time after adapter init; the answer never changes within a boot.
 * A RESET_CAUSE_WDT return must lead the core to latch fw_fault(wdt_reset)
 * and stay IDLE (safety §2, §5); the port only reports, it never latches. */
reset_cause_t fault_reset_cause(void);

/* Write persistent marker `marker` to the `.noinit` channel (safety §2, §4
 * C21). Callable from HardFault/NMI/ISR context: writes one pre-assigned RAM
 * word, allocates nothing, blocks on nothing, and returns — the safety §2
 * hard-fault pattern is then "write marker, spin without feeding" and let
 * the WDT reset fire. Setting an already-set marker is a harmless no-op. */
void fault_marker_set(fault_marker_t marker);

/* Boot-time classification query: returns true if marker `marker` is set,
 * and clears it in the same operation, so one fault event is reported on
 * exactly one boot (a marker must not re-latch fw_fault after the RESET that
 * clears the latch, safety §5 recovery). Clearing here is safe because the
 * caller has already recorded the finding; power-off clears the channel
 * naturally. */
bool fault_marker_take(fault_marker_t marker);

/* Return true if a low-voltage (PSoC: DLVI) event fired since the last
 * query, consuming the latch (one true per event). The disturbance must
 * present as an interrupt, never a reset (safety §2 frozen LVD config,
 * nvram §4 req. 7: a reset mid-row-write would tear the blob). The core
 * forces IDLE (relay off) on a true reading (safety §2); the port only
 * reports the hardware event. */
bool fault_lvd_event(void);

#endif /* ARLO_PORTS_FAULT_H */
