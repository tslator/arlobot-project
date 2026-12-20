> **Provenance** — Kind: `context-brief` · Raw interview input behind the frozen specs and ADRs. Imported 2026-12-20 from `/app/.opencode/plan/open-item-3-calibration-brief.md`. Superseded by the spec it fed; kept for audit trail only.

# Context Brief — Open Item 3: Calibration Capture Procedure (ArloBot Core)

You are starting a fresh planning discussion. Read this brief and
`/app/.opencode/plan/arlobot-protocol-v0.md`, and consult
`/workspace/docs/arlobot_freesoc/README.md` §7–8 plus `/workspace/arlobot_freesoc/source/cal.c`
(read-only reference) as needed. Then begin the discussion with the user: propose a
concrete capture-procedure design, then grill them with focused questions, one round
at a time (use the question tool). Write a final consolidated design doc into
`/app/.opencode/plan/` only when asked.

## Project context (locked decisions)

- Clean-slate reimplementation of `arlobot_freesoc`; ports-and-adapters pure-C core;
  PSoC5LP target + Linux sim binary speaking the identical protocol.
- Calibration split: **host computes tables, MCU stores + applies them** every 50 Hz
  control tick (CPS→PWM inverse derived from stored PWM→CPS points).
- Protocol v0 (frozen, see doc): RAW mode with two-step arm + 200 ms watchdog;
  `RAW_MOTOR` (i16 pwm µs, 1500 center ±500); `SAMPLE` telemetry stream
  (t_ms, pwm/cps/target per wheel) up to 100 Hz; `CAL_WRITE_TABLE` single-shot with
  embedded CRC; ≤16 points/motor, pwm strictly monotonic in [1000, 2000],
  cps in [0, 8000]; `CAL_CLEAR` → identity fallback; empty tables still drive.
- Console app scope: bring-up subset first (motor test, telemetry stream, cal
  read/write); PID tuning workflow and motion-validation profiles are deferred.
- Reference's menu-driven calibration half is dead code; only the table lookup is
  load-bearing. We are **redefining** the procedure host-side, not porting it.

## What open item 3 must decide

1. **Setpoint ladder**: which PWM points per motor (count ≤16, spacing, symmetric
   about 1500 µs center or one-direction only — does the HB-25 get driven both
   directions in normal operation? check reference `motor.c`/`cal.c` usage),
   including whether 1500 (stop) is a table point.
2. **Step timing**: dwell per point, settling criterion (e.g. rate variance over
   last N samples), aggregation (median/mean of window), how the host keeps the
   RAW watchdog fed (RAW_MOTOR cadence ≥ ~10 Hz) during a capture run.
3. **Direction & deadband**: reverse-direction points, deadband near center,
   monotonicity enforcement (raw points vs PAVA smoothing) before `CAL_WRITE_TABLE`.
4. **Quality gates**: stall/implausible-rate detection, retry policy, residual
   checks after fit, what makes a capture run fail and how it's reported.
5. **Physical preconditions**: wheels off ground / on a stand vs free-drive
   capture; host-app warnings and confirmation prompts; battery state caveats.
6. **CLI UX**: shape of `arlo cal capture ...` (per-motor vs both, point count,
   dwell, output file for raw samples, `--dry-run` preview of the table).
7. **Sim parity**: the same procedure must run against the sim plant (first-order
   motor lag + quantization); define what "good" looks like in sim.
8. **Storage round-trip**: after write, verify via `CAL_GET_TABLE` readback and a
   short validation spin (command known CPS, check measured CPS within tolerance).

## Deliverable of the discussion

A frozen `cal-capture-v0` design doc: ladder definition, timing/aggregation rules,
quality gates, failure semantics, CLI surface, sim acceptance criteria, and the
post-write validation flow.
