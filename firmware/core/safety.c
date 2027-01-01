/* safety.c — core safety monitor implementation (safety-v0 §4–§7).
 * See safety.h for the full contract: latch
 * semantics (RESET-only recovery), §4 loop health with the sanctioned-
 * blocker suspend rule, §6 encoder substitute-previous sanity, and §7
 * command-reject bookkeeping.
 *
 * Pure C11: no libc beyond stddef (NULL), no libm (decision A6), no port
 * access; time arrives only as the now_ms parameter of arlo_safety_tick.
 */
#include "safety.h"
#include "dbc.h"

#include <stddef.h>

DBC_MODULE_NAME("safety") // note: no trailing semicolon

/* DBC label registry (core/dbc.h label policy; unique, never reused):
 *  100 every active fault bit is also latched: (active_mask & ~latched_mask) == 0 */

/* Taxonomy codes 1–4 plus code 6 (nvm_erase_failed, ADR-0033) are the only
 * valid mask bits (§5; code 5 stays unused in v0). */
static int code_valid(unsigned code) {
    return (code >= ARLO_FAULT_LOOP_OVERRUN && code <= ARLO_FAULT_ENCODER_IMPLAUSIBLE) ||
           code == ARLO_FAULT_NVM_ERASE_FAILED;
}

/* Latch a fault code: set the latched bit (once — a re-fire of an
 * already latched code is not a new event), bump event_count on the
 * transition, and raise the mask-changed flag. Does NOT mark the
 * condition active — each check site sets activity via
 * safety_set_active(). */
static void safety_latch(arlo_safety_t *s, unsigned code) {
    uint16_t bit = ARLO_FAULT_BIT(code);
    if (s->latched_mask & bit) {
        return;
    }
    s->latched_mask = (uint16_t)(s->latched_mask | bit);
    s->event_count++;
    s->mask_changed = 1U;
}

/* Set/clear an active bit; raise the mask-changed flag only on a real
 * transition (the FAULT push fires on set AND clear, §5.1). */
static void safety_set_active(arlo_safety_t *s, unsigned code, unsigned on) {
    uint16_t bit = ARLO_FAULT_BIT(code);
    uint16_t want =
        on ? (uint16_t)(s->active_mask | bit) : (uint16_t)(s->active_mask & (uint16_t)~bit);
    if (want != s->active_mask) {
        s->active_mask = want;
        s->mask_changed = 1U;
    }
}

/* Fault-mask invariant, checked at every exit of the public functions
 * that change either mask (reset, boot_latch, tick, enc_sample, after
 * their NULL guards): a bit may be active only if it is also latched —
 * every firing condition latched first (safety.h: latched_mask only
 * gains bits until RESET, and each set-active site latches in the same
 * breath). arlo_safety_init zeroes both masks, so the invariant holds
 * there by construction; the tick early-return paths (prime, resume
 * absorption, suspend) change no mask bit. A violation means internal
 * corruption; the fault handler never returns. */
static void check_invariants(const arlo_safety_t *s) {
    DBC_INVARIANT(100U, (s->active_mask & (uint16_t)~s->latched_mask) == 0U);
}

void arlo_safety_init(arlo_safety_t *s) {
    if (s == NULL) {
        return;
    }
    *s = (arlo_safety_t){0};
}

void arlo_safety_reset(arlo_safety_t *s) {
    if (s == NULL) {
        return;
    }
    /* RESET-magic recovery (§5): the only path that clears latches.
     * Counters are since-boot statistics and survive; the encoder
     * substitute-rate baseline is measured state, not fault state, so
     * it survives too; the suspend flag is caller-owned. */
    s->active_mask = 0;
    s->latched_mask = 0;
    s->missed_streak = 0;
    s->enc_bad_run[0] = 0;
    s->enc_bad_run[1] = 0;
    s->mask_changed = 1U;
    check_invariants(s);
}

void arlo_safety_boot_latch(arlo_safety_t *s, unsigned code) {
    if (s == NULL || !code_valid(code)) {
        return;
    }
    safety_latch(s, code);
    safety_set_active(s, code, 1U);
    check_invariants(s);
}

void arlo_safety_tick(arlo_safety_t *s, uint32_t now_ms) {
    uint32_t gap;

    if (s == NULL) {
        return;
    }
    if (!s->tick_primed) {
        /* First tick establishes the time base only (no baseline to
         * measure a gap against). */
        s->tick_primed = 1U;
        s->last_tick_ms = now_ms;
        return;
    }
    /* Wrap-safe unsigned delta (same rule as t_ms / modectl). */
    gap = (uint32_t)(now_ms - s->last_tick_ms);
    s->last_tick_ms = now_ms;

    if (s->resume_reprime) {
        /* Resume absorption (§4 C20): the first tick after a
         * suspend→resume transition carries the whole blocker gap (a
         * synchronous blocking commit runs no control tick mid-window,
         * so last_tick_ms still holds the pre-blocker timestamp). Absorb
         * it: near-miss only for visibility, never a missed tick — the
         * gap above has re-primed the time base for the next tick. */
        s->resume_reprime = 0U;
        if (gap > ARLO_SAFETY_NEAR_MISS_MS) {
            s->near_miss_count++;
        }
        return;
    }

    if (s->suspended) {
        /* Sanctioned NVRAM commit/erase window (§4): the overrun
         * detector is inert, near-miss counters still increment for
         * visibility. This branch only runs if the caller ticks during
         * the window (an async caller); a synchronous blocking commit
         * runs no tick here — its gap is absorbed on resume above. */
        if (gap > ARLO_SAFETY_NEAR_MISS_MS) {
            s->near_miss_count++;
        }
        return;
    }

    if (gap > ARLO_SAFETY_MISSED_TICK_MS) {
        s->missed_streak++;
    } else {
        s->missed_streak = 0;
    }

    if (s->missed_streak >= ARLO_SAFETY_OVERRUN_TICKS) {
        /* 5 consecutive missed ticks (= 100 ms) → loop_overrun: latch
         * once, stay active while the streak holds. The caller owns the
         * force-IDLE handover (the integration layer wires
         * arlo_modectl_force_idle). */
        safety_latch(s, ARLO_FAULT_LOOP_OVERRUN);
        safety_set_active(s, ARLO_FAULT_LOOP_OVERRUN, 1U);
    } else {
        /* Streak broken: the condition is no longer firing (latched
         * bit stays until RESET). */
        safety_set_active(s, ARLO_FAULT_LOOP_OVERRUN, 0U);
        if (gap > ARLO_SAFETY_NEAR_MISS_MS) {
            s->near_miss_count++;
        }
    }
    check_invariants(s);
}

void arlo_safety_set_suspend(arlo_safety_t *s, unsigned suspended) {
    unsigned was;

    if (s == NULL) {
        return;
    }
    was = s->suspended;
    s->suspended = suspended ? 1U : 0U;
    if (s->suspended) {
        /* The blocker window breaks any partial missed-tick streak: a
         * pre-blocker streak must not combine with post-resume ticks to
         * retroactively fault on a sanctioned blocker. Any pending
         * resume absorption is subsumed by the new window. */
        s->missed_streak = 0;
        s->resume_reprime = 0;
    } else if (was != 0U) {
        /* Real suspend→resume transition: arm resume absorption so the
         * next tick counts the blocker gap as a near-miss only and
         * re-primes the time base (§4 C20). Repeated resume calls are
         * no-ops — only the transition arms. */
        s->resume_reprime = 1U;
    }
}

int32_t arlo_safety_enc_sample(arlo_safety_t *s, unsigned wheel, int32_t delta, uint32_t dt_ms) {
    int64_t cps;
    int32_t result;

    if (s == NULL || wheel > ARLO_SAFETY_WHEEL_RIGHT) {
        return 0;
    }

    /* cps = delta * 1000 / dt_ms in 64-bit: no i32 delta/dt combination
     * can overflow the intermediate product, so the plausibility test
     * sees the true rate (the delta itself arrives wrap-safe from the
     * caller — same two's-complement rule as t_ms, as in odom.c). */
    if (dt_ms == 0U) {
        cps = (int64_t)ARLO_SAFETY_ENC_MAX_CPS + 1; /* force implausible */
    } else {
        cps = ((int64_t)delta * 1000) / (int64_t)dt_ms;
    }

    if (cps > ARLO_SAFETY_ENC_MAX_CPS || cps < -(int64_t)ARLO_SAFETY_ENC_MAX_CPS) {
        /* §6: substitute the wheel's previous rate for this tick and
         * count the spike. A run of ARLO_SAFETY_ENC_FAULT_RUN
         * consecutive implausible samples on either wheel raises
         * encoder_implausible (never nvm_error — §6). */
        s->enc_spike_count++;
        s->enc_bad_run[wheel]++;
        if (s->enc_bad_run[0] >= ARLO_SAFETY_ENC_FAULT_RUN ||
            s->enc_bad_run[1] >= ARLO_SAFETY_ENC_FAULT_RUN) {
            safety_latch(s, ARLO_FAULT_ENCODER_IMPLAUSIBLE);
            safety_set_active(s, ARLO_FAULT_ENCODER_IMPLAUSIBLE, 1U);
        }
        result = s->enc_last_rate[wheel];
    } else {
        s->enc_last_rate[wheel] = (int32_t)cps;
        s->enc_bad_run[wheel] = 0;
        if (s->enc_bad_run[0] < ARLO_SAFETY_ENC_FAULT_RUN &&
            s->enc_bad_run[1] < ARLO_SAFETY_ENC_FAULT_RUN) {
            safety_set_active(s, ARLO_FAULT_ENCODER_IMPLAUSIBLE, 0U);
        }
        result = (int32_t)cps;
    }
    check_invariants(s);
    return result;
}

void arlo_safety_cmd_reject(arlo_safety_t *s) {
    if (s == NULL) {
        return;
    }
    /* §7 bookkeeping only: the NACK(BAD_PAYLOAD), the untouched command,
     * and the cmd_age_ms non-refresh are the dispatcher's contract
     * (see safety.h). */
    s->cmd_reject_count++;
}

unsigned arlo_safety_take_mask_changed(arlo_safety_t *s) {
    if (s == NULL) {
        return 0;
    }
    unsigned changed = s->mask_changed;
    s->mask_changed = 0U;
    return changed;
}

unsigned arlo_safety_fault_latched(const arlo_safety_t *s, unsigned code) {
    if (s == NULL || !code_valid(code)) {
        return 0;
    }
    return (s->latched_mask & ARLO_FAULT_BIT(code)) ? 1U : 0U;
}
