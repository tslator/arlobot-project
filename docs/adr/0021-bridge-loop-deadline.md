# ADR-0021 — Plan amendment C15: bridge loop deadline pinned to 200 ms (non-configurable)

**Status:** Accepted (2026-12-20)
**Source:** independent architecture review follow-up of 2026-12-20 ("pin a
numeric bridge-loop deadline; it should not be implementation discretion") ·
[repo-plan-v0 §7.1](../specs/repo-plan-v0.md) · evidence row
[E137](../architecture/arlo-evidence.md) · change process
[ADR-0016](0016-spec-change-process.md) · supersedes the unquantified deadline
clause of [ADR-0020](0020-bridge-session-link-rules.md) decision 7

## Context

Amendment C14's overload/liveness rule (plan §7.1) made the bridge fail-safe on
its own loop overrun — "zeroes `cmd_vel` and marks stale" — but left the
deadline itself unquantified. The review flagged that a safety-adjacent timeout
left to implementation discretion is exactly the pattern the safety doc
tightened elsewhere: the configurable RAW watchdog was clamped to [50, 500] ms
because an operator had been able to stretch a safety timeout 10× past its
design value (safety §2). A bridge whose loop deadline is guessed could
self-report healthy behavior long after its loop wedged.

## Decision

Amend the repo plan to **C15**, pinning in §7.1:

1. **Value: 200 ms, non-configurable.** Same design value as the frozen RAW
   watchdog (safety §2), inside the [50, 500] ms safe-stop envelope used across
   the plan family (500 ms link-loss detector, 500 ms save-ACK budget), and
   comfortably below the 500 ms link-loss detector so a stall self-reports
   before any external detector could be blamed.
2. **Stall-safe check rule.** The deadline is checked at the **start of each
   loop iteration** against the previous iteration's wall time — a stalled loop
   cannot run its own timer, so the check rides the recovery path rather than
   pretending to preempt the stall.
3. **Violation behavior (unchanged in kind, now testable):** zero `cmd_vel`
   once, mark status stale, and do not resume forwarding until the link-loss
   recovery path has run (protocol §3.2 reconnect rules — no replay of
   buffered `cmd_vel`). Same observable state as link loss.
4. **Contract test T9** added to the §7.1 table and B2 acceptance: inject a
   250 ms stall into the bridge loop → next iteration zeroes `cmd_vel` and sets
   `status.stale=true`; forwarding resumes only via the recovery path.

## Consequences

- New evidence row [E137] (F); E136's fail-safe clause now has a numeric
  anchor. No protocol change: the deadline is host-side and lives entirely in
  plan §7.1.
- The bridge implementation must measure per-iteration wall time — no new
  thread or timer is required, and the rule degrades honestly under stalls
  (detection happens on recovery, which is when forwarding must be blocked
  anyway).
- Non-configurable by design: there is no `telem.*`-style key; a slower loop
  than 200 ms of sustained iteration time is a defect to fix, not a knob to
  turn.
