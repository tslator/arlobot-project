# ADR-0033 — RESET/NVM_ERASE contracts: mid-commit deferral, post-ACK erase failure, magic rejection, TX drain

**Status:** Accepted (2026-12-25)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
safety-v0 **Amendment C21** (§3, §4, §5, §7, §9 S17/S19, §10) ·
nvram-blob-v0 **Amendment A5** (§4 req. 7, §4 `NVM_ERASE`, §10, T16/T18/T19) ·
[ADR-0030](0030-loop-health-suspend-resume.md) (suspend/resume contract) ·
[ADR-0031](0031-nvm-erase-wdt-feed-hook.md) (erase loop shape and handler sequence) ·
beads: arlobot-cnf (this decision), arlobot-5l1 (handlers), arlobot-e3z.6 (dispatcher architecture)

## Context

Four open RESET/NVM_ERASE contract questions were found while assessing the
handler bead (arlobot-5l1):

1. **Substantive conflict on the mid-commit `RESET` response.** safety-v0 §3
   ("Exception: while an NVRAM commit is in flight, `RESET` is `NACK(BUSY)`")
   and §9 S17 require **reject-and-retry**, while nvram-blob §4 req. 7
   ("`RESET`/`NVM_ERASE` handling never preempts an in-flight commit") and
   T16 ("`RESET` command **deferred** while commit in flight") describe
   **accept-and-defer**. Both rest on the same rationale — the datasheet
   reset-during-write prohibition — so the guard is not in dispute; only the
   response is. The `NVM_ERASE` mid-commit response was specified nowhere.
2. **Post-ACK erase failure was unspecified.** The frozen order is
   ACK → force IDLE → erase → reboot (nvram-blob §4, safety-v0 §4 A4), so any
   failure discovered during the erase occurs **after** the only permitted
   response; a `NACK(NVM_ERROR)` after the ACK is impossible (window-1, one
   response per command). The sim port `nvm_file_erase_rows`
   (`firmware/adapters/sim/nvm_file.c`) can fail mid-loop and leave rows
   partially erased; a PSoC row erase can fail or not stick just as well.
3. **Magic-mismatch / malformed-body rejection was unspecified** for all seven
   magic-bearing commands (`RESET`, `NVM_ERASE`, `ESTOP_CLEAR`, `CAL_CLEAR`,
   `CFG_SAVE`, `CFG_LOAD`, `CFG_CLEAR`). Every implementation uniformly answers
   `NACK(BAD_PAYLOAD)` with no effect, but no frozen doc says so, and the
   precedence against the pre-HELLO gate (`NACK(NOT_READY)`, protocol §2) and
   the non-controlling-client gate (`NACK(BUSY)`, protocol §2 C7) was unstated.
4. **"ACK, then reboot" did not state that the ACK must be fully transmitted.**
   On PSoC, resetting while the UART TX FIFO still holds the ACK bytes loses
   the response. Invisible in the sim (synchronous writes), binding on hardware.

Architectural grounding: the dispatcher is **synchronous** (arlobot-e3z.6).
The commit is one blocking call inside the frame handler
(`arlo_nvm_commit_cal`/`arlo_nvm_commit_config` wrapped by
`arlo_safety_set_suspend` in `adapters/sim/main.c`); wire frames arriving
during the commit are buffered by the framing layer and are first dispatchable
after the commit returns. No handler can honestly answer *any* frame "mid-"
commit — this is a consequence of the frozen B10 blocking-commit model, not an
implementation shortcut.

## Decision

### 1. Mid-commit `RESET`/`NVM_ERASE`: **defer** (nvram-blob wins; safety-v0 corrected)

A `RESET` or `NVM_ERASE` frame arriving while an NVRAM commit is in flight is
**accepted and deferred**: it is queued and handled after the commit returns —
exactly one response per received frame, in arrival order, after the commit's
own ACK/NACK — then its action runs (deferred `RESET`: ACK → TX drain →
reboot; deferred `NVM_ERASE`: ACK → force IDLE → erase → reboot).
`NACK(BUSY)` is **not** the mid-commit response for these commands; it stays
reserved for reentrant save commits (nvram-blob §4 step 6, unchanged).
`NVM_ERASE` gets the same rule — it was previously unspecified.

Rationale:

- **Reject-and-retry is not honestly emittable.** Under the frozen B10
  blocking-commit model the dispatcher cannot answer inside the commit window;
  by the time it *can* emit the `NACK(BUSY)`, the commit has completed, the
  device is not busy, and the truthful response is ACK-and-act. Keeping S17
  would require a per-row link-service callback inside the safety-critical
  commit loop (arlobot-e3z.6 option (a)) — reentrancy risk inside the exact
  window req. 7 protects — to produce a response the architecture cannot time
  correctly.
- **Deferral is already the doc family's pattern.** nvram-blob §4 req. 7 and
  T16 say "defer"; protocol §2.2 queues `HELLO` behind an in-flight commit;
  safety-v0 C6 defers `ESTOP` to commit completion as an accepted bounded
  risk. A deferred `RESET` waits ≤ ~250 ms (the bounded commit budget) — the
  same magnitude as the accepted C6 deferral. The escape-hatch role of `RESET`
  is preserved: the only thing that can delay it is a bounded, sanctioned
  blocker.
- This confirms **option (c)** of arlobot-e3z.6 as the spec-side resolution:
  the dispatcher stays synchronous; no per-row link service is added.

### 2. Post-ACK erase failure: marker + reboot anyway + boot classification

Because the frozen ACK → force IDLE → erase → reboot order cannot change, the
failure contract is:

- The erase loop **checks each row result** — the port's status where it
  reports one; otherwise a read-back that the row reads all-`0x00` — and stops
  at the first failed row (consistent with ADR-0031's row loop).
- On failure it writes an **erase-fault marker** to a `.noinit` RAM word (the
  same channel as the hard-fault marker, safety-v0 §2) and **proceeds to
  reboot anyway**. No post-ACK wire response is attempted. IDLE is already
  forced, and boot re-validation is the safe recovery state; holding the robot
  in a half-erased live state or skipping the reboot is rejected.
- At boot the marker latches a new `fw_fault` code **6 `nvm_erase_failed`**
  (safety-v0 §5; carried by the existing STATUS bit9 and `FAULT` frame — no
  new wire surface), and normal nvram-blob §5 classification reports the torn
  region: erased header → ERASED (payload residue ignored, §5), untouched slot
  → old VALID data restored, torn slot → INVALID → blob fault → `nvm_error`.
- The host learns after re-HELLO via `STATUS` bit9 (and bit3 where the
  classification produced a blob fault) and the event-driven `FAULT` frame,
  and recovers by `RESET` (clears the latch, as for every `fw_fault`) then
  re-issuing `NVM_ERASE` or accepting the boot-classified state.
- Frames arriving during the erase window go **unanswered**: the reboot
  follows and the host re-HELLOes (the host already must tolerate ~2 s offline
  per nvram-blob §4).

Rejected alternatives: *abort erase, no reboot* (leaves a half-erased live
state with no recovery trigger); *report via blob fault only* (conflicts with
the §5 FACTORY-no-fault rule when both headers happened to be erased, and
cannot distinguish "clean FACTORY" from "erase died early"; `nvm_error` is
strictly blob validity). The `.noinit` marker survives the same warm-reset
class the hard-fault marker already relies on (§2).

### 3. Magic-mismatch / malformed-body rejection rule (codifies uniform behavior)

For all seven magic-bearing commands: a magic mismatch or malformed body (wrong
body length) → `NACK(BAD_PAYLOAD)` with **no effect** — no state change, no
RAM change, no NVRAM touch, no reboot. Fixed precedence:

1. pre-HELLO gate → `NACK(NOT_READY)` (protocol §2),
2. non-controlling-client gate → `NACK(BUSY)` (protocol §2, C7),
3. **magic/body check → `NACK(BAD_PAYLOAD)`** (this rule),
4. command state gates (e.g. `CFG_LOAD` on an INVALID blob →
   `NACK(NVM_ERROR)`).

Recorded here and stamped per owning doc: safety-v0 §7 covers `RESET`,
`NVM_ERASE`, `ESTOP_CLEAR`; nvram-blob §10 covers `CFG_SAVE`, `CFG_LOAD`,
`CFG_CLEAR`, `CAL_CLEAR`. The protocol spec (which owns the command tables)
should mirror the rule in a follow-up amendment; that is out of scope here.

### 4. TX drain before reset acts

"ACK, then reboot" (`RESET` and `NVM_ERASE`) means the ACK is **fully
transmitted** — the adapter drains/flushes the UART TX FIFO — before the reset
acts. Editorial for the sim (synchronous writes), binding for the PSoC
adapter. Stamped in safety-v0 §3 and nvram-blob §4.

## Consequences

- **arlobot-e3z.6** can record option (c): the synchronous dispatcher stands;
  no per-row link-service callback; `BUSY` remains reentrant-save-only.
- **arlobot-5l1** handler expectations are now pinned: mid-commit `RESET`/
  `NVM_ERASE` tests assert **deferral** (one ACK after the commit's response,
  then act) — not `NACK(BUSY)`; erase-failure tests follow S19/T18 (marker →
  reboot → boot `fw_fault(nvm_erase_failed)` + §5 classification); magic tests
  follow T19 with the gate precedence above.
- safety-v0 §9 S17's `NACK(BUSY)` clause is corrected (behavioral amendment);
  S19 and nvram T18/T19 are new test rows. §10's frozen-decision line is
  re-worded so the decisions-of-record list cannot be read under the old
  reject rule.
- `fw_fault` code 6 is additive inside the existing `FAULT`/STATUS surface —
  no protocol change, no `protocol/spec.yaml` impact beyond the mirror noted
  in decision 3.
- Numbering: safety-v0 takes **C21** (next free after C20). nvram-blob takes
  **A5**: beads arlobot-54n.1/.2 informally reserved A3/A4 but had not
  executed at amendment time; taking A5 leaves their reservations intact and
  requires no renumbering. A follow-up bead owns ADR-0034.
