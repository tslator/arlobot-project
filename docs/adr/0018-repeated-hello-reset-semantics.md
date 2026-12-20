# ADR-0018 — Protocol amendment v0.4: repeated-HELLO reset semantics (new §2.2)

**Status:** Accepted (2026-12-20)
**Source:** independent architecture review of 2026-12-20 ("Repeated HELLO session
semantics are unresolved") · [arlobot-protocol-v0 §2, §2.2](../specs/arlobot-protocol-v0.md)
· evidence row [E26](../architecture/arlo-evidence.md) · change process
[ADR-0016](0016-spec-change-process.md)

## Context

The frozen protocol spec'd **control transfer** on a repeated `HELLO` (§2, C7:
control moves atomically to the client that most recently completed `HELLO`; other
clients get `NACK(BUSY)`), but never said what else a repeated `HELLO` resets. The
architecture set carried this gap as assumption **E26** (grade A). Without a ruling,
independent implementations could disagree about mode state, RAW watchdog state,
ESTOP/FAULT latches, telemetry configuration, outstanding command sequences, and
NVRAM commit state — exactly the areas where a wrong guess is a safety or
interoperability bug. The review recommended a stamped amendment before session code
is considered complete.

## Decision

Amend the protocol to **v0.4** with a new §2.2 defining repeated-`HELLO` semantics.
The ruling splits session state from board state: a repeated `HELLO` is a **control
handover, not a safety reset**.

1. **Forced IDLE.** If in PID or RAW, the MCU forces IDLE (zero PWM, relay off) —
   identical to the RAW-watchdog forced-IDLE path. The incoming controller does not
   know the robot's state; the board must not keep executing the previous
   controller's motion. One rule for all clients (no `host_id` comparison), same on
   hardware and sim.
2. **RAW watchdog disarmed** with the forced IDLE; late `RAW_MOTOR` from the old
   controller is rejected until RAW re-entry (consistent with safety S2).
3. **Safety latches survive.** `estop_latched`, latched `fw_fault`, and `nvm_error`
   are never cleared by `HELLO`; release paths remain `ESTOP_CLEAR`/`RESET`/power
   cycle. A session event must never release a safety latch.
4. **Config is board state.** Live `CFG_*` keys (incl. `telem.*`) are unchanged by
   `HELLO`; the B6 bridge heartbeat rule is untouched.
5. **Window/sequence reset.** `HELLO_ACK` frees the window-1 slot and flushes a
   partially received frame; the host `seq` counter is not reset; the MCU never
   re-ACKs the previous controller's commands.
6. **NVRAM commits are untouchable.** An in-flight `CFG_SAVE`/`CAL_WRITE_TABLE`
   completes with read-back verify and its ACK; `HELLO` is queued behind it and
   never aborts or rolls back a commit.
7. **Failed `HELLO` changes nothing** (major mismatch → `NACK(VERSION_MISMATCH)`).
8. **No new protocol surface.** All state a new controller needs is already
   observable via `STATUS`/`FAULT_GET`; ordering follows the existing
   ACK-then-act precedent (`RESET`/`NVM_ERASE`). §8 gains a v0.4 session
   conformance item so both test suites pin the behavior.

## Consequences

- E26 is promoted from assumption (A) to spec fact (F) in the evidence ledger; the
  architecture views (protocols, runtime, session diagram, maintenance notes) are
  updated in this change set per ADR-0016 rule 4.
- Session implementation (bridge + firmware session handler) is unblocked: the reset
  matrix is testable as written; the §8 v0.4 conformance item is the acceptance hook.
- Behavior change to flag for host tooling: a mid-drive re-`HELLO` (e.g. bridge
  restart) now deterministically drops the board to IDLE. This is intentional —
  link-loss rules already zero `cmd_vel` before a reconnect happens — but any
  workflow that expected a "silent re-handshake" must use `PING` instead.
- No framing, message, key, or error-code change: `protocol/spec.yaml` re-derives
  with only the §2.2 semantics note and the conformance item; codecs are unaffected.
