# ADR-0038 — RAW_MOTOR validation: CLAMP at ingest, malformed silent drop, decode-gated watchdog liveness

**Status:** Accepted (2026-12-26)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
arlobot-protocol-v0 **Amendment v0.7** (§3.2, §3.4, §4, §5.2, §8) ·
beads: arlobot-my8.1 (owner decision, full alternative analysis in its
description), arlobot-my8.2 (modectl ingest implementation), arlobot-my8.5
(session `raw_motor_liveness` contract), arlobot-my8.7 (the v0.7 amendment) ·
safety-v0 §3 (RAW two-step arm, settle hold) ·
protocol §5.2 PID bullet (`CMD_VEL` clamping to `lim.v_max`/`lim.w_max` and the
PID output saturation in `pid.h` — the consistency precedent for CLAMP)

## Context

`RAW_MOTOR` (0x34) carries two `i16` offsets, `pwm_l_us`/`pwm_r_us`, from the
1500 µs PWM center; the RAW actuator band is ±500 µs. Before v0.7 the spec
pinned the band but **not** the MCU-side rule for a payload outside it, nor
what "feeds the RAW watchdog" requires of a payload. A buggy host — or
corruption that passes the frame CRC — can therefore deliver ±32767, and the
behavior was implementation accident. Three facts bounded the decision
(2026-12-25 review, bead arlobot-my8.1):

- **`RAW_MOTOR` is ACK-exempt (protocol B2, fire-and-forget).** No policy can
  *report* a violation to the host: there is no reply channel for this message
  at all. Whichever policy is chosen, violations stay host-invisible.
- **The watchdog is the only stop mechanism in RAW.** 200 ms without a valid
  `RAW_MOTOR`/`PING` zeroes the motors and drops to IDLE (§3.2), so whether a
  rejected frame refreshes liveness is itself a safety-relevant choice.
- **Malformed (undecodable) bodies are a different failure class from
  out-of-range values.** A body that fails its length/field decode despite a
  passing CRC is corruption or a host logic error; an out-of-range offset is a
  decodable value outside the actuator band. They were decided separately.

The session side had the same gap: `arlo_session_raw_motor_liveness()`
(bead arlobot-my8.5) exposes a RAW-liveness counter, and its gating relative
to the modectl watchdog was unspecified.

## Decision

Owner decision of 2026-12-26 (bead arlobot-my8.1), stamped into
`arlobot-protocol-v0.md` as **Amendment v0.7 (2026-12-26)** (§3.2, §3.4, §4,
§5.2, §8 conformance hook).

### Out-of-range offsets: CLAMP

Stamped into §5.2:

> An `i16` offset outside the ±500 µs band saturates to the bound and the
> clamped frame is then applied like any valid frame — it refreshes the RAW
> watchdog and energizes on nonzero clamped PWM (a saturated ±32767 µs request
> still energizes). Accepted as consistent with `CMD_VEL` clamping and PID
> output saturation in this mode.

Notes on the wording:

- **Validated at ingest, before any effect.** In `firmware/core/modectl.c`
  (`ARLO_MSG_RAW_MOTOR` case) both decoded offsets are saturated immediately
  after decode — before the energize test, before the settle-hold store
  (`pwm_l_req_us`/`pwm_r_req_us`), and before the watchdog liveness stamp — so
  every downstream consumer sees only in-range values and a clamped frame is
  indistinguishable from an in-range one.
- **Bound is the shared integer constant `ARLO_RAW_PWM_MAX_US = 500`**
  (`modectl.h`), deliberately distinct from the float `ARLO_PID_PWM_MAX_US` in
  `pid.h`: same ±500 µs actuator range, different quantity (ingest validation
  vs PID output domain).
- **Energize semantics under CLAMP are explicit and accepted:** a clamped
  nonzero frame completes the two-step arm (armed → energized) exactly like an
  in-range frame; a saturated ±32767 request still energizes. This mirrors the
  mode's existing tolerance precedent — `CMD_VEL` clamps to `lim.v_max`/
  `lim.w_max` and the PID output saturates to ±`ARLO_PID_PWM_MAX_US` rather
  than faulting.

### Malformed bodies: silent drop (separate failure class)

Stamped into §5.2:

> A body that fails its length/field decode is consumed with no reply of any
> kind (B2 keeps `RAW_MOTOR` ACK-exempt, §3.4), no watchdog feed, and no
> energize.

This keeps the pre-amendment behavior; v0.7 pins it. The B2 exemption is also
scoped (§3.4): it covers ACK scope and the §3.1 window only — pre-`HELLO`
`RAW_MOTOR` is still `NACK(NOT_READY)` per §2, and the exemption never turns
into a reply for a malformed body.

### PING feeding is decode-gated

Stamped into §3.2 (watchdog row) and §5.2: a `PING` refreshes the RAW watchdog
**only when its payload decodes**; a malformed `PING` is rejected by the
session (§2, `NACK(BAD_PAYLOAD)`) and never feeds the watchdog.

### Session liveness mirrors the watchdog gates

Stamped into §5.2 ("Liveness accounting") and implemented per bead
arlobot-my8.5: `arlo_session_raw_motor_liveness()` counts **one increment per
`RAW_MOTOR` that decodes, is accepted in READY from the controlling client,
and therefore feeds the watchdog**. Clamped frames count (a clamped frame is a
valid decode); malformed frames never do; frames rejected before that point
(pre-`HELLO` `NACK(NOT_READY)`, the silent late-`RAW_MOTOR` drop from a
non-controlling client per §2.2) never do. Out-of-range payloads are the motor
path's clamp problem, not the session's — the counter never reports liveness
for traffic the motor path would drop.

## Rejected alternatives

Both alternatives were fully analyzed in the closed bead arlobot-my8.1
description (`bd show arlobot-my8.1`); summary:

- **SILENT REJECT** (drop the frame, no liveness refresh) — removes only the
  bad frame's contribution and is explicitly **not a stop mechanism**: the
  previously applied output and any pending settle request persist, and the
  next valid `RAW_MOTOR` (or `PING`, once routed) refreshes the watchdog and
  keeps that stale state alive. It neither bounds the output nor stops the
  robot — the worst of both policies. Rejected.
- **FORCED STOP** (out-of-range → `exit_to_idle`: relay cut, zero PWM, clear
  pending settle) — deterministic, but required sub-decisions the v0 surface
  cannot answer cleanly: does the forced exit set `raw_expired` (rejecting
  late `RAW_MOTOR` until RAW re-entry, mirroring watchdog semantics)? What
  host-visible signal reports it (the v0 error taxonomy has no code;
  `config_out_of_range` is unused)? And its cost is operational: one bad frame
  from a sloppy host aborts an entire calibration run. Rejected.
- **Treating malformed bodies identically to out-of-range values** — rejected
  as a category error: CRC-passed corruption / host logic error is a different
  failure class from a decodable out-of-band value; malformed bodies keep the
  silent-drop behavior with no liveness refresh.

## Consequences

- `arlobot-protocol-v0.md` carries the **v0.7** header stamp, the §3.2
  decode-gated watchdog row, the §3.4 B2-scope clarification, the §4 message-map
  note, the §5.2 validation policy, and the §8 conformance hook. No framing,
  message, key, or error-code change; `protocol/spec.yaml` gains no new
  surface.
- `firmware/core/modectl.c` clamps at ingest (bead arlobot-my8.2);
  `modectl.h` defines `ARLO_RAW_PWM_MAX_US` and states the rule in its rule
  summary, including the accepted energize semantics.
- `firmware/core/session.c` gates `raw_motor_liveness` on a successful
  `arlo_raw_motor_decode` (bead arlobot-my8.5), mirroring the modectl
  watchdog semantics exactly.
- Unit coverage: `test_modectl` covers in-range passthrough, above/below-bound
  clamping through both the settle-hold store and the direct-apply paths,
  clamped-frame energize and watchdog refresh, and the malformed silent drop
  (`test_raw_pwm_clamp_at_ingest`, `test_raw_malformed_dropped`,
  `test_s2_raw_ping_malformed_no_refresh`); `test_session` covers the
  decode-gated counter (`test_raw_motor_liveness_counter`). The §8 hook maps
  the S2 halves to sim-level acceptance.
- **Accepted residual risk:** because `RAW_MOTOR` is ACK-exempt, a persistently
  buggy host can drive at the ±500 µs envelope limit indefinitely and the
  violation is invisible on the link. This is the price of CLAMP's tolerance
  and was accepted with the decision; the watchdog remains the only stop
  mechanism, unchanged.
