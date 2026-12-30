/* encoder_hw.c — PSoC 5LP quadrature encoder adapter: binds the frozen
 * ports/encoder.h seam (encoder_get_counts / encoder_clear) to the
 * Creator-generated Left/Right_QuadDec components (QuadDec v3.0, UDB,
 * 32-bit counter, 4x resolution, glitch filtering on, index unused) and
 * their sample clock Encoder_Clock = MASTER_CLK / 24 = 1 MHz (bead
 * arlobot-v1o.2.2; verified hardware facts, timing budget, and
 * datasheet evidence in docs/design/psoc5-adapter-mapping.md §10).
 *
 * The 32-bit count is the component's own work: the UDB holds a 16-bit
 * up/down counter (center 0x8000 = logical 0) and the decode ISR extends
 * it with a software high word on every overflow/underflow (§10.2).
 * GetCounter()/SetCounter() disable the component ISR around the access
 * and the UDB counter read is capture-based, so they return a consistent
 * snapshot — exactly the ports/encoder.h atomic-snapshot contract. No
 * extra locking happens in this file, and the adapter never needs to
 * compute wrap-carry deltas itself (mapping Q4 resolution: the built
 * 32-bit config already provides the free-running i32 the port wants).
 *
 * DATASHEET QUIRK (§10.2, QuadDec_v3_0 Doc 001-96233 Rev. *B p.12): the
 * overflow/underflow events fold the unreadable +/-limit counts into the
 * event, so every 16-bit wrap leaves a permanent -/+1 count error: worst
 * case ~1 count per 32767 counts ~ 1 count per 16.4 wheel revolutions at
 * kin.cpr = 2000 (~0.003 %/rev). Far below odometry tolerance; F4 V5
 * odom-parity confirms against that budget rather than rediscovering it.
 * At any real robot speed the counter moves <= ~2000 counts per 20 ms
 * tick (§10.3), so the 16-bit counter never wraps between reads — the
 * overflow ISR is insurance (towed wheel, hand-spin).
 *
 * CONCURRENCY RULE (§10.5 rule 1, count-integrity-critical): NEVER call
 * Left/Right_QuadDec_GetEvents() (or read the status register) from the
 * superloop. The status register is clear-on-read and in the 32-bit
 * config the decode ISR depends on reading it to decide the software-
 * high correction; a superloop GetEvents() that steals a pending
 * overflow bit immediately before the ISR runs silently loses 32767
 * counts. The ISR owns the status register, full stop — do not add event
 * polling here later. INVALID_IN diagnostics likewise go through the ISR
 * (§10.5 rule 2): encoder_hw_isr_note() is called from the generated
 * ISR's user-code marker and is the only consumer of a status bit
 * outside the component itself.
 */
#include "project.h"

#include "encoder.h"
#include "encoder_hw.h"

/* Direction convention (§10.6): the datasheet defines positive counts as
 * "B before A"; whether that is forward for a given wheel is pure
 * wiring/mirroring, while the port contract (protocol §4.1) requires
 * forward motion of either wheel = increasing count. These per-wheel
 * signs are the documented fallback for that mapping: BOTH values are
 * placeholders until the F4 hand-spin check turns each wheel forward
 * and confirms the counts rise. If a wheel reads backwards, prefer
 * fixing polarity by swapping that wheel's A/B pins in the .cysch and
 * keep its sign at +1. */
#define ENCODER_LEFT_SIGN (+1)
#define ENCODER_RIGHT_SIGN (+1)

/* INVALID_IN diagnostic counters (mapping §10.5 rule 2). File-static so
 * only encoder_hw_isr_note() increments them; host tests and F4 diagnostics
 * use the accessors declared in encoder_hw.h. */
static volatile uint32_t invalid_in_left = 0u;
static volatile uint32_t invalid_in_right = 0u;

void encoder_hw_boot(void) {
    /* Sample clock first: the QuadDec decode and its 3-sample glitch
     * filter (3 us debounce at 1 MHz) run off Encoder_Clock. */
    Encoder_Clock_Start();
    /* Start() resets each counter to logical 0 (16-bit center 0x8000,
     * software high word 0) and enables the decode ISR — mandatory and
     * unmaskable in the 32-bit config (datasheet p.8). */
    Left_QuadDec_Start();
    Right_QuadDec_Start();
    /* INVALID_IN diagnostics via the ISR (§10.5 rule 2). Start() already
     * armed the component's init mask (0x0F), so this call is belt-and-
     * braces that documents the one event we deliberately surface; in
     * the 32-bit config the generated SetInterruptMask ORs the mandatory
     * overflow/underflow/reset bits back in (…_QuadDec.c), so it cannot
     * disarm the 32-bit extension. */
    Left_QuadDec_SetInterruptMask(Left_QuadDec_INVALID_IN);
    Right_QuadDec_SetInterruptMask(Right_QuadDec_INVALID_IN);
}

int32_t encoder_get_counts(encoder_t which) {
    /* Nonblocking; the component returns an ISR-guarded, capture-
     * consistent 32-bit snapshot (§10.2), so the port's atomic-snapshot
     * contract is satisfied without any locking here. */
    if (which == ENCODER_LEFT) {
        const int32_t raw = Left_QuadDec_GetCounter();
        return (ENCODER_LEFT_SIGN < 0) ? -raw : raw;
    }
    const int32_t raw = Right_QuadDec_GetCounter();
    return (ENCODER_RIGHT_SIGN < 0) ? -raw : raw;
}

void encoder_clear(encoder_t which) {
    /* Race-free against the decode ISR by construction: SetCounter()
     * disables the component ISR around the write (§10.2), so a count
     * change during the clear is never lost or double-counted. */
    if (which == ENCODER_LEFT) {
        Left_QuadDec_SetCounter(0);
    } else {
        Right_QuadDec_SetCounter(0);
    }
}

void encoder_hw_isr_note(encoder_t which, uint8_t status) {
    /* Called from ISR context only (the generated decode ISR's user-code
     * marker, §10.5 rule 2). `status` is the byte the ISR latched from
     * the clear-on-read status register before this point, so consuming
     * a bit here steals nothing from the overflow/underflow logic below
     * it. Both components define INVALID_IN as status bit 3 (QuadDec
     * v3.0); the Left constant names the shared bit position. */
    if ((status & Left_QuadDec_INVALID_IN) != 0u) {
        if (which == ENCODER_LEFT) {
            invalid_in_left++;
        } else {
            invalid_in_right++;
        }
    }
}

uint32_t encoder_hw_invalid_in_count(encoder_t which) {
    /* Plain volatile read: a diagnostic torn read is acceptable (§10.5
     * rule 2), so no ISR masking or snapshot pair is needed. */
    return (which == ENCODER_LEFT) ? invalid_in_left : invalid_in_right;
}

void encoder_hw_invalid_in_reset(void) {
    /* Test/diagnostic hook: a reset racing a decode ISR may lose one
     * increment; the two writes are not a paired snapshot. */
    invalid_in_left = 0u;
    invalid_in_right = 0u;
}
