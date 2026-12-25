# ADR-0030 — Loop-health monitor: per-tick missed-tick counting and the suspend/resume contract

**Status:** Accepted (2026-12-25)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) · safety-v0 **Amendment C20** (§4, §9 S3/S4, §10) · [ADR-0029](0029-textual-operator-console.md) (numbering neighbor)

## Context

safety-v0 §4 introduced the `loop_overrun` suspend rule ("the detector is
suspended while a commit or an `NVM_ERASE` erase loop is in flight") with the
rationale: *"Without this rule a legitimate worst-case `CAL_WRITE_TABLE`
(≈ 200 ms) or `NVM_ERASE` (≈ 1.3 s) would falsely trip `fw_fault`."* That claim
is untrue as written. It only holds if a late tick contributes `gap / 20 ms`
missed ticks — the implemented detector (`arlo_safety_tick`, `firmware/core/safety.c`)
counts **one** missed tick per late tick regardless of how late it is, so a
single 200 ms gap is a missed-tick streak of 1 and cannot latch the fault alone.

The same ambiguity made three passages of the spec contradict each other:

- §4: "**Missed tick:** control-task tick delta > 20. **5 consecutive missed
  (= 100 ms)** → `fw_fault(loop_overrun)`" — silent on whether one long gap
  counts as one missed tick or many.
- §9 S3: "Block sim loop 150 ms → near-miss counter++; no fault" — true under
  per-tick counting (streak 1), false under gap/20 counting (streak 7).
- §9 S4: "Block control task > 100 ms → `fw_fault(loop_overrun)`" — the mirror
  image: false under per-tick counting for a *single* block, true only for
  **sustained** starvation. The smoke test injects S4 as 6 consecutive 25 ms
  per-tick blocks (`ARLO_SIM_LOOP_BLOCK_TICKS=6`), i.e. ≥ 5 consecutive late
  ticks, ~150 ms total — not one > 100 ms block.

The consistent reading is the implemented one: **per-tick counting**, and S4
means sustained starvation (5 consecutive late ticks), not a single block.

The suspend rule is still required even though a single sanctioned blocker
cannot latch the fault alone: unsuspended, a commit gap contributes one missed
tick to the streak — enough to complete a streak already at 4 from preceding
late ticks — and a pre-blocker partial streak could combine with post-resume
ticks to fault retroactively across a sanctioned window.

## Decision

Amend safety-v0 (stamped **C20**, per ADR-0016) to state the detector contract
explicitly. No firmware behavior changes; the amendment codifies the
implemented semantics.

1. **Per-tick counting.** A control-task tick delta > 20 ms counts as exactly
   **one** missed tick, no matter how late the tick is; the detector never
   divides the gap by the tick period. `loop_overrun` latches at 5 consecutive
   missed ticks (100 ms of consecutive late ticks); a delta ≤ 20 ms resets the
   streak. A single block of any duration is streak 1 and cannot latch alone.
2. **Suspend/resume contract around sanctioned blockers.** During an in-flight
   NVRAM commit or `NVM_ERASE` erase loop the `loop_overrun` detector is
   suspended, and:
   - entering suspension **breaks any partial missed-tick streak** (a
     pre-blocker streak cannot combine with post-resume ticks);
   - during suspension the **near-miss counters still increment** for
     visibility (gap > 50 ms), unchanged from the original rule;
   - on **resume**, the blocker gap is **absorbed**: it counts as a near-miss
     only and re-primes the detector time base, so a sanctioned commit/erase
     window can **never contribute a missed tick** — not before the block, not
     across it, not after it.
3. **Watchdog expectations are unchanged.** The §2 WDT rules (adapter feeds
   gated on control-task liveness; commit/erase feed between rows so every WDT
   gap ≤ 20 ms ≪ 200 ms) are independent of the loop-health monitor;
   suspending the monitor never changes what the WDT sees.
4. **S3/S4 wording corrected to match.** S3 = a **single** block (150 ms):
   near-miss counter++, streak 1, no fault. S4 = **sustained** starvation:
   ≥ 5 consecutive late ticks (the smoke injects 6 × 25 ms per-tick blocks via
   `ARLO_SIM_LOOP_BLOCK_TICKS`), then `fw_fault(loop_overrun)` → forced IDLE.

## Consequences

- The §4 rationale is replaced with the true one: the suspend rule protects
  streak accounting (partial streaks and resume absorption), not a
  single-gap latch that never existed under the implemented counting.
- S4's smoke model (6 × 25 ms via `ARLO_SIM_LOOP_BLOCK_TICKS`) is now the
  spec's normative example; a test that blocks the loop once for > 100 ms and
  expects a fault would contradict the spec and must inject sustained
  starvation instead.
- The integration that enters/leaves the suspend window must preserve resume
  absorption (the blocker gap must not reach the streak counter as a missed
  tick); `test_suspend_behavior` in `firmware/test/test_safety.c` pins the
  detector-side behavior (S17/S18).
- §10's frozen-decision line is re-worded from "5×20 ms" to the per-tick rule
  so the decisions-of-record list cannot be read under the gap/20 misreading.
- No protocol, format, or firmware-behavior change; `protocol/spec.yaml` is
  unaffected (nothing in this contract is wire-visible beyond the existing
  `FAULT` counters).
