# ADR-0050 — Low-speed controllability floor recorded as a known limitation; velocity estimator deferred

**Status:** Accepted (2027-01-01)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
cal-capture-v0 §4 (stamped amendment) ·
[ADR-0049](0049-cal-capture-pack-state-record.md) (prior cal-capture amendment) ·
beads: arlobot-tfc4.9 (this change)

Numbering note: at execution time of this change, ADR files exist through
**0049**; this ADR takes the next free number, **0050**.

## Context

The v0 speed loop is bounded below by quantization, not by motor dynamics:

- **Feedback:** the MCU control tick is 20 ms (50 Hz) and speed is observed as
  whole encoder counts. With the 2000-cpr ×4 quadrature encoder, one count per
  tick is 50 cps, so measured speed moves in 50-cps steps.
- **Output:** PWM commands quantize to integer microseconds. The stored
  calibration table's slope is roughly 8–16 cps/µs near cruise and steeper
  near the deadband knee, so commanded speed is quantized by at least that
  much as well.

Below roughly **100–150 cps (~0.04 m/s)** the loop is therefore dominated by
quantization rather than dynamics: feedback jumps in whole counts and the
output cannot resolve the difference. The existing 30-cps floor in
cal-capture-v0 (§3's 1500 gate, §4's settling gate, §5's zero band) already
acknowledges part of this, but nothing recorded it as a controllability limit
of the system itself — leaving open the risk that finer low-speed behavior
gets promised or expected of v0.

## Decision

Rule: **record the floor as a known limitation; name the fix without
committing to it.**

- **cal-capture-v0 §4:** a stamped amendment adds a "Known limitation —
  low-speed controllability floor" note next to the quantization / 30-cps-floor
  discussion, stating the feedback (50 cps/tick) and output (integer-µs PWM,
  ~8–16 cps/µs near cruise, steeper near the knee) quantization math, the
  resulting practical minimum controllable speed (~100–150 cps, ~0.04 m/s),
  and that the loop below it is dominated by quantization, not dynamics.
- **Escalation path (named, not committed):** an M/t or moving-average velocity
  estimator would resolve sub-tick speeds by counting over a longer window.
  Deferred as more complexity than v0 warrants.
- **Docs-only:** no capture-gate, firmware, protocol, or wire change; the
  existing 30-cps gates are unchanged.

## Rejected alternatives

- **Implement an M/t or moving-average estimator now:** more complexity than
  v0 warrants for behavior below the practical floor. Deferred, not rejected
  in principle — the amendment names it as the escalation path.
- **Amend safety-v0 or arlobot-protocol-v0 too:** Gate 1 decision was one
  frozen-spec touch only; the limitation is a property of the plant and the
  capture conventions, so cal-capture-v0 is the right home. Rejected.
- **Raise the 30-cps capture floor to the controllability floor:** the 30-cps
  values are capture-time measurement gates (zero band, settling gate), not
  control-setpoint limits; conflating them would change capture semantics for
  no gain. Rejected.

## Consequences

- cal-capture-v0 carries one stamped amendment at §4 (known-limitation note);
  no other frozen-spec surface is touched.
- Finer low-speed behavior below ~100–150 cps is explicitly not promised by v0;
  future requests for it route to the deferred estimator as the named
  escalation path.
- No code, `spec.yaml`, or protocol change — the codegen and test gates are
  unaffected.
