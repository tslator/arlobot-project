/* dbc_psoc5.c — PSoC 5LP implementation of the DbC fault handler
 * arlo_dbc_fault (core/dbc.h contract; bead arlobot-5ud7.2; policy and
 * safety review in docs/adr/0045-psoc5-dbc-fault-policy.md).
 *
 * A contract violation means an assumption the core relied on is already
 * gone, so the policy is the safety §2 hard-fault pattern extended with
 * the two actions a motion robot needs first:
 *
 * 1. Mask interrupts (CyGlobalIntDisable) before anything else, so no
 *    ISR can interleave with the safe-stop sequence or re-drive motion.
 * 2. Open the HB-25 power relay by writing the same enable pins
 *    motor_set_relay(false) uses (motor_hw.c): the relay is the ONLY
 *    estop actuator on this target (the TCPWM Stop path is a hardware
 *    no-op — see the SAFETY-CRITICAL note in motor_hw.c), so the DbC
 *    handler cannot delegate the estop to core modectl policy; it cuts
 *    motion power directly.
 * 3. Persist the (module, kind, label) triple in a dedicated .noinit
 *    record channel (magic-guarded, same style as fault_wdt.c's marker
 *    channel) so the boot after the fault reset can report WHICH
 *    contract broke, not just that a fault happened.
 * 4. Set the existing hard-fault marker (fault_marker_set) — no new
 *    protocol surface: the boot classifies §5 code 3 exactly as for a
 *    CPU hard fault — then spin without feeding. The armed WDT
 *    (CYWDT_128_TICKS, 256–384 ms per ADR-0044) resets the device.
 *
 * Handler contract compliance (core/dbc.h): never returns; no heap, no
 * stdio, no locking; bounded stack (no buffers, no printf); safe from ISR
 * context — every step is a register write or a write to pre-assigned
 * .noinit RAM, and fault_marker_set is documented ISR-safe in
 * ports/fault.h.
 *
 * Debugger caveat (same as arlo_fault_handler in fault_wdt.c): when a
 * debugger has C_DEBUGEN set, fault_wdt_boot() skipped CyWdtStart, so
 * this spin never ends — the debugger halts in the handler with the
 * record and marker set, which is the intended debug view.
 *
 * Reset-loop note: a violation that reproduces every boot (e.g. a corrupt
 * config that trips a REQUIRE during boot) produces a repeated
 * fault→WDT-reset cycle. That is the accepted §5 recovery behavior —
 * "a persistent fault produces a visible boot loop with the relay open
 * between attempts" — and the record channel survives each warm reset so
 * a debugger or a host that connects during a gap can still read the
 * triple. See the ADR for the full argument, including why no DBC check
 * may sit inside an NVRAM row-write window.
 */
#include <stdint.h>

#include "project.h"

#include "dbc.h"
#include "fault.h"

#include "dbc_psoc5.h"

/* .noinit record channel: three words, magic-guarded exactly like the
 * marker channel in fault_wdt.c (cm3gcc.ld NOLOAD section — startup
 * never touches it, warm reset preserves it, power-off leaves random
 * content that the magic rejects). Separate channel from the marker so
 * the marker's take-once clear cannot destroy the triage record and
 * vice versa. */
#define ARLO_DBC_REC_MAGIC 0x4F9A23E7u
static CY_NOINIT uint32_t arlo_dbc_rec_magic;
/* Pointer-sized slot: uint32_t on the 32-bit target, and wide enough for
 * the host-test build (64-bit) to round-trip the module string pointer. */
static CY_NOINIT uintptr_t arlo_dbc_rec_module;    /* char const* */
static CY_NOINIT uint32_t arlo_dbc_rec_kind_label; /* kind<<16 | label      */

/* Save the triple, publishing the magic LAST: a reset between the data
 * writes and the magic write leaves the channel invalid (stale or zero
 * magic) rather than valid-but-torn. Word-sized writes on Cortex-M3 are
 * single bus transactions, so each word is individually never torn. */
static void dbc_record_save(char const *module, arlo_dbc_kind_t kind, uint16_t label) {
    arlo_dbc_rec_module = (uintptr_t)module;
    arlo_dbc_rec_kind_label = ((uint32_t)kind << 16) | (uint32_t)label;
    arlo_dbc_rec_magic = ARLO_DBC_REC_MAGIC;
}

bool arlo_dbc_fault_record_take(char const **module, arlo_dbc_kind_t *kind, uint16_t *label) {
    if (arlo_dbc_rec_magic != ARLO_DBC_REC_MAGIC) {
        return false; /* no valid record (power-on, or consumed) */
    }
    *module = (char const *)(uintptr_t)arlo_dbc_rec_module;
    *kind = (arlo_dbc_kind_t)(arlo_dbc_rec_kind_label >> 16);
    *label = (uint16_t)(arlo_dbc_rec_kind_label & 0xFFFFu);
    arlo_dbc_rec_magic = 0u; /* take-once: report on exactly one boot */
    return true;
}

DBC_NORETURN void arlo_dbc_fault(char const *module, arlo_dbc_kind_t kind, uint16_t label) {
    /* Order is contractual (host test pins it): interrupts off, relay
     * open, record saved, marker set, spin unfed. */
    CyGlobalIntDisable();

    /* Relay open = estop (safety §3: relay-only). Direct pin writes,
     * identical to motor_set_relay(false), so the handler needs nothing
     * from the motor adapter and cannot be blocked by adapter state. */
    Left_HB25_Enable_Pin_Write(0u);
    Right_HB25_Enable_Pin_Write(0u);

    dbc_record_save(module, kind, label);

    /* Reuse the §2 hard-fault classification: boot reports §5 code 3
     * (hard_fault) and latches IDLE; no new fault code, no protocol
     * change. */
    fault_marker_set(FAULT_MARKER_HARD_FAULT);

    for (;;) {
        /* Spin without feeding: the WDT window (256–384 ms) expires and
         * resets the device. Never returns, per the dbc.h contract. */
    }
}

/* [] END OF FILE */
