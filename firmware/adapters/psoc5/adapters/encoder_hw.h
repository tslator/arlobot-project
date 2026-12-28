/* encoder_hw.h — PSoC 5LP quadrature encoder adapter entry point (bead
 * arlobot-v1o.2.2).
 *
 * The adapter binds the frozen ports/encoder.h seam (encoder_get_counts /
 * encoder_clear) to the Creator-generated Left/Right_QuadDec components
 * (QuadDec v3.0, 32-bit counter, 4x resolution, glitch filtering on,
 * index unused) and their 1 MHz sample clock Encoder_Clock; the port
 * calls are declared in ports/encoder.h and defined in encoder_hw.c.
 * This header carries the boot-table entry (so psoc_main.c, the
 * composition root, can sequence it without pulling in the generated
 * QuadDec/clock APIs itself) and the INVALID_IN diagnostic counters that
 * each generated decode ISR increments from its `#START ..._ISR_START`
 * user-code marker (docs/design/psoc5-adapter-mapping.md §10.5 rule 2).
 */
#ifndef ARLO_PSOC5_ENCODER_HW_H
#define ARLO_PSOC5_ENCODER_HW_H

#include <stdint.h>

#include "encoder.h"

/* Safe-state init for both encoder channels (safety §3 boot table,
 * position: after motor_hw_boot, before the 1 kHz tick and WDT enable).
 * Order: Encoder_Clock_Start() first (the QuadDec sample timebase,
 * 1 MHz), then Left/Right_QuadDec_Start() (each resets its counter to
 * logical 0 and enables the decode ISR), then SetInterruptMask(
 * INVALID_IN) on both components. Call exactly once, from the boot table
 * only. */
void encoder_hw_boot(void);

/* INVALID_IN diagnostic counters (mapping §10.5 rule 2): incremented in
 * ISR context by encoder_hw_isr_note() whenever the hardware flags an
 * invalid A/B transition (missed edges: encoder driven too fast or a bad
 * signal). In v0 the frozen STATUS codec carries no bit for this, so
 * they are debugger/F4 diagnostics only. Plain volatile counters — a
 * torn read is acceptable for a diagnostic, no snapshot rule applies. */
extern volatile uint32_t encoder_hw_invalid_in_left;
extern volatile uint32_t encoder_hw_invalid_in_right;

/* Decode-ISR hook: called from the `#START ..._ISR_START` user-code
 * marker of Left/Right_QuadDec_INT.c with the status byte the generated
 * ISR already latched from the clear-on-read status register. Tests the
 * INVALID_IN bit and bumps the matching counter above. ISR-safe (no
 * locks, no blocking); this is the only legal consumer of the latched
 * status outside the component's own overflow/underflow logic — nothing
 * in the superloop may read the status register (§10.5 rule 1). */
void encoder_hw_isr_note(encoder_t which, uint8_t status);

#endif /* ARLO_PSOC5_ENCODER_HW_H */
