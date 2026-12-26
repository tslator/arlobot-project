# ADR-0040 — NVRAM seq exhaustion: pre-write commit rejection at 0xFFFFFFFE; no boot fault

**Status:** Accepted (2026-12-26)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
nvram-blob-v0 **Amendment A7** (§3 note, §4 step 3, §5, §10, T20) ·
[ADR-0035](0035-nvram-commit-verify-durability-scope.md) (A3: step-5 byte-exact
verify — the check that turns today's exhaustion write into a visible failure) ·
[ADR-0036](0036-nvram-commit-abort-on-read-failure.md) (A4: the "abort before any
write" pattern this guard mirrors) ·
[ADR-0037](0037-nvram-boot-classification-read-failure.md) (A6: the most recent
§5 fault-lifecycle change, which this ADR leaves unchanged) ·
beads: arlobot-9kt (parent), arlobot-9kt.1 (this decision), arlobot-9kt.2
(core guard), arlobot-9kt.3 (boundary tests)

## Context

`commit_blob()` (`firmware/core/nvmcore.c`) derives `new_seq = best_seq + 1`
(§4 step 3) with **no bound check**. When the highest VALID seq of a blob is
`0xFFFFFFFE`, the derived seq is `0xFFFFFFFF` — a value §5 reserves (slot
VALIDity requires `seq ∉ {0x00000000, 0xFFFFFFFF}`). Today the commit
faithfully writes that record, and the A3 read-back verification then rejects
it (the freshly written slot classifies INVALID on the reserved seq). The
consequences compound:

- The **target slot — previously the other VALID copy — has been overwritten
  with an INVALID record**: every rejected save destroys the backup copy.
- Every later save derives the same `new_seq` and repeats the sequence:
  **permanent per-blob write lockout**.
- After a reboot the failure is **invisible**: the untouched slot is still
  VALID (seq `0xFFFFFFFE`), the blob classifies VALID, the fault clears. The
  robot looks healthy and can never save again until someone notices.

The condition is practically unreachable at human save rates (§3 already
states 2^32 saves is unreachable and pins "no wrap handling"), but the failure
mode is silent and self-amplifying, and the guard is nearly free — so the
contract must be pinned before the core guard (arlobot-9kt.2) and boundary
tests (arlobot-9kt.3) implement it.

Numbering note: A3/A4 and ADR-0030/0031 were reserved by arlobot-54n.1/.2 and
honored (A5 took [ADR-0033](0033-reset-nvm-erase-contracts.md), A6 took
[ADR-0037](0037-nvram-boot-classification-read-failure.md)). At execution time
of this change the spec header's latest amendment is **A6** and ADR files
exist through **0039**; this amendment takes **A7** and this ADR takes the
next free number, **0040**.

## Decision

### 1. §4: exhaustion pre-write rejection (Amendment A7)

Stamped into nvram-blob-v0 §4 step 3:

> If `max(valid seq) == 0xFFFFFFFE`, the derived seq would be the reserved
> `0xFFFFFFFF` (§5 excludes it from VALID), so the commit is rejected **before
> any write** — no row is erased or programmed; only step 2's read-only
> classification has touched the medium. Set this blob's fault, clear the
> in-flight commit flag, `NACK(NVM_ERROR)`. Recovery requires `NVM_ERASE`
> (erases **both** blobs — no per-blob erase in v0 — FACTORY reboot, seq
> restarts at 1).

Notes on the wording:

- **"Before any write" is the hard ordering** (same pattern as A4): the guard
  is evaluated during seq derivation, after the read-only classification of
  step 2. Classification *reads* necessarily precede the decision — knowing
  `max(valid seq)` requires reading the headers — but no erase or program may
  occur on the rejected path, so the medium is untouched by construction.
- **Fault + `NACK(NVM_ERROR)` + cleared in-flight flag** mirror the A4 abort
  arm: exactly one response, surfaced via `STATUS.nvm_error`, mode entry into
  PID/RAW gated as usual (protocol §5.2).
- **Recovery is `NVM_ERASE` only.** Because no commit of the exhausted blob
  can ever succeed again, the exhaustion-set fault cannot be cleared by the
  normal "successful commit of that blob" route; the seq space resets only at
  FACTORY. This is stated in the §5 lifecycle text.

### 2. §5: boot does NOT set the fault on a VALID max-seq slot

The explicit call (not slipped in): when the highest-seq VALID slot has
`seq == 0xFFFFFFFE`, boot loads it normally and **does not set the blob
fault**. Rationale:

- The blob is VALID and trustworthy — `nvm_error` means "persisted state or
  the medium is suspect", and neither is true here. Only *saving* is blocked.
- A boot-set fault would be **unclearable except by `NVM_ERASE`**, which
  destroys both blobs' good data: it would convert "cannot save" into
  "cannot drive" (PID/RAW entry is `NACK(NVM_ERROR)` while `nvm_error` is
  set) with no recovery short of data loss.
- §5's boot fault lifecycle stays as frozen: boot faults arise only from
  INVALID classifications and classification read failures (A6). This ADR
  deliberately does **not** widen that set.
- The condition is practically unreachable (§3); when it does occur it
  surfaces deterministically and loudly at the **first save attempt** via
  decision 1.

Consequence owned: once a save attempt hits the §4 guard, the blob fault is
set and no later commit can clear it, so the robot is mode-blocked until
`NVM_ERASE`. The boot decision defers that state to the first save attempt
instead of imposing it at every boot of a save-blocked-but-drivable robot.

### 3. Host indistinguishability (stated, accepted)

The host protocol **cannot distinguish seq exhaustion from a simultaneous
media failure**: seq is not exposed anywhere in the protocol, and both
conditions surface identically — `NACK(NVM_ERROR)` and the shared
`STATUS.nvm_error` bit (no dedicated NACK code, no per-blob detail). Accepted
for v0; a future protocol amendment that exposes seq or a per-blob reason
code would revisit this.

## Rejected alternatives

- **Boot sets `nvm_error` on a VALID max-seq slot** — changes the §5 fault
  lifecycle (boot faults today arise only from INVALID blobs / read
  failures), blocks PID/RAW entry for a save-blocked-but-drivable robot, and
  the fault is unclearable except by wiping both blobs. Rejected per
  decision 2.
- **Expose seq in STATUS or add a dedicated NACK code** — a protocol change;
  v0 protocol is frozen and the indistinguishability is accepted (decision 3).
- **Silently wrap or rewrite the seq** — violates the frozen seq semantics
  (§3: plain u32 `>`, no wrap handling); a wrapped low seq would lose to the
  existing high-seq slot and resurrect stale data, or require rewriting the
  surviving slot mid-commit, breaking the "never erase the only VALID copy"
  invariant. Rejected.
- **Per-blob erase as the recovery lever** — v0 has no per-blob erase;
  `NVM_ERASE`'s full-region wipe is the frozen recovery instrument (§4).
  Adding per-blob erase is its own future amendment, not a side effect.
- **Skip the guard and rely on verify rejection (status quo)** — the defect:
  verify rejection happens *after* the backup copy is destroyed, repeats
  forever, and is invisible after reboot. Rejected.

## Consequences

- nvram-blob-v0 carries the **A7** header stamp, the §3 cross-reference, the
  §4 step-3 guard, the §5 boot decision + lifecycle note, the §10
  `NVM_ERASE` recovery mention, test **T20**, and the footer decision line.
  No format, size, or protocol change.
- Derived docs updated in the same change set: `docs/architecture/arlo-nvram.md`
  (seq row, commit steps, boot section) and the ADR index in `docs/README.md`.
- `protocol/spec.yaml` is unaffected — it cites only nvram-blob-v0 §3 (CRC
  pinning), which this amendment does not change; `NACK(NVM_ERROR)` and
  `STATUS.nvm_error` bit3 already exist.
- Firmware follow-ups (separate beads): the core guard in
  `nvmcore.c commit_blob()` (arlobot-9kt.2) and boundary tests around
  `0xFFFFFFFE`/`0xFFFFFFFF` (arlobot-9kt.3), including the zero-write
  assertion (no `write_rows`/`erase_rows` call on the rejected path).
- Operators/host integrations should treat a persistent `NVM_ERROR` that
  survives reboot-then-save-retry as a candidate exhaustion state (indistinguishable
  from media failure per decision 3); `NVM_ERASE` is the only recovery.
