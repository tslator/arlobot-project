# ADR-0013 — No libm in `arlobot_core`; core-internal `arlo_sincos` (decision A6)

**Status:** Accepted (2026-12-20); amended 2026-12-22, 2026-12-25, and 2026-12-26; 2026-12-25 amendment accepted as-written by maintainer (Tim Slator) 2026-12-26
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

## Amendment (2026-12-22, arlobot-x85.5.2 / E4-i)

The polynomial order in the Decision is **9th-order odd minimax**, not 7th.
A 7th-order odd minimax on [0, π/2] has a provable minimax lower bound of
**5.89e-7** (float evaluation 7.5e-7), which exceeds this ADR's own 5e-7
error bound — the specified order could not satisfy the specified contract.
The implemented 9th-order polynomial measures a **float worst case of
2.1e-7** over the full domain. The **5e-7 max absolute error bound remains
the binding contract**; only the order used to meet it changed. Evidence:
bead arlobot-x85.5.2 (commit 960d367).

## Amendment (2026-12-25, independent review of the `arlo_sincos` wrap)

Two clarifications to the Decision, each stating what the prescribed
float-arithmetic wrap can actually guarantee:

1. **The 5e-7 bound is specified over |θ| ≤ 2π.** "Full domain" was never
   attainable by the prescribed float wrap: beyond 2π every reduction step
   rounds, and the original repeated-subtraction loop measured ~3 rad error
   at 1e6f (the current O(1) reduction measures ~0.017 rad — better, but
   still unbounded). No float-only reduction can guarantee 5e-7 once
   ulp(θ) approaches 2π. The odometry integrator only ever calls
   `arlo_sincos` with θ normalized to (−π, π], so the tick-level
   position-error rationale above is unchanged. For
   2π < |θ| < 2^27 the wrap terminates in O(1) with finite,
   gracefully-degrading output (no accuracy bound).
2. **NaN, ±Inf, and every |θ| ≥ 2^27 return NaN for both components.** At
   2^27 the float ulp is 16 > 2π: such inputs do not resolve an angle
   modulo a full turn, and repeated subtraction provably stalls there
   (t − 2π rounds back to t). The wrap is now a bounded O(1) reduction
   (integer-rounded two-pi step plus ≤ 3 correction subtractions), so
   **every input terminates** — a hard requirement for the fixed 20 ms
   tick (B10). Operation count is O(1); wall-clock timing on the PSoC 5
   target is not separately measured (soft-float, no libm call).

Evidence: bead arlobot-bd4; `test_odom`
`test_huge_finite_angle_returns_nan` / `test_large_finite_angle`.

## Amendment (2026-12-26, arlobot-a4r — measured wall clock closes item 2's caveat)

Item 2's "wall-clock timing on the PSoC 5 target is not separately
measured" is now measured. On CY8C5888LTI-LP097 silicon at SysClk
24 MHz, using the DWT `CYCCNT` cycle counter (`arlo_sincos_bench`,
overhead-subtracted, 256 reps per probe):

- **Worst case across every reachable path: 2675 cycles = 111.5 µs =
  0.56 % of the 480,000-cycle 20 ms tick** (~180× margin).
- Typical integrator path (|θ| ≤ π): mean 2152 cycles (89.7 µs).
- The correction loop's "≤ 3" is a proven bound, not a reachable count:
  an exhaustive float32 scan of 2^21 ≤ |θ| < 2^27 (both signs) plus a
  random sweep of the rest shows only **0 or 1 corrections are ever
  reachable**; the measured 1-correction worst case (2675 cycles) is
  therefore the true worst case.

Method, probe sets, and reproduction steps:
[docs/reports/a4r-sincos-psoc5-timing.md](../reports/a4r-sincos-psoc5-timing.md);
harness `firmware/adapters/psoc5/adapters/sincos_bench.{c,h}`;
reachability tool `tools/measure_sincos_reachability.py`.
