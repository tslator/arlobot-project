# ADR-0017 — F4 hardware safety requirements: physical ESTOP interlock, overcurrent cutoff, relay verification

**Status:** Accepted (2026-12-20)
**Source:** independent review of the architecture document set (finding on the C6
accepted risk); stamped as safety-v0 amendment **C12** and a matching repo-plan
amendment.

## Context

The frozen design defers `ESTOP` processing until a blocking NVRAM commit
completes — worst-case added latency ≈ 200 ms (safety §4, C6). That risk was
accepted on the ground that the L6 relay backstop cuts motor power
*independently of MCU firmware progress* (safety §1).

An independent review observed that this acceptance is sound **only if** the
relay truly provides independent motor-power isolation and is guaranteed to
open on reset/power loss, and that the P0 design does not resolve:

1. **Relay driver initialization failure** — undetectable in firmware: the
   HB-25 has no feedback line (safety §3); the settle hold is the only
   mitigation, and no test criterion exists.
2. **Relay feedback verification** — none exists anywhere in the design.
3. **Physical ESTOP interlock** — whether a hardware motor-power cutoff
   independent of firmware exists at all is unknown ([E101]).
4. **Motor-driver overcurrent cutoff** — unknown ([E102]).

Items 3–4 were recorded as open unknowns "deferred to bead F4", i.e. effectively
optional future work. The review's recommended action: treat them as F4
hardware requirements, not optional enhancements, and add relay and
motor-driver test criteria to F4.

## Decision

1. **Promote** the physical ESTOP interlock ([E101]) and the motor-driver
   overcurrent cutoff ([E102]) from open unknowns to **F4 hardware
   requirements**: F4 must verify each exists and functions, or document the
   gap and its operational consequences. Neither may be silently re-deferred.
2. **Add relay / motor-driver verification criteria to F4** — safety-v0
   §8.1 (new, C12): requirements R1–R4, all measurement-based at the physical
   board (motor rail, cutoff threshold), since the firmware cannot observe the
   relay state (no feedback line).
3. **Condition the C6 acceptance:** the accepted ESTOP-deferral risk holds only
   while the F4 relay verification (R3) passes. If F4 shows the relay does not
   open on any reset class, C6 must be re-opened as a new spec amendment.
4. **Quantify F4 discharge:** [safety-v0 §8.1](../specs/safety-v0.md)
   is the frozen test specification for R1–R4. It defines required test
   conditions, repetition counts, instrumentation, pass thresholds, and
   report classifications. A hardware report may use **VERIFIED** only for
   complete measurements; **DOCUMENTED GAP** requires a named operational
   consequence and approved mitigation; **UNSAFE / CREWED USE PROHIBITED**
   applies when R1 or R3 is not verified. R1–R3 failures reopen C6 and R4
   failure prohibits crewed use until the boot-table/relay-init design is
   corrected.

## Consequences

- `safety-v0.md` gains §8.1 (F4 hardware safety requirements R1–R4) and a C6
  condition note in §4, including quantified thresholds and report
  classifications; `repo-plan-v0.md` §7 F4 acceptance criteria are extended —
  both via the C12 stamp (ADR-0016 process).
- Derived docs follow in this change set: safety viewpoint, evidence ledger
  (E101, E102 re-pointed; E132 added), maintenance notes.
- No protocol, format, or firmware-behavior change: these are verification
  requirements on physical hardware, gated at F4 (hardware-gated per
  ADR-0011); nothing blocks M1–M3.
- F4 remains human-gated: the criteria are discharged by measurement in a
  hardware session with the report attached to the bead.
