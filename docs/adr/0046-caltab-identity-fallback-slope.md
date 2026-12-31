# ADR-0046 — Cal identity fallback maps nominal full-scale cps to the ±500 µs band

**Status:** Accepted (2026-12-31)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
arlobot-protocol-v0 **Amendment v0.10** (§6) · cal-capture-v0 §3 (nominal
full scale ~4100 cps) · beads: arlobot-tfc4 (parent), arlobot-tfc4.1 (this fix)

Numbering note: at execution time of this change, ADR files exist through
**0045**; this ADR takes the next free number, **0046**.

## Context

Protocol §6 says empty/never-calibrated calibration tables "fall back to a
linear identity mapping (robot still drives)" without pinning the slope.
The implementation (`firmware/core/caltab.c`, `arlo_caltab_pwm_for_cps`,
`n = 0` branch) read that literally as `pwm = 1500 + cps` — **1 µs of PWM
offset per commanded cps** — clamped to the physical [1000, 2000] µs range.

That slope is ~8–9× steeper than any captured table:

- A captured curve spans the ±500 µs band over the full operating range,
  i.e. ~0.12 µs per cps at nominal full scale (~4100 cps at the frozen §7
  defaults: kin.cpr 2000, kin.wheel_radius 0.0775 m, lim.v_max 1.0 m/s →
  v_max·cpr / (2π·r) ≈ 4107, rounded to ~4100 per cal-capture §3).
- Under the 1 µs/cps fallback, any wheel command ≥ 500 cps (~0.12 m/s at
  default kinematics) already saturates at 2000 µs full throttle. The
  plant gain seen by the PID on an uncalibrated robot is therefore ~8–9×
  hotter than the calibrated design the gains were tuned against, so
  otherwise-sane gains can oscillate on a FACTORY (never-calibrated) robot.

## Decision

Pin the fallback slope in §6 (Amendment v0.10) and implement it:

```
pwm = 1500 + round(500 · |cps| / 4100)     (command sign applied on output)
```

clamped to [1000, 2000] µs.

- **Full scale is a named constant** (`ARLO_CALTAB_FALLBACK_FULL_SCALE_CPS`
  in `caltab.h`, 4100), documented as derived from the frozen §7 kinematics
  defaults, not tuned per robot. The fallback is a safe default, not a
  substitute for capture.
- **Integer math, multiply-before-divide on the magnitude**, sign applied on
  output — the same convention as the mirror-reverse table lookup — so the
  exact mirror symmetry `pwm(+m) + pwm(−m) = 3000` is preserved for every
  magnitude, including the clamped ends.
- The ±500 µs band edges coincide with the existing physical clamp
  [1000, 2000] µs, so the clamp rule is unchanged.

## Rejected alternatives

- **Derive the divisor at runtime from the live config** (`kin.cpr`,
  `kin.wheel_radius`, `lim.v_max`): most faithful to actual kinematics, but
  `caltab` is a pure-C module with no config dependency (its header rule:
  "no ports/dependency"), and a config-dependent fallback slope would make
  the open-loop PWM response change under live `CFG_SET`. Rejected for
  simplicity and module purity; the constant documents its derivation from
  the frozen defaults instead.
- **Keep `pwm = 1500 + cps` and retune the PID for the hot fallback**:
  punts the hazard onto every uncalibrated robot and contradicts the point
  of a fallback (a sane default before capture). Rejected.
- **Saturate at a lower band** (e.g. ±250 µs): extra safety margin, but
  diverges from the calibrated full-scale band and would halve achievable
  speed pre-calibration for no spec'd reason. Rejected; the ±500 µs band is
  the same bound the RAW path and captured tables use.

## Consequences

- An uncalibrated (FACTORY) robot now sees a fallback plant gain within
  ~10 % of the calibrated design's (~0.122 vs ~0.111 µs/cps near full
  scale), so gains tuned against a captured table behave similarly before
  capture; the fallback no longer saturates below 0.12 m/s.
- **No wire change.** The §6 payload format, validator rules, and CRC are
  untouched; only the interpretation of `n = 0` changes. `protocol/spec.yaml`
  is re-derived from the amended doc per ADR-0016 and needs **no edit**: it
  encodes the §6 layout and the `0 = identity fallback` field comments, not
  the mapping slope, so the amended wording adds nothing to re-derive.
- Implementation: `firmware/core/caltab.c` (fallback branch),
  `firmware/core/caltab.h` (constant + docs), `firmware/test/test_caltab.c`
  (slope, clamp bounds, symmetry, 0 → 1500), `firmware/test/test_app.c`
  (app-level fallback expectations at the new slope).
- Derived docs citing "linear identity fallback" without a slope
  (`arlo-evidence.md` E57, `arlo-nvram.md`) remain accurate; no derived-doc
  edit is forced.
