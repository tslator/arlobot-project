# ADR-0049 — Cal capture records the operator-stated pack condition; measured voltage deferred

**Status:** Accepted (2027-01-01)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
cal-capture-v0 §6, §8, §9, §11 (stamped amendments) ·
[ADR-0048](0048-caltab-lookup-time-inverse.md) (prior cal-capture amendment) ·
beads: arlobot-tfc4.6 (this change)

Numbering note: at execution time of this change, ADR files exist through
**0048**; this ADR takes the next free number, **0049**.

## Context

The PWM→CPS calibration curve shifts with battery voltage: a sagging pack
lowers achieved cps at the same PWM. As the pack ages, the whole curve can
drift low while every capture gate still passes — the §5 per-point
plausibility check (|cps| ≤ 8000) bounds implausible *high* readings but
cannot see a uniformly drifted-low curve. The field symptom is the PID
quietly saturating at previously-working commands, with no capture-time
signal that the stored table has gone stale.

cal-capture §6 already gates on "battery known healthy", but protocol v0
has no battery telemetry, so the item was prompt-only and the operator's
checklist answer was printed-and-discarded: nothing in the §9 run artifact
records what the pack was like when the table was captured. §11 explicitly
scopes out battery-state-aware capture for exactly this reason (no
telemetry exists). Review RF-3 identified the missing pieces: no pack-state
field in the §9 run-header record and no written drift-risk note.

## Decision

Rule: **record what the operator states; defer measurement until telemetry
exists.**

- **§6 start gate:** the battery item now requires the operator to *state*
  the pack condition (e.g. "freshly charged / partial / unknown") as part
  of the single typed confirmation, supplied via the new `--pack-state`
  CLI flag.
- **§9 run-header record:** carries the stated string verbatim; an absent
  flag records `"not stated"`, so headless `--yes` CI and scripted sim runs
  (§10) keep working unchanged.
- **§8 CLI surface:** gains `--pack-state TEXT` (optional).
- **Drift-risk note (§6):** names the symptom (PID quietly saturating at
  previously-working commands as the curve drifts low with pack age),
  states that the |cps| ≤ 8000 gate will not catch it, and gives the remedy
  (recapture).
- **§11 cross-reference:** measured-voltage recording stays out of scope
  until protocol battery telemetry exists.
- **Host-only:** no firmware, protocol, or wire change; the MCU never sees
  the string.

## Rejected alternatives

- **Measure battery voltage at capture:** protocol v0 (frozen) has no
  battery telemetry; adding one is a protocol change far beyond this bead.
  Deferred, not rejected in principle — §11 now names telemetry as the
  condition for upgrading the record to a measured value.
- **Keep the checklist answer prompt-only (status quo):**
  printed-and-discarded evidence cannot support later drift forensics — a
  suspect table cannot be correlated with the pack condition it was
  captured under. Rejected.
- **Fail runs when `--pack-state` is absent:** would break existing
  headless CI and sim-smoke invocations (§10) for no safety gain; the
  "not stated" record preserves the audit distinction without a hard gate.
  Rejected.

## Consequences

- cal-capture-v0 carries stamped amendments at §6 (start gate + drift-risk
  note), §8 (CLI surface), §9 (run-header record), and §11
  (cross-reference).
- Host implementation: `--pack-state` parsed in `cli/main.py`, threaded
  through `cli/cal.py` into `CaptureConfig.pack_state`
  (`cal/run.py`), and written into the `run_start` record via
  `cal/artifacts.py`'s `ArtifactWriter.record`. No codec, `spec.yaml`, or
  firmware change — the flag adds no protocol surface, so the codegen
  regen gate is unaffected.
- Existing artifacts gain one extra field in one record; consumers that
  ignore unknown fields are unaffected.
