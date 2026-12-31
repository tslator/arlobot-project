# ADR-0047 — Cal zero-cps anchor semantics: pwm(0) is the stored knee pwm_z (creep-at-knee)

**Status:** Accepted (2026-12-31)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
arlobot-protocol-v0 **Amendment v0.11** (§6) · cal-capture-v0 §5.2 (anchor
`(pwm_z, 0)`) · [ADR-0046](0046-caltab-identity-fallback-slope.md) (prior §6
amendment) · beads: arlobot-tfc4.2 (this fix)

Numbering note: at execution time of this change, ADR files exist through
**0046**; this ADR takes the next free number, **0047**.

## Context

The capture procedure (cal-capture §5.2) collapses the measured-zero run at
the foot of the ladder to exactly one anchor point `(pwm_z, 0)`, where
`pwm_z` is the **highest PWM measuring ≤ 30 cps** — the deadband knee, which
can exceed 1500 µs (e.g. `(1520, 0), (1600, 500), …`).

The MCU lookup (`firmware/core/caltab.c`, `magnitude_pwm`) clamps any
magnitude `m ≤ cps[0]` to `pwm_us[0]`, so a commanded 0 cps outputs
`pwm_z`, not 1500 µs. Two documents contradicted this:

- `caltab.h` claimed "the neutral point 1500 µs maps to commanded 0 cps
  (the anchor)" — false whenever `pwm_z > 1500`.
- The stated mirror identity `pwm(+m) + pwm(−m) = 3000` "for every
  magnitude m" fails at `m = 0` unless `pwm_z = 1500`: both signs return
  the anchor, so the sum is `2·pwm_z`.

The behavior itself was never ambiguous in code; the documentation was.

## Decision

Rule: **creep-at-knee**. A commanded 0 cps outputs the stored anchor
`pwm_us[0] = pwm_z` — the measured deadband knee per cal-capture §5.2.
There is **no forced 1500 µs neutral at zero**.

- **No behavioral code change.** The implementation already does this;
  the fix is documentation: `caltab.h` header text, a clarifying comment
  at the `magnitude_pwm` low-end clamp in `caltab.c`, a §6 note in the
  protocol spec (Amendment v0.11), and a matching amendment in
  cal-capture §5.
- **Mirror symmetry restated precisely:** the sign-applied-on-output
  construction makes `pwm(+m) + pwm(−m) = 3000` exact for every magnitude
  `m > 0`. At `m = 0` the identity reads `2·pwm_z` and equals 3000 only
  when `pwm_z = 1500`. Tests pin both facts.
- Rationale for creep-at-knee over neutral-at-zero: the anchor **is** the
  measured boundary of motion. Commanding 0 cps on a table whose knee is
  at 1520 µs and forcing 1500 µs would command *below* the measured
  deadband — a value the capture never observed and the table cannot
  represent (the stored domain starts at `pwm_z`). Keeping `pwm(0) = pwm_z`
  means the lookup only ever outputs PWMs the plant was measured at, and
  the table stays a faithful inverse of the capture data.

## Rejected alternatives

- **Neutral-at-zero** (clamp the lookup to 1500 µs for `m = 0`, or store
  the anchor pwm as 1500 and handle the knee via a deadband): invents an
  unmeasured PWM at the one point where the table's whole purpose is the
  measured knee, breaks the "stored table is the inverse of measured
  points" property, and would need a second deadband mechanism the frozen
  §6 payload has no field for. Rejected.
- **Force the capture to store `(1500, 0)` always:** contradicts cal-capture
  §3/§5.2's explicit rule that "the anchor is a rounded measurement, never
  a forced constant". Rejected.

## Consequences

- **No wire change.** The §6 payload format, validator rules, and CRC are
  untouched; only the documented interpretation of `pwm(0)` is pinned.
  `protocol/spec.yaml` is re-derived from the amended doc per ADR-0016 and
  needs **no edit**: it encodes the §6 layout and field comments, not the
  lookup's zero-magnitude semantics, so the amended prose adds nothing to
  re-derive (verified by the codegen regen gate).
- A robot whose knee sits above neutral creeps very slightly when commanded
  0 cps (≤ the deadband the capture measured); this is bounded by the §5.2
  30-cps zero band and is the accepted v0 behavior.
- Implementation/docs: `firmware/core/caltab.h` (header text),
  `firmware/core/caltab.c` (comment only), `firmware/test/test_caltab.c`
  (pins `pwm(0) = pwm_z` for `pwm_z > 1500`, near-anchor interpolation,
  and the mirror sweep with the `m = 0` semantics), protocol §6
  (Amendment v0.11), cal-capture §5 (stamped amendment).
