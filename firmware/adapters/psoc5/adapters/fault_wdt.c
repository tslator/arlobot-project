/* fault_wdt.c — PSoC 5LP watchdog/fault port stub (bead arlobot-6toi).
 *
 * Implements every ports/fault.h entry as a neutral, hardware-free stub
 * so the core's fault/watchdog seam links and runs during the Creator
 * integration sequence (see fault_wdt.h for why the real WDT stays off
 * until arlobot-j8og). Neutrality rules, per the cycle plan: report the
 * boring truth a bench-powered board shows (clean power-on reset, no LVD
 * events, no markers set) and never fake a fault or a feed. The one
 * deliberate simplification is reset cause: the stub answers
 * RESET_CAUSE_POR unconditionally instead of decoding RESC, so boot
 * classification takes the clean path on every start — documented here
 * because it is a lie the real adapter must not carry over.
 *
 * The marker "storage" is ordinary static state (cleared by any reset,
 * warm or cold), not the .noinit channel the frozen design calls for;
 * within one boot the set/take semantics the core relies on still hold.
 */
#include <stdbool.h>
#include <stdint.h>

#include "fault.h"

#include "fault_wdt.h"

/* One flag per fault_marker_t value; index by the enum. */
static bool arlo_markers[2];

void fault_wdt_feed(void) {
    /* No watchdog to reload: idempotent no-op. The core's frozen feed
     * policy (safety §2) may call this freely; it simply does nothing
     * until arlobot-j8og binds real hardware. */
}

reset_cause_t fault_reset_cause(void) {
    /* Stub simplification (see file header): always report a clean
     * power-on reset; RESC decoding arrives with the real adapter. */
    return RESET_CAUSE_POR;
}

void fault_marker_set(fault_marker_t marker) {
    if ((uint32_t)marker < (sizeof arlo_markers / sizeof arlo_markers[0])) {
        arlo_markers[marker] = true;
    }
}

bool fault_marker_take(fault_marker_t marker) {
    if ((uint32_t)marker < (sizeof arlo_markers / sizeof arlo_markers[0])) {
        const bool was_set = arlo_markers[marker];
        arlo_markers[marker] = false; /* take-once semantics per port */
        return was_set;
    }
    return false;
}

bool fault_lvd_event(void) {
    /* No DLVI latch configured: never report a low-voltage event. */
    return false;
}

void fault_wdt_boot(void) {
    /* Enables NO hardware by design. Clears the software marker state so
     * each boot starts from the same clean slate a real .noinit channel
     * would have after a power-on reset. */
    arlo_markers[FAULT_MARKER_HARD_FAULT] = false;
    arlo_markers[FAULT_MARKER_NVM_ERASE_FAILED] = false;
}

/* [] END OF FILE */
