# ADR-0034 — Synchronous dispatcher stands: mid-commit RESET/NVM_ERASE deferral is structural (option c)

**Status:** Accepted (2026-12-25)
**Related:** [ADR-0016](0016-spec-change-process.md) (decision-record process) ·
[ADR-0033](0033-reset-nvm-erase-contracts.md) (spec-side resolution — safety-v0
**C21**, nvram-blob **A5**; this ADR records the dispatcher architecture it
confirms) · [ADR-0030](0030-loop-health-suspend-resume.md) (suspend/resume
contract) · [ADR-0031](0031-nvm-erase-wdt-feed-hook.md) (core row loop + feed
hook + handler sequence) · safety-v0 §3/§4 C21, §9 S17/S19 · nvram-blob §4
req. 7 A5, T16 · beads: arlobot-e3z.6 (this decision), arlobot-5l1
(implementation)

## Context

The spec conflict (safety-v0 S17 `RESET` mid-commit → `NACK(BUSY)` vs
nvram-blob §4 req. 7 / T16 defer) was resolved by ADR-0033 in favor of
**deferral**: a `RESET`/`NVM_ERASE` frame arriving while an NVRAM commit is in
flight is queued and answered after the commit returns — exactly one response
per frame, in arrival order — and `NACK(BUSY)` stays reserved for reentrant
save commits (nvram-blob §4 step 6). This ADR records the **dispatcher
architecture** that implements it, per the three options arlobot-e3z.6 put on
the table:

- **(a)** a per-row link-service callback inside the commit loop that drains
  and answers the link between rows (would let `RESET` be answered *inside*
  the commit window);
- **(b)** chunked commit spread across control ticks;
- **(c)** keep the synchronous dispatcher; deferral is emergent.

Grounding in the implemented sim dispatcher (`firmware/adapters/sim/main.c`):

- The superloop reads socket bytes and calls `arlo_framing_feed`; each
  decoded frame is dispatched **synchronously** through `framing_frame_sink`
  → session gate → class dispatcher, in strict arrival order.
- The commit sites (`handle_cal_frame`, `handle_config_frame`) wrap the one
  blocking `arlo_nvm_commit_*` call in `arlo_safety_set_suspend(1/0)`
  (ADR-0030 integration). While the commit blocks, **no socket read happens**:
  wire frames wait in the OS socket buffer and the framing RX path, and are
  dispatched in arrival order the moment the commit handler returns.
- `arlo_session_ack_scope` already classifies `RESET`/`NVM_ERASE` as ACKED, so
  they reach the dispatcher as `UNHANDLED` and currently fall through to the
  "no dispatcher yet" drop — the gap arlobot-5l1 fills.
- TX is **buffered**: `session_tx_sink` appends encoded replies to `sim.tx`;
  `tx_flush` writes them to the socket only after `arlo_framing_feed` returns
  (and at explicit sites). A simulated reboot that skips `tx_flush` would
  discard a just-ACKed reply — the sim analogue of the C21 UART TX-drain rule.
- The PSoC adapter will have the same shape: one superloop, blocking commit,
  no reentrant link service inside the commit window.

## Decision

**Option (c): the synchronous dispatcher stands.** No per-row link-service
callback, no chunked commit. The deferral is **structural** — the existing RX
path *is* the queue — and requires no new mechanism:

1. **The commit stays a single blocking call** inside the frame handler, with
   the suspend window wrapping exactly the commit call
   (`set_suspend(1)` → commit → `set_suspend(0)` before any result branch),
   unchanged from the landed ADR-0030 integration.
2. **The commit/erase loop stays link-blind.** The ADR-0031 per-row `feed`
   hook feeds the watchdog and nothing else — it must never read, drain, or
   answer the link.
3. **Frames arriving during a commit are dispatched from the RX path in
   arrival order after the commit handler returns** — after the commit's own
   ACK/NACK is emitted and after `set_suspend(0)`. Each received frame gets
   exactly one response (protocol §3.4).
4. **`RESET`/`NVM_ERASE` handlers contain no deferral logic.** By the time a
   handler runs, any in-flight commit has already returned — "deferred" is a
   property of dispatch order, not a handler feature. The handlers are a
   system-class branch in `framing_frame_sink` following the ADR-0031
   sequence (magic check → ACK → TX flush → act).

## Rejected alternatives

- **(a) Per-row link-service callback — rejected.**
  1. ADR-0033 removed its entire purpose: under deferral there is **no
     response that must be emitted inside the commit window** — the honest
     mid-commit answer is "wait", which the synchronous dispatcher delivers
     for free. Option (a) existed only to make the now-rejected
     `NACK(BUSY)` emittable on time.
  2. It reopens the reentrancy hazard ADR-0033 rejected reject-and-retry for:
     answering frames inside the commit loop re-enters the dispatcher (and
     session state — window-1 pending slot, buffered TX, mode FSM) inside the
     exact window nvram-blob §4 req. 7 protects. `nvm.busy` guards the commit
     core, not the dispatcher.
  3. It makes the commit window **unbounded**: each serviced frame can trigger
     arbitrary command work between row writes, eroding the ≤ 20 ms inter-feed
     WDT bound (safety-v0 §2) that ADR-0031 established *by construction*.
     The `feed` hook was deliberately kept minimal for exactly this reason.
  4. The PSoC adapter would have to replicate the callback under real
     interrupt/superloop constraints for zero protocol benefit.
- **(b) Chunked commit across ticks — rejected (unchanged).** Contradicts the
  frozen B10 blocking-commit model (safety-v0 §4 B10, nvram-blob §1 B10 note):
  the EEPROM API is blocking and the spec family froze "the commit runs to
  completion in one superloop iteration; motors hold last PWM; the overrun
  monitor suspends for the sanctioned window". Chunking would also spread the
  §4 A/B ping-pong sequence ("never erase the only VALID copy" invariant,
  step-2 target selection, read-back verify) across tick boundaries — a new
  tearing surface the frozen design deliberately avoids.

## Consequences

- **Worst-case deferral latency:** a mid-commit `RESET` waits at most the
  remainder of the commit — ≤ ~250 ms (10 rows × 20 ms max + fast verify),
  the same bounded budget as the accepted C6 `ESTOP` deferral. The escape-
  hatch trustworthiness of `RESET` is preserved: the only thing that can
  delay it is a *bounded, progressing, sanctioned* blocker; the wedged-loop
  case the hatch exists for delays nothing, because only a commit that keeps
  making row progress can finish and dispatch. The C21 TX-drain rule closes
  the host-visible loop: the deferred `RESET` ACK is fully transmitted before
  the reset acts, so the host always receives exactly one response per frame
  it sent (a host whose 100 ms timeout fired earlier simply sees the late
  ACK, or the reboot, or both frames answered in order).
- **Host-visible ordering contract (testable):** save ACK/NACK first, then
  the deferred `RESET` ACK, then the reboot — never a `BUSY` for
  `RESET`/`NVM_ERASE` (safety-v0 S17 as amended, nvram-blob T16).
- **No new queue structure:** the OS socket buffer + `arlo_framing` RX buffer
  is the queue; it is bounded (`SIM_RX_MAX`, socket buffers) and drained every
  superloop iteration, so it cannot grow unboundedly.
- **Suspend accounting stays exact:** the deferred frames are dispatched
  *after* `set_suspend(0)`, so the C20 resume-gap absorption covers the
  commit gap exactly once and the deferred handler's own (trivial) work is
  outside the sanctioned window. `NVM_ERASE`'s erase loop opens its own
  suspend window when its handler runs.
- `protocol/spec.yaml` is unaffected: no wire surface changes.

## Implementation follow-up (arlobot-5l1)

1. **System-class branch in `framing_frame_sink`** for `RESET` (0x08) and
   `NVM_ERASE` (0x09), placed with the FAULT_GET / config-class / cal-class
   branches, before the modectl routing (they arrive `UNHANDLED` from the
   session, which already applied the pre-HELLO and controlling-client gates
   and occupied the window-1 slot).
2. **`RESET` handler:** decode body; magic `0xDEADBEEF` else
   `NACK(BAD_PAYLOAD)` with no effect (safety-v0 §7 C21 precedence — session
   gates already ran). Valid → `emit_ack` → **`tx_flush(&sim)`** (the sim's
   C21 TX-drain: the ACK sits in the buffered `sim.tx` and would otherwise be
   discarded by the reboot) → simulated command reboot (reuse the
   `sim_boot_reset` path with a command-reset cause, not `wdt_reset`).
3. **`NVM_ERASE` handler:** magic `0xC0FFEE00` else `NACK(BAD_PAYLOAD)`.
   Valid → `emit_ack` → **`tx_flush(&sim)`** → force IDLE (modectl forced-
   IDLE path) → `set_suspend(1)` → `arlo_nvm_erase_all` (per-row feed per
   ADR-0031; per-row result check per C21) → on any row failure write the
   `.noinit` erase-fault marker → `set_suspend(0)` → **reboot anyway**
   (safety-v0 §4 C21, nvram-blob §4 A5).
4. **Deferral needs no code:** do not add link reads inside the commit/erase
   loops or the `feed` hook. Frames queued during a commit are dispatched by
   the existing RX path in arrival order; each dispatched frame owes exactly
   one ACK/NACK (the window-1 slot is overwritten by the next ACKed command —
   it does not gate dispatch).
5. **Wire tests** (S17 amended / S19 / T18 / T19): `RESET` mid-commit (row
   delay 20 ms) → exactly two responses in order — save ACK, then `RESET`
   ACK — then reboot, and **no** `NACK(BUSY)`; erase-failure injection → ACK
   is the only response, reboot still happens, boot latches
   `fw_fault(nvm_erase_failed)` + §5 classification; magic-invalid →
   `NACK(BAD_PAYLOAD)`, no effect.
