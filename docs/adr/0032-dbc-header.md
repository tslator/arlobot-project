# ADR-0032 — Design-by-contract header (`core/dbc.h`): stable numeric labels, kind-tagged fault handler, contracts stay on in production

**Status:** Accepted (2026-12-25)
**Related:** [mcu-firmware.md](../design/mcu-firmware.md) ·
[ADR-0017](0017-f4-hardware-safety-requirements.md) ·
[safety-v0](../specs/safety-v0.md) ·
code: [core/dbc.h](../../firmware/core/dbc.h),
[adapters/sim/dbc_sim.c](../../firmware/adapters/sim/dbc_sim.c),
tests: [test/test_dbc.c](../../firmware/test/test_dbc.c),
[test/test_dbc_disabled.c](../../firmware/test/test_dbc_disabled.c) ·
bead: arlobot-4bh

## Context

The core modules state their contracts in prose comments (e.g. `odom.h`:
"track_width >= 0.05 m, cpr >= 100 → a NaN pose is unreachable"; `pid.h`
anti-windup bounds; `nvmcore.h` ops contracts) but nothing enforces them
at runtime. There is no assertion mechanism in `firmware/core` at all —
the only `assert` uses in the tree are in generated PSoC vendor code.

A violation of one of these prose contracts currently propagates
silently into actuator or NVRAM behavior. We want a machine-checkable
contract layer that (a) costs essentially nothing on the success path,
(b) produces a triageable failure report on a resource-starved target,
(c) forces every port to decide its fault policy, and (d) has no
third-party dependency. The QuantumLeaps `DBC-for-embedded-C` header
(MIT) demonstrates the idiom; this is an independent implementation of
the same well-known concept, not a vendored or derived copy.

## Decision

Add a header-only `firmware/core/dbc.h` with:

1. **Macro family.** `DBC_REQUIRE` (caller obligation), `DBC_ENSURE`
   (module obligation), `DBC_INVARIANT` (state), `DBC_ASSERT` (general),
   `DBC_UNREACHABLE` (forbidden path), `DBC_ALLEGE` (always-evaluate
   variant), `DBC_STATIC_ASSERT` (C11 `_Static_assert` wrapper). Each
   expands to a ternary that calls the fault handler only on violation —
   the success path is one compare + one branch + one `uint16_t`
   constant; the module name is stored once per translation unit by
   `DBC_MODULE_NAME(name)` (semicolon included in the expansion; call
   without a trailing `;`).
2. **Stable numeric labels.** Every runtime contract takes an
   author-chosen label, unique within the module, never reused, kept in
   a module-local registry. A field failure is the triple
   `(module, kind, label)` — no `__FILE__`/`__LINE__` strings, no
   per-assertion flash beyond the label constant. Line numbers were
   rejected because they shift under unrelated edits, which breaks the
   field-report → code mapping the labels exist to provide.
3. **Kind-tagged handler.** Unlike the reference design (where
   REQUIRE/ENSURE/INVARIANT are pure aliases), the handler receives the
   contract class:
   `DBC_NORETURN void arlo_dbc_fault(char const *module, arlo_dbc_kind_t kind, uint16_t label)`.
   "Caller broke a precondition" vs "module broke its own postcondition"
   is the first triage question and costs one constant to keep.
4. **Link-time port enforcement.** The header declares but never defines
   `arlo_dbc_fault`; each port implements it. The sim
   (`adapters/sim/dbc_sim.c`) logs the triple to stderr and `abort()`s;
   the firmware port must satisfy the handler contract (never returns,
   ISR-safe: no heap, no stdio, no locking — record the triple, then
   halt for the watchdog or enter safe-stop). A build without a handler
   fails to link rather than silently dropping failures.
5. **Disable policy.** `DBC_DISABLE` compiles out all runtime checks
   except `DBC_ALLEGE`; `DBC_STATIC_ASSERT` is compile-time and always
   active. **Contracts are not to be disabled in production** — a
   violation means an assumption is already gone, and the correct answer
   to a hot-path cost problem is a cheaper predicate. The disabled build
   exists for experiments and for the `test_dbc_disabled` gate, which
   proves (by not defining the handler at all) that the inactive macros
   reference nothing.
6. **No `__builtin_unreachable` on the disabled `DBC_UNREACHABLE`.** A
   misjudged "impossible" path must stay a reportable fault, not become
   undefined behavior.

## Consequences

- Core modules can now encode their documented contracts as checked
  code; retrofitting existing prose contracts (nvmcore, modectl, odom)
  is follow-up work, not part of this decision.
- Every port carries a mandatory fault-policy decision; the sim policy
  is fixed here, the PSoC5 policy lands with the adapter work and must
  be reviewed against safety-v0 (the handler is the last line of defense
  and must be tested under stack-overflow/ISR conditions).
- The label registry is a new maintenance obligation: labels are public
  field-report identifiers once shipped and must never be renumbered.
- Test surface: `test_dbc` (enabled semantics, handler captured via
  `longjmp`) and `test_dbc_disabled` (inactive semantics + link-proof)
  run in the normal ctest suite and under the sanitizer/valgrind CI
  steps automatically.
