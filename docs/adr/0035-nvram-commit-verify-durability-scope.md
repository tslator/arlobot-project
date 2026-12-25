# ADR-0035 — NVRAM commit verify: byte-exact read-back; scoped durability contract (no fsync/O_DSYNC)

**Status:** Accepted (2026-12-25)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
nvram-blob-v0 **Amendment A3** (§4 step 5, §9) ·
[ADR-0031](0031-nvm-erase-wdt-feed-hook.md) (row loop / feed hook) ·
[ADR-0033](0033-reset-nvm-erase-contracts.md) (mid-commit deferral; took A5 while A3/A4 stayed reserved) ·
beads: arlobot-54n.1 (this decision), arlobot-54n.2 (companion A4) ·
plan: `nvram-commit-verify-plan.md` §2 (finding 2)

## Context

An independent review of `commit_blob()` (nvram-blob-v0 §4) found that §4 step 5
as written — "read back the slot, recompute CRC" — checks only **self-consistency**
of whatever is in the slot, never **identity** with the intended image
(`firmware/core/nvmcore.c` implements exactly that: `slot_bytes_valid()` on the
read-back, no comparison against the image being committed).

Consequence: if both slots are VALID (target = lower-seq slot) and a
nonconforming adapter's `write_rows` returns true without changing the medium,
the read-back is the target slot's *stale but self-consistent* image → validity
passes → `ACK`, fault cleared, host told "durably persisted" (§4 step 6).
`derive_blob()` then reloads the higher-seq slot, so the new data is silently
discarded in-session and the previous newest slot wins at reboot. The core fix
(compare the complete 16-byte header and exactly `payload_size` payload bytes
against the intended image) is a firmware bead; the **root cause is partly spec
wording**, and the spec owns the port durability contract this verification
presupposes.

The review also raised whether the sim adapter should `fsync`/open `O_DSYNC` its
backing file so a write survives a *host* crash. That question is about the
scope of the §9 durability promise, not the core algorithm.

Numbering note: the originating plan informally cited "ADR-0030/0031" for the
A3/A4 pair, but both numbers were taken before execution
([ADR-0030](0030-loop-health-suspend-resume.md),
[ADR-0031](0031-nvm-erase-wdt-feed-hook.md)); ADR-0033 took amendment **A5**
while leaving the A3/A4 bead reservations intact. This ADR therefore takes the
next free number, **0035**; the companion A4 amendment takes the next after it.

## Decision

### 1. §4 step 5 becomes byte-exact read-back verification (Amendment A3)

Stamped into nvram-blob-v0 §4 step 5:

> 5. Read back the target header and payload. Verify that the complete 16-byte
> header and exactly `payload_size` payload bytes match the intended image, and
> validate the slot CRC. Ignore padding and trailing rows. On read failure,
> mismatch, or invalid slot, set this blob's fault, `NACK(NVM_ERROR)`. ACK only
> after successful verification. A successful `write_rows`/`erase_rows` is
> durable: subsequent reads must reflect the completed operation (§9).

Notes on the wording:

- **Complete 16-byte header**, not just the CRC-covered bytes 0..11: a
  12-byte compare plus validity would still ACK a stale slot whose CRC happens
  to pass over a substituted payload (CRC-16 collision).
- **Exactly `payload_size` payload bytes** vs the intended image: catches the
  collision case the header compare alone misses, and matches §7's exact-size
  rule. Padding and trailing rows stay ignored (§3.1: stale trailing rows under
  a valid header are ignored; the CRC covers `payload_size` bytes only).
- **Slot CRC validation stays** as belt-and-braces alongside the identity
  compare.
- **Read failure is an explicit failure arm** (fault + `NACK(NVM_ERROR)`), not
  a silent pass; the companion amendment A4 closes the symmetric hole in step 2
  (classification read failure must abort before any write).
- **ACK only after successful verification** restates step 6's "ACK means
  durably persisted" as an ordering requirement on step 5 itself.

### 2. §9 durability contract: storage-subsystem reset scope; write-through-only caching

Stamped into nvram-blob-v0 §9 (normative for adapters, mirrored in
`firmware/ports/nvm.h` and the `nvmcore.h` ops docs):

> A `write_rows`/`erase_rows` that returns true is durable with respect to
> storage-subsystem reset: subsequent `nvm_read` results reflect the completed
> operation. An adapter may serve reads from a cache only if the cache is
> coherent with the medium and the write was durable before the call returned
> (write-through). Write-back caching that defers persistence past the return is
> nonconforming. Host-crash/power-loss fidelity of the sim backing file is out
> of scope (nvram §4 models MCU power loss via §12 T7).

### 3. Durability scope decision: no `fsync`/`O_DSYNC` in the sim

The promise covers **storage-subsystem reset only**:

- **PSoC:** MCU reset. The EEPROM medium is nonvolatile; the row op is a
  blocking erase+program that has completed when the call returns (datasheet
  §5.4, §1 of the spec).
- **Sim:** simulator-process restart. `pwrite` already guarantees page-cache
  visibility across processes and process restarts, which is all the sim twin
  needs to satisfy the contract at this scope.

No `fsync`/`O_DSYNC` is added to the sim adapter: the threat model is **MCU
power loss**, which §4 models via §12 T7's exhaustive torn-write injection at
the ops level — not host crash/power loss of the machine running the sim.
Host-crash fidelity of the backing file is explicitly out of scope.

## Rejected alternatives

- **Keep step 5 as validity-only recompute** — accepts a stale-but-valid target
  slot from any adapter whose `write_rows` lies (finding above); violates §4
  step 6's ACK-means-durable promise. Rejected as the defect this ADR exists to
  fix.
- **Compare only the CRC-covered header bytes (0..11)** — a CRC-16 collision
  over a substituted payload passes validity and the truncated compare, and the
  stale slot is ACKed. The full 16-byte compare plus the payload compare close
  both arms.
- **Add `fsync`/`O_DSYNC` to the sim** — buys host-crash fidelity the threat
  model does not include, at a real per-commit wall-clock cost in every sim run
  and test, while T7 (ops-level torn-write injection) remains the only model
  of the actual hazard. Rejected; scope recorded instead.
- **Write-back caching in adapters** — would make `write_rows` return before
  persistence, silently breaking the §4 step 6 ACK promise and T7's tear-point
  semantics. Declared nonconforming.

## Consequences

- nvram-blob-v0 carries the **A3** header stamp; §4 step 5 and §9 carry the
  text above. No format, size, or protocol change; `protocol/spec.yaml` is
  unaffected.
- Firmware follow-ups (separate beads, per the originating plan): `nvmcore.c`
  step-5 identity compare (`memcmp` header + payload against the image, keep
  `slot_bytes_valid`), regression tests for the stale-valid, 16-byte-header,
  and CRC-collision arms, and the same durability wording mirrored into
  `firmware/ports/nvm.h` / `firmware/core/nvmcore.h`.
- The PSoC adapter (F2) inherits the write-through-only constraint as an
  adapter-contract checklist item; whether real reads can fail remains an
  F2/F4 evidence item.
- The companion amendment **A4** (§4 step 2 commit abort on slot-header read
  failure) is recorded in the next ADR (arlobot-54n.2); together A3+A4 close
  the review's accepted findings.
