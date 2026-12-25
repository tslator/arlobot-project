# ADR-0037 — NVRAM boot classification read failure sets the blob fault

**Status:** Accepted (2026-12-25)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
nvram-blob-v0 **Amendment A6** (§5) ·
[ADR-0036](0036-nvram-commit-abort-on-read-failure.md) (companion A4: commit-side
classification read-failure abort — explicitly deferred this decision to here) ·
[ADR-0035](0035-nvram-commit-verify-durability-scope.md) (A3: step-5 byte-exact
verify) ·
beads: arlobot-54n.10 (this decision), arlobot-54n.2 (A4, which named this as the
boot-side open question) ·
plan: `nvram-commit-verify-plan.md` (boot-side read-failure swallow finding)

## Context

`classify_slot()` maps a failed `ops.read` — header row **or** payload — to
`SLOT_INVALID`, because §5's per-slot state machine has only ERASED / VALID /
INVALID and a failed read is not evidence of invalidity. A4 (ADR-0036) fixed
this for the **commit** path (abort before any write, consult the `read_ok`
out-flag), but explicitly left boot classification unchanged:

> Boot classification (§5) has a related but distinct problem — when one slot's
> read fails and the other is VALID, `derive_blob` silently selects the
> readable slot and clears the fault, swallowing the degraded medium.

The defect at boot: slot A's classification read fails (transient or
persistent), slot B classifies VALID. `derive_blob` takes the ≥1-VALID branch,
loads B's image, and — on the fresh (boot) path — **clears the fault**. The
robot boots fully "green": `STATUS.nvm_error` is clear, mode entry proceeds,
and nothing ever reports that half the A/B pair could not be read. If B later
proves damaged, the redundancy that A/B ping-pong exists to provide was
already gone. This contradicts the spec's fault model, whose whole purpose is
to surface storage degradation to the host (`nvm_error` gates PID/RAW entry).

Two facts bound the decision:

- **PSoC read-failure likelihood is unverified.** The PSoC5 adapter does not
  exist yet (F2 pending), so whether real emulated-EEPROM reads can fail is an
  F2/F4 evidence item. The guard is **defensive against the port's `bool`
  return contract**, which admits failure; the sim's `pread` can fail too, and
  the test rig can inject failures. The fix must not claim real-world failure
  rates.
- **§5 has no READ_ERROR slot state**, so any boot-side fix must either add
  one (state-machine change) or express the signal through the existing fault
  mechanism.

Numbering note: the originating bead text called this "A5 candidate", but A5
was taken by [ADR-0033](0033-reset-nvm-erase-contracts.md) before execution
(same reservation collision pattern A5 itself documented). This amendment
takes **A6**; the ADR takes the next free number, **0037** (0030–0036 taken).

## Decision

### Boot treats a classification read failure as a fault condition (Amendment A6)

Stamped into nvram-blob-v0 §5:

> A failed slot read (header row **or** payload) is a fault condition, not
> evidence of invalidity. The failed slot is reported **INVALID** — no
> READ_ERROR slot state is added — but the blob fault is **set even when the
> other slot is VALID** and its image loads normally: the degraded medium
> surfaces via `STATUS.nvm_error` instead of being silently swallowed. The
> fault lifecycle is unchanged.

Notes on the wording:

- **Same fault mechanism as corrupt-slot handling.** The blob fault is the
  one existing degraded-storage signal (`STATUS.nvm_error` = OR of the two
  blob faults; gates `NACK(NVM_ERROR)` on mode entry). No second signal
  channel is introduced.
- **Both read arms count**, mirroring A4: the header read and the payload read
  are each classification reads; a failure of either sets the fault.
- **The readable slot still loads.** The blob state follows the normal §5
  table (≥1 VALID → VALID, highest-seq slot loaded); the robot stays usable.
  A6 adds the fault, it does not change state selection or defaults loading.
- **Slot state remains INVALID** for the failed slot — no READ_ERROR slot
  state. The fault is the report; the slot table stays three-valued.
- **Lifecycle unchanged:** the fault is cleared by a successful commit of that
  blob (a retry may find the transient failure gone and re-verify byte-exact
  per A3) or by `NVM_ERASE` + reboot. Not sticky beyond that.
- **Symmetry with A4:** the commit path aborts on a classification read
  failure (before any write); the boot path now reports one. Together the
  `read_ok` distinction is honored on both consumers of `classify_slot`.

The corresponding core change: `derive_blob` passes the `read_ok` out-flag
(added by the A4 firmware bead) to both `classify_slot` calls and, on the
fresh (boot) path, sets the blob fault when either read failed even though a
VALID slot was loaded. The commit path (which already aborts per A4) and the
step-5 identity verification (A3) are untouched.

## Rejected alternatives

- **Silent acceptance (status quo)** — the defect: a degraded medium boots
  green, the A/B redundancy loss is never reported, and a later failure of the
  surviving slot finds no backup. Contradicts the §5 fault model. Rejected.
- **Informational-only flag (a second, non-gating signal)** — adds a new
  reporting channel with no defined consumer: the protocol surface has
  `STATUS.nvm_error`, not a "degraded but usable" bit, and adding protocol
  surface is out of scope for this doc ("no protocol changes"). The existing
  fault already means exactly "storage degraded, host should know"; gating
  mode entry on it is conservative and consistent with corrupt-slot handling.
  Rejected.
- **Add a READ_ERROR slot state to §5** — a frozen state-machine change with
  knock-on effects (per-blob derivation table, slot_state queries, adapter
  expectations) for no extra reporting power: the fault already carries the
  signal the host can act on. A6 pins "slot reported INVALID, fault set"
  instead. Rejected.
- **Treat the read failure as ERASED/FACTORY** — strictly worse than INVALID:
  it would misrepresent an unreadable pair as a clean fresh medium and clear
  any fault rationale. Rejected (same reasoning as A4).
- **Retry the failed read inside boot before deciding** — boot must stay
  bounded and simple; a bounded in-boot retry policy is a timing design of its
  own with no evidence yet that real reads fail transiently (F2). If F2/F4
  evidence shows transient failures, a bounded retry can be its own future
  amendment. Rejected for now.

## Consequences

- nvram-blob-v0 carries the **A6** header stamp, the §5 read-failure rule, and
  the footer decision line. No format, size, or protocol change;
  `protocol/spec.yaml` is unaffected (`NACK(NVM_ERROR)` already exists).
- `derive_blob` (boot path) now consults `classify_slot`'s `read_ok`; a
  classification read failure alongside a VALID slot sets the blob fault
  instead of clearing it. Commit-path behavior (A4 abort, A3 verify) is
  unchanged.
- Regression tests (new `test/test_nvm_boot.c`): header-read failure and
  payload-read failure on one slot with the other VALID → blob VALID, image
  loaded from the readable slot, fault set, `nvm_error` set, failed slot
  reported INVALID; fault scoped to the affected blob; normal two-VALID and
  FACTORY boots stay fault-free.
- Whether real PSoC reads can fail stays an **F2/F4 evidence item (unverified,
  adapter pending)**; the guard holds regardless because the port contract
  returns `bool`.
