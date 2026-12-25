# ADR-0036 — NVRAM commit abort on slot classification read failure (header or payload)

**Status:** Accepted (2026-12-25)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
nvram-blob-v0 **Amendment A4** (§4 step 2) ·
[ADR-0035](0035-nvram-commit-verify-durability-scope.md) (companion A3: step-5
byte-exact verify + durability scope) ·
[ADR-0033](0033-reset-nvm-erase-contracts.md) (mid-commit deferral; took A5 while
A3/A4 stayed reserved) ·
beads: arlobot-54n.2 (this decision), arlobot-54n.1 (A3), arlobot-54n.10
(boot-side read-failure swallow — explicitly **not** decided here) ·
plan: `nvram-commit-verify-plan.md` §2 (Amendment A4), §1 finding 3 (rationale)

## Context

The same independent review that produced A3 found a second hole in the §4
commit algorithm, on the **input** side of the same pipeline A3 fixed on the
output side.

`classify_slot()` (the classification used by §4 step 2 and §5 boot) maps a
failed `ops.read` to `SLOT_INVALID` — for **both** the header-row read and the
payload read (`firmware/core/nvmcore.c`). §4's step-2 invariant
(*never erase the only VALID copy*) and step-3 seq derivation are enforced
against the **classification result**, not the medium. So a *transient* read
failure is indistinguishable from genuine invalidity:

- If the only VALID slot's classification read fails while the other slot is
  ERASED or INVALID, the misclassified slot is itself the "non-VALID slot" —
  the commit **targets the only intact copy** and overwrites it, breaking the
  invariant that was supposed to protect exactly this copy.
- There is **no FACTORY safety net**: an interrupted overwrite of the
  misclassified slot can leave it INVALID (header written, payload write
  failed) while the other slot is ERASED — the blob ends INVALID. Either
  outcome (completed overwrite of stale data, or torn overwrite) can lose the
  saved data.
- Misclassification also corrupts step-3 seq derivation
  (`seq = max(valid seqs) + 1` computed over a wrong VALID set).

The PSoC adapter does not exist yet (F2), so whether real reads can fail is an
F2/F4 evidence item — the guard is **defensive against the port's `bool`
return contract**, which admits failure. The sim's `pread` can fail too
(e.g. signal, fd lifetime), and the test rig can inject failures.

Boot classification (§5) has a related but distinct problem — when one slot's
read fails and the other is VALID, `derive_blob` silently selects the readable
slot and clears the fault, swallowing the degraded medium. §5 has no
READ_ERROR state, so any boot-side fix needs its own amendment decision; it is
**out of scope here** and tracked as bead arlobot-54n.10 (A5 candidate).

Numbering note: the originating plan informally cited "ADR-0031" for the A4
pair, but that number was taken before execution
([ADR-0031](0031-nvm-erase-wdt-feed-hook.md)); the companion A3 took
[ADR-0035](0035-nvram-commit-verify-durability-scope.md). This ADR takes the
next free number, **0036**.

## Decision

### §4 step 2 gains a classification read-failure abort (Amendment A4)

Stamped into nvram-blob-v0 §4 step 2:

> If any classification read of either slot fails — the header row **or** the
> payload — abort the commit **before any write**: set this blob's fault, clear
> the in-flight commit flag, `NACK(NVM_ERROR)`. Target selection and seq
> derivation must not proceed on a slot whose header or payload could not be
> read.

Notes on the wording:

- **Both read arms count.** The header read and the payload read are each a
  classification read; a failure of either aborts. (The payload read matters
  because slot VALIDity includes the CRC over header + payload — validity
  cannot be established without it.)
- **"Before any write"** is the hard ordering: the abort happens during
  classification, so the medium is untouched and the intact copy is preserved
  by construction, not by luck.
- **Fault + `NACK(NVM_ERROR)` + cleared in-flight flag** mirror the existing
  step-5 failure arm (as amended by A3): the host gets exactly one response,
  the blob fault surfaces via `STATUS.nvm_error`, and a retry is possible
  (a later commit re-classifies; a transient failure may have cleared).
- **Boot (§5) is explicitly unchanged.** A4 is a commit-path amendment only;
  the boot-side silent-swallow is tracked separately (arlobot-54n.10) and
  needs its own amendment decision.

The corresponding core change (distinguishing "classification read failed"
from "INVALID" during commit — e.g. a commit-local classify helper or a
`read_ok` out-flag covering both reads, boot path untouched) is a firmware
bead, with regression tests injecting a one-shot header-read failure (D1) and
payload-read failure (D2) on the only VALID slot and asserting zero
`write_rows` calls, `COMMIT_NVM_ERROR`, fault set, and unchanged medium.

## Rejected alternatives

- **Proceed with the INVALID classification (status quo)** — the defect: a
  transient read failure turns the protected copy into the overwrite target,
  and the torn-overwrite path can lose the saved data outright. Rejected.
- **Retry the failed read inside the commit before deciding** — adds an
  unbounded-in-spirit retry policy to the commit critical section (bounded
  retries still change the commit's timing envelope against the 500 ms ACK
  budget and the WDT feeding story) without changing the correct outcome when
  the failure persists; the simple, honest contract is abort-and-let-the-host-
  retry. A future spec may add a bounded in-commit retry as its own amendment;
  nothing today justifies it.
- **Treat read failure as FACTORY/erased** — strictly worse than INVALID: it
  would *authorize* overwriting the possibly-intact slot and corrupt seq
  derivation identically. Rejected.
- **Add a READ_ERROR blob state to §5 and gate commits on it** — a state
  machine change to the frozen §5 table with boot-side implications; belongs
  with the boot-side question (arlobot-54n.10, A5 candidate), not here.
- **Fix boot classification in the same amendment** — explicitly out of scope
  per the bead: boot's silent-swallow needs its own decision (arlobot-54n.10).

## Consequences

- nvram-blob-v0 carries the **A4** header stamp, the §4 step-2 addition, and
  the footer decision line. No format, size, or protocol change;
  `protocol/spec.yaml` is unaffected (`NACK(NVM_ERROR)` already exists).
- With A3 + A4 the commit path is closed on both ends: classification may not
  proceed on unreadable state (A4), and a completed write is ACKed only after
  byte-exact verification (A3).
- Firmware follow-up (separate bead, per the originating plan): commit-path
  read-failure guard in `nvmcore.c` (boot classification unchanged) plus
  tests D1/D2 in `test_nvram.c`.
- The boot-side read-failure swallow remains open as arlobot-54n.10; if it
  needs a §5 state change it takes its own amendment number (A6 candidate —
  A5 is taken by [ADR-0033](0033-reset-nvm-erase-contracts.md)).
- Whether real PSoC reads can fail stays an F2/F4 evidence item; the guard
  holds regardless because the port contract returns `bool`.
