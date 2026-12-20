# ADR-0013 — No libm in `arlobot_core`; core-internal `arlo_sincos` (decision A6)

**Status:** Accepted (2026-12-20)
**Source:** [repo-plan-v0 §3.1 A6, §7 E4](../specs/repo-plan-v0.md)

## Context

`arlobot_core` is pure C11 with no OS/libc dependencies beyond `<stdint.h>`/`<string.h>`.
Differential-drive odometry needs trig for heading integration. Linking libm would
break the no-libc rule and re-open the PSoC Creator soft-float libm link/code-size
question on the embedded build.

## Decision

`arlobot_core` does **not** link libm. Odometry uses a core-internal
`arlo_sincos(float theta, float *s, float *c)` (in `odom.c`): wrap θ to [−π, π] with
explicit arithmetic (no `fmod`), fold to [0, π/2] by symmetry, and evaluate a
7th-order odd minimax polynomial for sin in `float` (cos via `sin(π/2 − x)`).
**Specified error bound: max absolute error ≤ 5e-7 per component over the full
domain** — at 1 m/s that is ≤ 2e-8 m position error per 20 ms tick, negligible
against encoder quantization. libm may be linked **only in host test binaries** to
verify the bound. The approximation must compile warning-free under `-Werror`.

## Consequences

- The no-libc rule stands unchanged across both build topologies (CMake host/sim and
  PSoC Creator).
- `test_odom` sweeps θ over [−π, π] (step ≤ 0.001 rad plus seeded random angles)
  against libm and integrates a circular reference trajectory versus libm ground
  truth — the bound is enforced, not assumed.
- Related timing discipline (decision B10): PID and odom integration use a fixed
  per-tick dt (nominal 20 ms), never wall-clock deltas, so an NVRAM commit stall
  degrades to skipped ticks rather than one giant integration step.
