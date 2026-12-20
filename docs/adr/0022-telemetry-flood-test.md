# ADR-0022 — Plan amendment C16: telemetry-flood overload test T10 (test-only)

**Status:** Accepted (2026-12-20)
**Source:** independent architecture review follow-up of 2026-12-20 ("add a
T10-style overload test; no further amendment is necessary for C15 itself") ·
[repo-plan-v0 §7.1](../specs/repo-plan-v0.md) · evidence row
[E138](../architecture/arlo-evidence.md) · change process
[ADR-0016](0016-spec-change-process.md)

## Context

C14's overload/liveness rule and C15's 200 ms loop deadline describe the
bridge's expected behavior under load, but no contract test exercised it:
T1–T9 cover the topic contract, ESTOP path, link loss, B6 lifecycle, port
ownership, reconnect, and loop-stall self-zero — none floods the serial link.
The review recommended a test asserting (a) ACK/control frames keep passing
during a telemetry flood, (b) telemetry is dropped or relayed best-effort, and
(c) the bridge stays below the 200 ms iteration deadline. The review also ruled
that **C15 itself needs no amendment** — the pin stands; only coverage was
missing.

## Decision

Amend the repo plan to **C16**, a test-only addition to the §7.1 contract test
table (no semantic change anywhere):

**T10 — telemetry flood.** Drive all `telem.*` keys to their ROM caps
(STATUS 50 Hz, ODOM 100 Hz, ENCODERS + SAMPLE at cap) and assert:

1. **Control/ACK path unaffected** — commands keep ACKing within the 100 ms
   budget; `ESTOP` is accepted immediately.
2. **Telemetry relay is best-effort** — ROS-side drops are permitted (the
   `odom` keep-last(1) profile already drops stale samples); the serial RX
   path is never back-pressured (MCU-side caps are the flow control).
3. **Deadline held** — every bridge loop iteration stays under the C15 200 ms
   deadline; no self-zero, no stale flag.

B2 acceptance now gates on T1–T10.

## Consequences

- New evidence row [E138] (F) recording the flood conformance expectation.
- No behavior, value, or interface change: T10 only makes the existing
  overload rule falsifiable. If T10 fails, the fix is the bridge implementation
  (control-over-telemetry priority in the relay loop), not the spec.
- The flood test runs inside `ros:humble` against the sim like T1–T9; the sim
  already supports setting `telem.*` keys to their caps, so no new fault-
  injection hook is required.
