# ADR-0019 — Protocol amendment v0.5: odometry model frozen in §4.1 (midpoint integration)

**Status:** Accepted (2026-12-20)
**Source:** independent architecture review of 2026-12-20 ("E70 — odometry conversion,
integration rule, sign conventions, and encoder wrap behavior unspecified") ·
[arlobot-protocol-v0 §4.1](../specs/arlobot-protocol-v0.md) · change process
[ADR-0016](0016-spec-change-process.md)

## Context

Before amendment v0.5 the spec carried only the `kin.*` config keys and the `ODOM`
message frame; the `cps` → chassis conversion, the integration rule, sign
conventions, and encoder wrap behavior were unspecified (review finding **E70**).
Independent implementations could therefore disagree on pose semantics while
nominally conforming to the same message format. The reference firmware
`arlobot_freesoc` (read-only) contains a working differential-drive model, so the
model was frozen by deriving §4.1 from it — with two deliberate deviations, below.

## Decision

Amend the protocol to **v0.5** with a new §4.1 *Odometry model (frozen)*, derived
from the reference firmware with **two deliberate deviations**:

1. **Fixed per-tick `dt` = 20 ms** (already ruled by repo-plan B10) replaces the
   reference wall-clock `delta_time` (`arlobot_freesoc/source/odom.c:166-168`).
2. **Midpoint integration** — `x`, `y` integrated at heading `theta + dtheta/2` —
   replaces the reference right-endpoint rule (theta updated first, then used for
   `x`/`y`; `odom.c:237-242`). Chosen for smaller chord error on curved paths.

Everything else follows the reference: forward/inverse conversions
(`utils.c:351-404` `UniToDiff`/`DiffToUni`, `odom.c:186`), heading normalization to
(−π, π] (`utils.c:470-485` `NormalizeHeading`), PID target cps (`control.c:179-196`),
constants (`consts.h:19-29`), wheel biases hard-coded to 1 (`odom.c:136-137`), and
separate counter/pose resets (`odom.c:261` `Odom_Reset`). Encoder deltas are
wrap-safe two's-complement i32 subtraction. Formulas only — no golden numeric test
vectors in the spec; they live in the test suite. Trig via `arlo_sincos`
([ADR-0013](0013-no-libm-core-arlo-sincos.md)).

## Consequences

- **Reference parity is formula-level, not bit-level, on arcs.** The midpoint rule
  diverges from the reference right-endpoint rule on curved paths, so replayed
  reference traces will show small systematic divergence from our model — expected,
  not a defect.
- **Future test authors must compare against §4.1, not reference behavior.** The
  spec section is the source of truth; the reference firmware is evidence, not oracle.
- `test_odom` circular-trajectory accuracy improves: midpoint integration has
  second-order chord error per tick versus first-order for the right-endpoint rule.
- No framing, message, key, or error-code change: `protocol/spec.yaml` re-derives
  with only the §4.1 semantics; codecs are unaffected.
