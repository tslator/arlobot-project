# ADR-0039 — CMD_VEL finiteness check precedes the PID mode gate; only non-finite rejects count

**Status:** Accepted (2026-12-26)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
safety-v0 **Amendment C22** (§7, S11) ·
arlobot-protocol-v0 **Amendment v0.8** (§4, §5.2) ·
[ADR-0038](0038-raw-motor-clamp-policy.md) (precedent: decodable-value vs
malformed-body are separate failure classes) ·
beads: arlobot-ev2 (adjudication epic), arlobot-ev2.1 (the C22/v0.8
amendments), arlobot-ev2.2 (core guard + `reject_reason` channel),
arlobot-ev2.4 (sim dispatcher counts via `reject_reason`), arlobot-ev2.5
(test suite), arlobot-ev2.7 (this ADR)

## Context

`CMD_VEL` (0x10) carries two `f32` fields. safety-v0 §7 has long pinned the
non-finite guard — NaN/inf payload → `NACK(BAD_PAYLOAD)`, stored command
untouched, `cmd_age_ms` **not** refreshed, rejection counted in
`cmd_reject_count` — but never stated the guard's order relative to the PID
mode gate (protocol §5.2: `CMD_VEL` is PID-only; other modes answer
`NACK(WRONG_MODE)`). The unqualified wording admitted two readings:
finiteness-first (a NaN payload is a payload defect in every mode) versus
mode-gate-first (outside PID the mode rule answers first and the payload is
never inspected).

The sim resolved the ambiguity silently: the adapter dispatcher applied the
finiteness pre-guard ahead of modectl's mode gate, so a non-finite `CMD_VEL`
in IDLE or RAW got `NACK(BAD_PAYLOAD)` and bumped `cmd_reject_count`. The
host-visible precedence was therefore implementation accident — the same gap
class ADR-0038 closed for `RAW_MOTOR`. Three facts bounded the adjudication
(beads arlobot-ev2):

- **§7's wording is unqualified.** It states `NACK(BAD_PAYLOAD)` for a
  NaN/inf `CMD_VEL` with no mode restriction — the finiteness-first reading
  is the spec-text reading.
- **The implemented sim behavior already matched that reading.** Codifying it
  is a clarification of existing behavior, not a change: no host sees a
  different NACK code than before.
- **Malformed (undecodable) bodies are a different failure class from
  decodable non-finite values** — the ADR-0038 distinction. They were decided
  separately, including whether each counts in `cmd_reject_count`.

## Decision

Owner adjudication of 2026-12-26, stamped into `safety-v0.md` as
**Amendment C22 (2026-12-26)** (§7, S11 row) and mirrored in
`arlobot-protocol-v0.md` as **Amendment v0.8 (2026-12-26)** (§4 message map
and 0x50 `FAULT` counter note, §5.2 IDLE rules).

### Finiteness precedes the mode gate

Stamped into safety-v0 §7:

> The finiteness check runs **before** the PID mode gate, so a decodable
> NaN/inf `CMD_VEL` is `NACK(BAD_PAYLOAD)` in **every** mode (IDLE and RAW
> included), never `NACK(WRONG_MODE)`. An **undecodable** body outside PID
> keeps `NACK(WRONG_MODE)`: the mode gate is what rejects it (protocol §5.2
> mode rules), and the finiteness check never sees a body it cannot decode.

### Counter semantics: only non-finite rejections count

Stamped into safety-v0 §7 and protocol §4 (0x50 `FAULT`):

> Only non-finite payload rejections increment `cmd_reject_count`.
> Malformed (undecodable) bodies never count — neither the out-of-PID
> `NACK(WRONG_MODE)` nor the in-PID `NACK(BAD_PAYLOAD)` for a body that
> fails to decode.

Notes on the decision:

- **No timeout bookkeeping is touched by a rejection** (unchanged §7 rule,
  now explicitly ordered): the cmd timeout is not refreshed and a ramp
  already started is not cancelled, so a NaN-flooding host still times out
  at 2 s (S11).
- **The counter reports payload hygiene, not mode misuse:** a non-finite
  `CMD_VEL` rejected in IDLE or RAW still counts, because the counted event
  is "host sent a corrupt velocity payload", which is true in every mode.
- **Clarification, not behavior change:** no framing, message, key, or
  error-code change; `BAD_PAYLOAD` and `WRONG_MODE` already existed. The
  amendments stamp what the sim already did.

### The guard lives in the core command path (follow-up, arlobot-ev2.2)

The amendments noted the guard as adapter-owned with the core move tracked as
follow-up; that move is now implemented in `firmware/core/modectl.c`
(defense-in-depth — every adapter gets the guard by construction):

- **Raw-byte exponent-all-ones test** (`f32_raw_nonfinite`): the two `f32`
  words are inspected as raw little-endian binary32 bytes before any decode,
  so no float is ever formed — pure integer byte arithmetic, no libm,
  independent of rounding mode and `-ffast-math` (the old sim form
  `x != x || (x != 0 && x + x == x)` is fragile under `-ffast-math`, and
  `isnan`/`isinf` are off the table in float-free cores). Exponent-all-ones
  catches ±inf and NaN — quiet **or** signaling — without raising a
  floating-point invalid exception.
- **Order inside the `ARLO_MSG_CMD_VEL` case:** length validation first (an
  undecodable body → `BAD_PAYLOAD` in PID / `WRONG_MODE` outside, per the
  §5.2 mode rules), then the finiteness guard, then the mode gate — exactly
  the C22 precedence.
- **`reject_reason` channel** (`arlo_modectl_reject_reason`): reset to
  `NONE` at the top of every `arlo_modectl_command()` call and set to
  `NONFINITE` only by this guard, so the dispatcher can count exactly the
  counted rejects. The sim dispatcher (arlobot-ev2.4) dropped its adapter
  pre-guard and calls `arlo_safety_cmd_reject()` only when a rejected call
  reported `NONFINITE`; `safety.h` now states detection is modectl-owned and
  counting is dispatcher-owned.

## Rejected alternatives

- **Mode-gate-first precedence** (outside PID the mode rule answers
  `WRONG_MODE` and the payload is never inspected) — contradicts §7's
  unqualified wording, would *change* the established sim's host-visible
  NACK code for a case hosts already see as `BAD_PAYLOAD`, and makes the
  counter semantics ambiguous (a NaN flood from the wrong mode would be
  invisible in `cmd_reject_count`). Rejected.
- **Counting every `CMD_VEL` rejection in `cmd_reject_count`** — conflates
  host mode confusion (`WRONG_MODE`) with payload corruption, contradicting
  §7, which documents the counter as the NaN/inf guard's counter; malformed
  bodies are a separate failure class per the ADR-0038 precedent. Rejected.
- **Leaving the guard adapter-owned only** — each adapter would re-implement
  a safety-relevant check (the sim's `sim_float_bad` pre-guard), and a future
  PSoC adapter could silently omit it. The core-path move (arlobot-ev2 epic)
  makes the guard structural; the adapter keeps only the counting hook.
  Rejected in favor of the core guard.
- **A float-based check in the core** (`isnan`/`isinf` need libm; the `x != x`
  idiom breaks under `-ffast-math`) — the raw-byte exponent test is exact for
  the binary32 wire format and keeps the core float-free. Rejected.

## Consequences

- `safety-v0.md` carries the **C22** header stamp, the §7 precedence and
  counter bullets, the updated S11 row (same result in IDLE/RAW, reject
  counts), and the footer decision line.
- `arlobot-protocol-v0.md` carries the **v0.8** header stamp, the §4 0x10
  row NACK-ordering note, the §4 0x50 `FAULT` counter clarification, and the
  §5.2 IDLE qualification. No framing, message, key, or error-code change;
  `protocol/spec.yaml` gains no new surface.
- `firmware/core/modectl.c` runs length validation → finiteness guard → mode
  gate in the `CMD_VEL` case and exposes `arlo_modectl_reject_reason()`;
  `modectl.h` states the rule in its rule summary and the `reject_reason`
  contract; `firmware/core/safety.h` records the detection/counting split.
- `firmware/adapters/sim/main.c` no longer pre-guards `CMD_VEL`; it counts a
  reject only when `arlo_modectl_command()` returned `REJECTED` with
  `reject_reason == NONFINITE`.
- Unit coverage (`test/test_modectl.c`, arlobot-ev2.5): non-finite rejection
  in every mode from raw-bit vectors (sNaN/qNaN/±inf, either f32 word —
  `test_c22_nonfinite_rejected_in_every_mode`); undecodable body outside PID
  stays `WRONG_MODE` and uncounted
  (`test_c22_undecodable_outside_pid_stays_wrong_mode`); finite edge bit
  patterns (±FLT_MAX, denormals, ±0) accepted
  (`test_c22_finite_edges_accepted`); malformed in-PID `BAD_PAYLOAD` is not
  `NONFINITE` (`test_c22_malformed_in_pid_not_nonfinite`); and
  deadline preservation — the reject neither refreshes the timeout nor
  cancels a held-open ramp (`test_c22_deadline_preserved_ramp_held_open`,
  `test_c22_deadline_preserved_null_callback`,
  `test_c22_flood_never_refreshes_or_cancels`, S1/S11).
