# ADR-0031 — WDT feeding during NVM_ERASE: core-owned per-row feed hook; sim WDT window 200 ms

**Status:** Accepted (2026-12-25)
**Related:** [safety-v0 §2, §4, S18](../specs/safety-v0.md) · [ADR-0017](0017-f4-hardware-safety-requirements.md) ·
code: [core/nvmcore.h](../../firmware/core/nvmcore.h) (`arlo_nvm_ops_t`),
[core/nvmcore.c](../../firmware/core/nvmcore.c) (`arlo_nvm_erase_all`, `commit_blob`),
[ports/nvm.h](../../firmware/ports/nvm.h),
[adapters/sim/main.c](../../firmware/adapters/sim/main.c) (`SIM_WDT_TIMEOUT_MS`),
[adapters/sim/wdt.c](../../firmware/adapters/sim/wdt.c) ·
follow-up: bead arlobot-5l1 (RESET/NVM_ERASE handlers)

## Context

safety-v0 §2 (frozen) requires the 200 ms PSoC WDT to be fed **between rows**
by exactly two sanctioned sites besides the superloop: the NVRAM commit
routine and the `NVM_ERASE` erase loop (64 rows × ≤ 20 ms ≈ 1.3 s worst
case). S18 requires a worst-case `NVM_ERASE` to complete with **no WDT
reset**, proving every inter-feed gap stays ≤ 20 ms ≪ 200 ms.

The current code cannot satisfy this:

- `arlo_nvm_ops_t` (nvmcore.h) carries only `read` / `write_rows` /
  `erase_rows` + `user` — no feed or progress hook — so the pure core has no
  way to feed between rows.
- `arlo_nvm_erase_all` (nvmcore.c) issues **one** monolithic
  `erase_rows(0x0000, 64)` call: neither the core nor the caller can
  interleave a feed with the 64 row erases.
- The commit path is already row-granular (`commit_blob` loops
  `write_rows(…, 1U)` per row) but has the **same gap**: a worst-case
  10-row CAL commit (≈ 200 ms) with no inter-row feed sits exactly at the
  WDT timeout. Whatever mechanism is chosen must cover both sites.
- `ports/nvm.h` documents the port ops as blocking pure I/O and states the
  **caller** must feed the watchdog around large erases — the port contract
  deliberately keeps WDT policy out of the I/O adapter.
- Sim twin: `SIM_WDT_TIMEOUT_MS` is **600 ms** (main.c), chosen before
  safety-v0 froze the window ("30 missed ticks, generous vs. 20 ms"), while
  safety-v0 §2 requires the sim watchdog thread to run "the same timeout
  and gating rule" — i.e. 200 ms. The 600 ms window masks the erase gap.
  Compounding this, the sim's `nvm_file_erase_rows` is an instant file loop
  with no per-row cost, so the sim currently cannot observe the gap at all,
  fed or unfed.

## Decision

1. **Option (a): add an optional feed hook to `arlo_nvm_ops_t`** —
   `void (*feed)(void *user);` — invoked by the **core** between rows.
   `NULL` means "no feeding" (existing tests and any adapter that omits it
   keep working). The header comment ("exactly the three ports/nvm.h
   operations") is updated accordingly.
2. **The core owns the row loop.** `arlo_nvm_erase_all` becomes a loop of
   64 × `erase_rows(off, 1U)` calling `ops.feed` after each completed row
   and before starting the next; `commit_blob`'s existing per-row write
   loop calls the same hook between rows. Adapters may still implement
   multi-row `erase_rows`, but the core never asks for more than one row at
   a time, so the ≤ 20 ms inter-feed bound holds by construction in the
   core and is independent of adapter behavior.
3. **The feed function is supplied by the composition root** (sim `main`,
   future PSoC `main`), consistent with safety-v0 §2 "feeding owner:
   adapter". The core's erase/commit loop is the only code permitted to
   invoke it outside the superloop; the superloop's control-liveness gate
   does **not** apply to these two sanctioned sites.
4. **Sim WDT window: `SIM_WDT_TIMEOUT_MS` = 200 ms**, matching the frozen
   hardware value per §2's "same timeout" rule. The 600 ms value is
   retired.
5. **Sim per-row NVM latency knob** (test-only, e.g.
   `ARLO_SIM_NVM_ROW_DELAY_MS`, default 0): injects a per-row delay into
   the sim nvm ops so S18's worst-case timing (64 × 20 ms) is actually
   exercisable in the sim — with the knob at 20 ms, a fed erase must pass
   and an intentionally unfed erase must trip the 200 ms sim WDT. This is
   the regression test that proves the hook, and it is only meaningful at
   the 200 ms window.

## Rejected alternatives

- **(b) row-granular core erase with the caller feeding between calls** —
  incoherent as stated: if the core loops internally, the caller has no
  boundary to feed at; making the caller drive the loop (a chunked/step
  erase API) duplicates the erase state machine and the ACK → force-IDLE →
  erase → reboot sequencing (safety §4 A4) into every caller (sim main,
  PSoC main, tests) — the opposite of where the spec puts the logic. The
  useful half of (b) — the core loops per row — is adopted inside decision 2.
- **(c) adapters feed inside their own blocking ops** — hides a
  safety-critical feed inside I/O ops that `ports/nvm.h` documents as pure
  I/O with feeding assigned to the caller; untestable from the core test
  suite (test_nvram cannot assert adapter-internal behavior); gives the sim
  no natural per-row pause (file erase is instant), so S18 could never be
  verified in the sim; and each future adapter would re-implement the
  policy. The PSoC adapter's `nvm_eeprom` implementation does not exist
  yet, so (c) also buys no compatibility with existing code.
- A richer `progress(user, row, total)` callback was considered and
  rejected as speculative: nothing consumes progress today; `feed` is the
  minimal contract that satisfies the spec.

## Consequences

- `arlo_nvm_ops_t` gains a field: the sim ops table, all test ops tables,
  and (when written) the PSoC adapter's table must be updated; the
  manifest-driven psoc5 sync (`adapters/psoc5/src/core/nvmcore.*`) picks
  the change up on next sync.
- The commit path's latent 200 ms gap (10 rows × 20 ms with no feed) is
  fixed by the same mechanism — one hook, both sanctioned sites, one ADR.
- The sim becomes **stricter**: superloop feed gaps must stay < 200 ms
  (bounded today by `SIM_POLL_TIMEOUT_MS` = 100 ms plus work). A CI flake
  that trips the 200 ms sim WDT is a faithful model of a hardware trip —
  fix the stall, do not widen the window (widening re-masks the very gap
  this ADR exists to expose). The wdt.c monitor's 5 ms poll makes the
  effective expiry 200–205 ms, which is within tolerance. The S5 stall
  injection uses 3 × the window (`SIM_WDT_STALL_MULT`), so it shrinks to
  600 ms and its behavior is unchanged.
- `ports/nvm.h`'s "caller must feed around large erases" note stays true:
  the core is now a caller that feeds.

## Implementation follow-up (arlobot-5l1)

The `NVM_ERASE`/`RESET` handler bead (arlobot-5l1) lands this decision:

1. **nvmcore.h**: add `void (*feed)(void *user);` to `arlo_nvm_ops_t`
   (NULL = never feed); update the ops-table doc comment.
2. **nvmcore.c**: `arlo_nvm_erase_all` → loop of 64 × `erase_rows(off, 1U)`
   with `ops.feed(user)` after each row; `commit_blob` → `ops.feed(user)`
   between the per-row `write_rows` calls. Stop on the first failed row as
   today (no feed after a failed row).
3. **test_nvram**: assert feed counts — 64 feeds for `erase_all` from a
   fresh start, one feed per written row for commits, zero feeds when
   `feed` is NULL, and no feed after a row failure.
4. **adapters/sim/main.c**: wire the ops table's `feed` to `wdt_feed()`;
   set `SIM_WDT_TIMEOUT_MS` to `200U`; add the per-row delay knob. The
   `NVM_ERASE` handler sequence per S18/§4 A4: validate magic (else
   `NACK(BAD_PAYLOAD)`) → **ACK before the erase starts** (1.3 s ≫ 100 ms
   ACK budget) → force IDLE (relay off, PWM centered) → suspend the
   `loop_overrun` monitor (near-miss counters keep incrementing) → run
   `arlo_nvm_erase_all` (per-row feed now inside) → simulated FACTORY
   reboot. S18 sim test: row delay 20 ms, erase completes with no
   `wdt_reset`; the unfed control case trips it.
5. **PSoC adapter (future)**: bind `feed` to the WDT refresh; the
   adapter's `erase_rows` stays a plain row loop with no WDT knowledge.

Mid-commit `NVM_ERASE` BUSY semantics remain open under arlobot-7ir and are
not changed by this decision.

## Addendum (2027-01-01, arlobot-kalu.1): the core is the exclusive feeder

Follow-up review found a second, redundant feed path: the PSoC adapter
(`adapters/psoc5/adapters/nvm_eeprom.c`) accepted an optional inter-row
feed callback (`nvm_eeprom_set_feed`) and fed between rows of multi-row
batches. With the core's one-row-per-call discipline that path is
unreachable from any core-driven operation, so no composition ever
double-fed — but two feed paths made the "exactly one feed per row"
invariant arguable instead of structural, and the bindable seam silently
no-oped if a composition forgot to bind it.

Decision (Option B2): **remove the adapter-side feed path entirely.**

- `nvm_eeprom_set_feed` / `nvm_eeprom_feed_fn` are deleted; the adapter
  performs no feeding for any call shape, including direct multi-row
  batches.
- `nvm_wdt_feed` (ports/nvm.h seam) forwards straight to
  `fault_wdt_feed`; there is no unbound state.
- The canonical invariant, stated once: *the owner of the row loop owns
  the feed.* For every core-driven operation (commit, `erase_all`) the
  core feeds after each successfully completed row — never inside a row
  operation, never after a failed row. A direct multi-row `ports/nvm.h`
  call outside the core is unfed and the caller's responsibility; the
  port contract ("the caller must feed the watchdog around it") already
  said so, and no v0 code makes such a call.
- This resolves the Context section's quoted safety-v0 §2 wording
  ("feeding owner: adapter") in favor of the Decision's "the core owns
  the row loop": the adapter still *owns the feed function* (the WDT
  reload it exposes), but the *loop* that invokes it is the core's. The
  superloop's gated control-liveness feed is unchanged.
- Evidence: `test_nvm_eeprom` feed-absence tests (adapter never feeds) +
  new `test_nvm_feed_compose` (default composition end-to-end: exactly
  one feed per row of commit/erase-all, none after a failed row, none
  inside a row).
