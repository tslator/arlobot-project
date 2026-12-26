/* safety.h — core safety monitor: fault latch + loop-overrun detection +
 * encoder sanity + command-guard bookkeeping (safety-v0 §4–§7).
 *
 * Pure-C11 module: no libc beyond stdint/stddef, no libm (decision A6), no
 * port access, no wall clock — time arrives only as the now_ms parameter of
 * arlo_safety_tick, exactly like modectl/pid. The module owns the fw_fault
 * state (active + latched masks, safety-v0 §5) and the four since-boot
 * counters (event_count, near_miss_count, enc_spike_count,
 * cmd_reject_count, §5.1) that the 0x50 FAULT frame carries. Protocol
 * wiring (FAULT/FAULT_GET framing, the event-driven push, the force-IDLE
 * handover to arlo_modectl_force_idle) is owned by the protocol
 * integration layer — this module only computes and records the state
 * those paths consume. The CMD_VEL NaN/inf payload guard is modectl-owned
 * (arlo_modectl_command runs it on the raw wire bytes before the mode
 * gate, safety-v0 §7 C22); this module only counts what the dispatcher
 * reports through arlo_safety_cmd_reject.
 *
 * Fault taxonomy (§5). Codes 1–4 are the v0 set (code 5 is unused in v0);
 * code c occupies mask bit (c - 1) in both masks — the module-level
 * convention the protocol layer mirrors on the wire:
 *  - 1 loop_overrun         — §4, raised by arlo_safety_tick
 *  - 2 wdt_reset            — boot after WDT reset (§2); the boot path
 *                             reports it via arlo_safety_boot_latch
 *  - 3 hard_fault           — .noinit marker at boot (§2), same path
 *  - 4 encoder_implausible  — §6, raised by arlo_safety_enc_sample
 * active_mask marks a condition that is FIRING right now (the loop is
 * still starved, the encoder stream is still implausible); latched_mask
 * marks a fault that has fired since boot and has not recovered. Boot-
 * cause faults (2/3) have no runtime condition to un-fire, so they stay
 * active as long as they are latched. Any latched fault forces IDLE and
 * blocks PID/RAW entry with NACK(FW_FAULT) — that enforcement lives in
 * modectl (arlo_modectl_set_fw_fault + err 11); the protocol layer
 * mirrors latched_mask into it.
 *
 * Recovery (§5): latches clear only through arlo_safety_reset, the
 * primitive the RESET-magic handler calls (RESET reboots, so in the
 * field init() zeroes everything anyway). There is no live clear command
 * and no auto-clear: a fault stays latched across any number of ticks.
 * The four counters accumulate since boot and survive arlo_safety_reset
 * (they are boot statistics, not fault state); only init() zeroes them.
 *
 * Encoder faults never touch nvm_error (§6): that bit is strictly the
 * NVRAM-blob fault owned by the boot/config paths, and this module never
 * references it.
 */
/* design: safety-v0 §4–§7 */
#ifndef ARLOBOT_SAFETY_H
#define ARLOBOT_SAFETY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fault taxonomy codes (safety-v0 §5). A code c occupies mask bit c-1. */
#define ARLO_FAULT_LOOP_OVERRUN 1U
#define ARLO_FAULT_WDT_RESET 2U
#define ARLO_FAULT_HARD_FAULT 3U
#define ARLO_FAULT_ENCODER_IMPLAUSIBLE 4U
/* NVM_ERASE could not complete (an erase row failed, ADR-0033): latched
 * at the boot after the erase-failure reboot; a RESET magic clears it
 * (safety-v0 §5). Spec taxonomy code 6; code 5 stays unused. */
#define ARLO_FAULT_NVM_ERASE_FAILED 6U
/* Mask bit for a taxonomy code (undefined for codes outside the valid set). */
#define ARLO_FAULT_BIT(code) ((uint16_t)(1U << ((code) - 1U)))

/* §4 loop-health constants: the 50 Hz control tick is nominally 20 ms
 * apart; a tick delta > 20 ms counts as one missed tick, 5 consecutive
 * missed ticks (= 100 ms) raise loop_overrun; a gap > 50 ms that does
 * not produce the fault counts as a near-miss only. */
#define ARLO_SAFETY_MISSED_TICK_MS 20U
#define ARLO_SAFETY_OVERRUN_TICKS 5U
#define ARLO_SAFETY_NEAR_MISS_MS 50U

/* §6 encoder sanity: plausibility bound (matches the frozen cal-table
 * cap) and the consecutive-implausible run that raises the fault. */
#define ARLO_SAFETY_ENC_MAX_CPS 8000
#define ARLO_SAFETY_ENC_FAULT_RUN 5U

/* Wheel selector for arlo_safety_enc_sample. */
#define ARLO_SAFETY_WHEEL_LEFT 0U
#define ARLO_SAFETY_WHEEL_RIGHT 1U

/* Fault-monitor state. Exposed so callers can embed or statically
 * allocate it; the detector-internal fields (tick/streak/encoder run
 * state) are read-only for callers and owned by the functions below. */
typedef struct arlo_safety {
    /* Fault masks (§5, FAULT frame fields 1–2): bit c-1 set per code.
     * latched_mask only gains bits until arlo_safety_reset; active_mask
     * gains and loses bits as the underlying conditions fire/un-fire. */
    uint16_t active_mask;
    uint16_t latched_mask;
    /* Since-boot counters (FAULT frame fields 3–6, §5.1): u16 to match
     * the wire fields, so they wrap at 65536 — acceptable for boot-lifetime
     * statistics; init zeroes them, reset() does not. */
    uint16_t event_count;      /* faults latched (each code once) */
    uint16_t near_miss_count;  /* §4 near-miss gaps */
    uint16_t enc_spike_count;  /* §6 substituted samples */
    uint16_t cmd_reject_count; /* §7 non-finite CMD_VEL rejects (C22) */
    /* One-shot "mask changed" flag: set whenever
     * active_mask or latched_mask changes (set or clear); the protocol
     * owner takes-and-clears it with arlo_safety_take_mask_changed to
     * drive the event-driven FAULT push. */
    unsigned mask_changed;
    /* 1 while a sanctioned NVRAM commit/erase blocker is in flight
     * (arlo_safety_set_suspend): the loop_overrun detector is suspended,
     * near-miss counters keep incrementing (§4). Caller-owned:
     * arlo_safety_reset deliberately leaves it untouched, so a leaked
     * suspend (resume missing on some return path) disarms the detector
     * until the next set_suspend — see the set_suspend contract. */
    unsigned suspended;
    /* 1 after a suspend→resume transition, until the next tick absorbs
     * it (see arlo_safety_set_suspend / arlo_safety_tick, §4 C20): the
     * first post-resume tick counts its gap as a near-miss only and
     * never as a missed tick, re-priming the time base across the
     * blocker window. */
    unsigned resume_reprime;
    /* Detector-internal state (see the functions below): tick priming
     * and last timestamp (wrap-safe delta math, same rule as t_ms), the
     * consecutive missed-tick streak, and per-wheel encoder substitute
     * rate + consecutive-implausible run. */
    unsigned tick_primed;
    uint32_t last_tick_ms;
    unsigned missed_streak;
    int32_t enc_last_rate[2];
    unsigned enc_bad_run[2];
} arlo_safety_t;

/* Initialize (or re-initialize after a boot) to the clean state: no
 * faults, zero counters, detectors unprimed (the first tick only
 * establishes the time base). NULL module is a no-op. */
void arlo_safety_init(arlo_safety_t *s);

/* RESET-magic recovery primitive (§5): clears both masks and the
 * detector streaks/runs (the only way a latch ever clears — no live
 * clear, no auto-clear; the RESET command handler that reboots calls
 * this, and it is also the test seam). Since-boot counters and the
 * encoder substitute-rate baseline survive; the suspend flag is
 * caller-owned and untouched. NULL module is a no-op. */
void arlo_safety_reset(arlo_safety_t *s);

/* Report a boot-cause fault (§2/§5): the boot path calls this with
 * ARLO_FAULT_WDT_RESET (reset-status register) or ARLO_FAULT_HARD_FAULT
 * (.noinit marker) before the loop starts; the fault latches active and
 * stays active until arlo_safety_reset. Any valid taxonomy code is
 * accepted (the runtime detectors raise 1/4 themselves). Invalid code or
 * NULL module is a no-op. */
void arlo_safety_boot_latch(arlo_safety_t *s, unsigned code);

/* Periodic entry point (the 50 Hz control task calls it with the boot
 * clock, §4). The first call only primes the time base. Afterwards the
 * wrap-safe gap = now_ms - last_tick_ms decides:
 *  - gap > ARLO_SAFETY_MISSED_TICK_MS counts as one consecutive missed
 *    tick (exactly one, no matter how late the tick is — the gap is
 *    never divided by the tick period); a gap <= it resets the streak.
 *    Streak >= ARLO_SAFETY_OVERRUN_TICKS latches loop_overrun (active
 *    while the streak holds, latched until reset) — the caller owns the
 *    force-IDLE handover (the integration layer wires
 *    arlo_modectl_force_idle).
 *  - otherwise gap > ARLO_SAFETY_NEAR_MISS_MS increments near_miss_count
 *    (a gap that produced the missed-tick fault is not also a near-miss).
 *  - resume absorption (§4 C20): the first tick after a suspend→resume
 *    transition (arlo_safety_set_suspend) is exempt from missed-tick
 *    accounting — its gap spans the sanctioned blocker window, counts
 *    as a near-miss only (gap > ARLO_SAFETY_NEAR_MISS_MS), and re-primes
 *    the time base, so a commit/erase gap can never contribute a missed
 *    tick even when no tick ran during the window (the synchronous
 *    blocking-commit case).
 * While suspended the overrun detector is inert (no streak accounting, no
 * fault) but near-miss counters still increment for visibility (§4).
 * NULL module is a no-op. */
void arlo_safety_tick(arlo_safety_t *s, uint32_t now_ms);

/* Enter/leave a sanctioned NVRAM commit/erase window (§4, C20 contract).
 * Only the NVRAM commit / NVM_ERASE integration paths may call this; the
 * window is bounded and feeds the WDT between rows (safety-v0 §2).
 * Non-zero suspends the loop_overrun detector and breaks any partial
 * missed-tick streak (a pre-blocker streak must not combine with
 * post-resume ticks to retroactively fault on a sanctioned blocker);
 * zero resumes and arms resume absorption: the next tick counts its gap
 * as a near-miss only and re-primes the time base, so the blocker gap
 * never counts as a missed tick. Near-miss accounting is never
 * suspended. Caller contract: the caller owns the flag and MUST resume
 * on EVERY return path of the sanctioned window (success, error, early
 * return alike) — a leaked suspend silently disarms the loop_overrun
 * detector for the rest of the boot, because arlo_safety_reset
 * deliberately leaves the suspend flag untouched (caller-owned state).
 * Repeated calls with the same value are no-ops. NULL module is a
 * no-op. */
void arlo_safety_set_suspend(arlo_safety_t *s, unsigned suspended);

/* Encoder sanity sample (§6): wheel is ARLO_SAFETY_WHEEL_LEFT/RIGHT,
 * delta is the per-tick i32 counter delta already computed with the
 * wrap-safe two's-complement rule (same rule as t_ms, as in odom.c),
 * dt_ms is the sample window. Returns the cps the caller must apply
 * this tick: cps = delta * 1000 / dt_ms when plausible (|cps| <=
 * ARLO_SAFETY_ENC_MAX_CPS, bound inclusive, computed in 64-bit so no
 * delta/dt combination overflows), otherwise the wheel's previous rate
 * (0 before the first plausible sample) with enc_spike_count++ and the
 * per-wheel consecutive-implausible run advanced; a run of
 * ARLO_SAFETY_ENC_FAULT_RUN raises encoder_implausible (active while
 * any wheel's run holds). dt_ms == 0 is treated as an implausible
 * sample (substitute + spike, no division). Unknown wheel or NULL
 * module returns 0 and records nothing. */
int32_t arlo_safety_enc_sample(arlo_safety_t *s, unsigned wheel, int32_t delta, uint32_t dt_ms);

/* §7 command-guard bookkeeping (C22). Detection is modectl-owned:
 * arlo_modectl_command applies the NaN/inf finiteness guard to the raw
 * wire bytes before the mode gate and emits the NACK(BAD_PAYLOAD) itself
 * (see arlo_modectl_reject_reason in modectl.h). Counting is
 * dispatcher-owned: the dispatcher calls this once per counted reject —
 * only when arlo_modectl_command returned ARLO_MODECTL_REJECTED and
 * arlo_modectl_reject_reason reported ARLO_MODECTL_REJECT_NONFINITE —
 * so malformed-body BAD_PAYLOADs and every other NACK never bump the
 * counter. The rejected command is untouched and cmd_age_ms is NOT
 * refreshed — a NaN-flooding host still times out at 2 s (S11). This
 * module only counts (cmd_reject_count++). NULL module is a no-op. */
void arlo_safety_cmd_reject(arlo_safety_t *s);

/* Take-and-clear the "mask changed" flag (see the mask_changed field):
 * returns 1 (once) after any active/latched mask change. NULL module
 * returns 0. */
unsigned arlo_safety_take_mask_changed(arlo_safety_t *s);

/* 1 while taxonomy code c is latched (the fw_fault condition modectl
 * mirrors: any latched fault forces IDLE and blocks mode entry). NULL
 * module or invalid code returns 0. */
unsigned arlo_safety_fault_latched(const arlo_safety_t *s, unsigned code);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_SAFETY_H */
