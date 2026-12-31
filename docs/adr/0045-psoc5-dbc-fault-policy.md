# ADR-0045 — PSoC 5LP DbC fault policy: relay-first halt, `.noinit` violation record, hard-fault marker reuse

**Status:** Proposed (2026-12-31) — safety-v0 review per ADR-0032 (no spec
amendment needed; see Review section).
**Related:** [ADR-0032](0032-dbc-header.md) · [ADR-0044](0044-psoc5lp-wdt-window-and-dlvi-interim.md) ·
[safety-v0](../specs/safety-v0.md) §2/§3/§5 · [nvram-blob-v0](../specs/nvram-blob-v0.md) §4 req. 7 ·
code: [core/dbc.h](../../firmware/core/dbc.h),
[adapters/psoc5/adapters/dbc_psoc5.c](../../firmware/adapters/psoc5/adapters/dbc_psoc5.c),
[adapters/psoc5/adapters/fault_wdt.c](../../firmware/adapters/psoc5/adapters/fault_wdt.c) ·
tests: [test/test_dbc_psoc5.c](../../firmware/test/test_dbc_psoc5.c) ·
bead: arlobot-5ud7.2

## Context

ADR-0032 froze the DbC layer: a contract violation calls the kind-tagged
handler `arlo_dbc_fault(module, kind, label)`, every port must provide one
(the link fails otherwise), and the firmware policy was left to the PSoC
port. The sim port prints and aborts; the PSoC build had no implementation,
so it would not link once core code asserts.

The target constrains the policy:

- **The HB-25 power relay is the only estop actuator.** The TCPWM Stop path
  is a hardware no-op on this wiring (SAFETY-CRITICAL note,
  [motor_hw.c](../../firmware/adapters/psoc5/adapters/motor_hw.c)), so the
  handler cannot delegate the estop to core `modectl` policy — a DbC
  violation may itself be `modectl` corrupting state. The handler must cut
  motion power itself, by the same pin writes `motor_set_relay(false)` uses.
- **The safety net is the WDT, at 256–384 ms** (ADR-0044 / safety C23), and
  it is **not armed when a debugger is attached** (`fault_wdt_boot()` skips
  `CyWdtStart` while `DHCSR.C_DEBUGEN` is set).
- A DbC violation means an assumption the core relied on is already gone, so
  no core code may run after one — the handler must not call into policy.

## Decision

`dbc_psoc5.c` implements the handler in this contractual order (pinned by
the host test):

1. **`CyGlobalIntDisable()`** — mask maskable interrupts first so no ISR
   interleaves with the safe-stop sequence or re-drives motion. (Cortex-M3
   keeps NMI/HardFault above PRIMASK; the §2 DLVI interim is a poll, so no
   maskable ISR holds safety state.)
2. **Open the motor relay** — `Left/Right_HB25_Enable_Pin_Write(0)`, direct
   register-level pin writes, no adapter state consulted.
3. **Save the `(module, kind, label)` triple** in a dedicated magic-guarded
   `CY_NOINIT` record channel (3 words; magic written last so a reset
   between writes leaves the channel invalid rather than torn). Separate
   from the marker channel so neither take-once read destroys the other.
   Boot-time reader: `arlo_dbc_fault_record_take()` (take-once, like
   `fault_marker_take`).
4. **Set the existing hard-fault marker** — `fault_marker_set(FAULT_MARKER_HARD_FAULT)`,
   i.e. boot reports safety §5 code 3 (`hard_fault`) exactly as for a CPU
   hard fault. **No new fault code, no protocol change** (ADR-0032 required
   the handler be kind-tagged for triage, not a new wire surface; the
   record channel carries the triage detail off-protocol).
5. **Spin without feeding the WDT** — the armed watchdog resets the device
   within 256–384 ms.

Handler constraints per the `dbc.h` contract: `_Noreturn`, no heap, no
stdio, no locks, bounded stack, safe from ISR context (every step is a
register write or a write to pre-assigned `.noinit` RAM).

**Debugger caveat (same as `arlo_fault_handler`):** with a debugger
attached the WDT is unarmed, so the spin never ends — the debugger halts in
the handler with the record and marker already written, which is the
intended debug view.

## Consequences

### Reset-loop risk

A violation that reproduces every boot (e.g. a stored config that trips a
`DBC_REQUIRE` during boot validation) produces a repeated cycle:
fault → relay open → marker + record → spin → WDT reset → boot reports
code 3 and latches IDLE → re-validation trips again. This is **accepted**,
not mitigated:

- It matches the frozen §5 recovery rule — *"a persistent fault produces a
  visible boot loop with the relay open between attempts"* — and the §5
  code-3 boot behavior (IDLE at boot, latched until `RESET` magic).
- The loop is safe by construction: the relay is opened before the first
  spin and re-opened on every pass, so the machine never moves during the
  loop; each boot gap is long enough (boot takes ≫ the WDT window) for a
  host or debugger to connect and read the record.
- The record channel survives warm resets and is take-once, so the first
  post-fault boot reports which contract broke; if the fault reproduces,
  each pass rewrites the record before resetting, so it is never lost.
- No attempt is made to auto-clear or to distinguish "DbC fault" from
  "CPU hard fault" on the wire; both are `hard_fault` and both require the
  same operator action (investigate, `RESET`). Distinguishing them is a
  debug-time question, answered by the record channel.

### No-assert rule during NVM row writes

nvram-blob §4 req. 7 (reset-during-write prohibition, datasheet §5.4): no
reset source may fire mid-row-write. The WDT is one such source, and this
handler *deliberately* lets it fire. Therefore:

- **No `DBC_*` check may execute inside an NVRAM row-write window** — i.e.
  between the feed before a row write and the feed after it (the commit and
  `NVM_ERASE` loops, safety §2). A DbC fault there would spin → WDT reset
  mid-write → torn row, violating req. 7 and safety §2's row-write gap
  budget (≤ 20 ms per row, ≥ 12.8× margin at the 256 ms window floor —
  that margin only holds while nothing *intentionally* waits out the WDT
  inside the window).
- This is a rule for core code, not something the handler can enforce (the
  handler runs precisely when checks have already failed). The commit and
  erase loops already keep DBC checks outside the per-row write windows
  (validation happens before the loop starts, per nvram §4 step 1); the
  rule is recorded here so future core edits keep it. The existing §8.2 V2
  reset-during-write verification (safety-v0) covers the disturbance
  sources; a DbC fault inside a row window is the same failure mode and is
  excluded by construction via this rule.
- Checks *between* rows (in the feed gap) are allowed: a fault there spins
  at a row boundary, the WDT resets between rows, and req. 7 is respected.

### Other consequences

- The boot after a DbC fault is indistinguishable on the wire from a CPU
  hard fault (both code 3). Accepted: the protocol surface stays frozen
  (ADR-0032 explicitly avoided new codes).
- The record channel costs 12 bytes of `.noinit` RAM and a few instructions
  in the fault path only.
- `dbc_psoc5.h` (the record reader) is a small addition beyond the bead's
  listed blast radius; without it no boot-time consumer could read the
  record without re-declaring internals.

## Alternatives considered

- **Print/abort like the sim** — impossible on target (no stdio at fault
  time; abort semantics on bare metal are a fault handler anyway).
- **New `fw_fault` code for DbC violations** — rejected: protocol change
  with no operator-action difference (§5 recovery is identical).
- **Let the handler return / force IDLE through `modectl`** — rejected: the
  violated contract may be `modectl`'s own; the relay write is the only
  estop that bypasses core state.
- **Feed the WDT forever in the spin (halt without reset)** — rejected:
  §5 recovery is reboot-and-latch, and a silent halt is indistinguishable
  from a hang to the host; a WDT reset also clears any corrupted peripheral
  state.

## Review

Reviewed against safety-v0 as ADR-0032 requires: §2 (WDT config, row-write
gap budget), §3 (relay-only estop), §5 (code-3 taxonomy, boot-loop
recovery), and nvram-blob §4 req. 7. No spec amendment is needed: the
policy uses only frozen mechanisms (WDT reset, `.noinit` marker, code 3)
and the no-assert rule above *strengthens* req. 7 compliance rather than
relaxing it.

## Test evidence

[test_dbc_psoc5.c](../../firmware/test/test_dbc_psoc5.c) (L2 host layer,
mocked Creator APIs) pins: the full order (interrupts off → both relay
pins low → record saved → marker set → spin with **zero** WDT feeds), the
relay-before-record and record-before-marker boundaries (abort-at-event
via the mock hook), record round-trip for all five kinds, take-once
semantics, and end-to-end boot classification → `ARLO_FAULT_HARD_FAULT`
(§5 code 3) on a WDT reset cause.
