# ADR-0048 — Cal inverse evaluated at lookup time, not derived at load

**Status:** Accepted (2027-01-01)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
arlobot-protocol-v0 **Amendment v0.12** (§6) · cal-capture-v0 §1 (stamped
amendment) · [ADR-0047](0047-caltab-zero-cps-anchor-semantics.md) (prior §6
amendment) · beads: arlobot-tfc4.5 (this alignment)

Numbering note: at execution time of this change, ADR files exist through
**0047**; this ADR takes the next free number, **0048**.

## Context

Protocol §6 stated the CPS→PWM inverse is "derived by interpolation at
load", and cal-capture §1 repeated "derived from stored PWM→CPS points by
interpolation at load". The implementation (`firmware/core/caltab.c`,
`magnitude_pwm`) does no load-time derivation: it stores the PWM→CPS points
verbatim and performs the inverse interpolation **per lookup at query
time**, clamped at both ends, on every 50 Hz control tick.

The two formulations are mathematically equivalent for the piecewise-linear
curve (modulo rounding): interpolating the stored points at query time
yields the same values as interpolating once into a precomputed inverse
array at load. The behavior itself was never ambiguous in code; the
documentation was.

## Decision

Rule: **keep lookup-time inversion; align the spec wording.**

- **No behavioral code change.** `magnitude_pwm` keeps scanning the stored
  points per lookup. The ≤16-point scan is free at the 50 Hz control rate,
  and precomputing inverse arrays at load would add derived state to keep
  in sync (and to re-derive on every `CAL_WRITE_TABLE`) for no measurable
  benefit.
- **Spec aligned to implementation:** protocol §6 now states the inverse is
  evaluated per lookup at query time on the stored PWM→CPS points
  (Amendment v0.12), with a matching stamped amendment in cal-capture §1.
  `caltab.h` header text records the query-time evaluation explicitly.
- The "the two directions can never disagree" property is preserved: it
  comes from the inverse being computed **from** the stored points — at
  whatever moment — never from independently authored data.

## Rejected alternatives

- **Precompute the inverse array at load** (change the code to match the
  old wording): adds a second derived representation to validate, store,
  and keep consistent, for a scan that costs at most 16 comparisons twice
  per 20 ms tick. Rejected.
- **Leave the spec wording as-is**: a frozen spec that misdescribes the
  implementation invites a future "fix" that changes correct behavior to
  match stale prose. Rejected.

## Consequences

- **No wire change.** The §6 payload format, validator rules, and CRC are
  untouched; only the documented derivation timing of the inverse is
  corrected.
- `protocol/spec.yaml` is re-derived from the amended doc per ADR-0016 and
  needs **no edit**: it encodes the §6 layout and field comments, not the
  inverse-derivation timing prose, so the amended text adds nothing to
  re-derive (verified by the codegen regen gate).
- Implementation/docs: `firmware/core/caltab.h` (header text, comment
  only), protocol §6 (Amendment v0.12), cal-capture §1 (stamped
  amendment). `firmware/core/caltab.c` and `test_caltab.c` are unchanged;
  existing tests pin the lookup results and pass unchanged.
