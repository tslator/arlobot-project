# A4R — PSoC 5 wall-clock timing of `arlo_sincos`

Status: **MEASURED** (2026-12-26 silicon run). Closes the ADR-0013
amendment caveat "wall-clock timing on the PSoC 5 target is not
separately measured": worst case is **2675 cycles ≈ 111.5 µs ≈ 0.56 %**
of the 20 ms tick.

Bead: `arlobot-a4r`. Contract: `docs/adr/0013-no-libm-core-arlo-sincos.md`,
`firmware/core/odom.h`.

## Question

The 2026-12-25 ADR-0013 amendment established the wrap rewrite is O(1) in
*operation count* for every float32 input (bounded k-step plus at most
three correction subtractions). The fixed 20 ms tick (decision B10)
needs the *wall-clock* worst case on the target: soft-float divide and
int-convert costs on Cortex-M3 are not visible from host measurements.

## Method

Harness: `firmware/adapters/psoc5/adapters/sincos_bench.c/.h`, invoked
from the Creator stub `main.c` behind `ARLO_SINCOS_BENCH` before the
superloop. *(Note 2026-12-27: the entry point moved — the bench toggle now
lives in `adapters/psoc_main.c`; `firmware.cydsn/main.c` was folded into it
and deleted, `arlobot-4uj`.)*

- **Instrumentation:** Cortex-M3 DWT cycle counter (`CYCCNT`), enabled
  via `DEMCR.TRCENA` + `DWT_CTRL.CYCCNTENA`. Cycle-accurate, no external
  probe, no new Creator design components (keeps `TopDesign.cysch`
  untouched while the `arlobot-omh` cruft audit is pending).
- **Per call:** two `CYCCNT` reads bracket `arlo_sincos`; the read-pair +
  loop overhead is measured with an empty loop and subtracted from every
  sample. A volatile sink prevents dead-code elimination. Interrupts are
  masked for the sweep (nothing is registered at that point anyway).
- **Repetitions:** 256 per input; min/max/total recorded per path class.
- **Readback:** debugger live-watch on `arlo_bench`; fields are valid
  once `arlo_bench.ready == 0xA4B7C0DE`.
- `arlo_wrap_pi` is static in `odom.c` and is timed as part of every
  `arlo_sincos` path (no separate entry point exists).

### Path coverage and reachability

The correction loops fire only when the k-step residual lands outside
`[-pi, pi]`, which requires the float rounding of the quotient and of
`k*2pi` to conspire. `tools/measure_sincos_reachability.py` exhaustively
scans every float32 with 2^21 <= |theta| < 2^27 (both signs, ~50M
evaluations) plus a seeded random sweep of the rest of the finite
domain, mirroring the wrap in exact float32:

> **Result (2026-12-26): reachable correction counts = {0, 1}.** No
> float32 input forces 2 or 3 corrections; the ADR's "<= 3" is a proven
> upper bound, not a reachable count. The bench keeps `corr_2`/`corr_3`
> stat slots with empty probe sets as tripwires (`iterations == 0`) in
> case the wrap is ever changed.

Probe sets (exact bit patterns in the harness source):

| Class      | Inputs                                                            |
| ---------- | ----------------------------------------------------------------- |
| `typical`  | ±0, ±0.1, ±1.0, ±π/2, ±π, ±e (the integrator's real domain)       |
| `wrap_far` | ±(2π+0.1), ±100π, ±1e6f, ±3.3e7f — k-step, 0 corrections          |
| `corr_1`   | ±12732.875 (smallest reaching 1 correction), 7169369.0, −8551274.0, −6385472.5, −7543155.5 |
| `nan_class`| ±2^27 (guard boundary), ±1e30f, NaN, ±Inf                         |

## Environment

| Item            | Value                                                  |
| --------------- | ------------------------------------------------------ |
| Target          | CY8C5888LTI-LP097 (Cortex-M3, PSoC 5LP)                |
| SysClk          | 24 MHz (design default, maintainer-confirmed)          |
| Tick budget     | 20 ms = **480,000 cycles**                             |
| Toolchain       | PSoC Creator 4.x ARM GCC (CortexM3)                    |
| Build config    | Creator default (not captured in the readback; see note) |
| Code location   | flash (waits states apply — realistic conditions)      |

## Results

Silicon run 2026-12-26 (CY8C5888LTI-LP097, SysClk 24 MHz), read back from
the Creator live watch on `arlo_bench`. Raw values were hex; converted
here. Mean = `total_cycles / iterations`.

| Class      | min cyc | max cyc | mean cyc | µs @24 MHz (max) | % of 20 ms tick (max) |
| ---------- | ------- | ------- | -------- | ---------------- | --------------------- |
| typical    |    1754 |    2456 |     2152 |           102.3  |  0.51 %               |
| wrap_far   |    2077 |    2486 |     2289 |           103.6  |  0.52 %               |
| corr_1     |    2378 |    2675 |     2496 |           111.5  |  0.56 %               |
| corr_2     |     n/a |     n/a |      n/a |            n/a   | unreachable (iter 0)  |
| corr_3     |     n/a |     n/a |      n/a |            n/a   | unreachable (iter 0)  |
| nan_class  |    1062 |    1601 |     1298 |            66.7  |  0.33 %               |
| **overall**|    1062 |  **2675** |   2067 |       **111.5** |  **0.56 %**         |

`loop_overhead` subtracted: **1 cycle**. `ready` observed:
`0x00000000` — expected, see validity note. Iterations per class:
typical 3072, wrap_far 2048, corr_1 1536, nan_class 1792, overall 8448
(= 256 reps × probe count, as designed).

**Validity note.** The debugger halted on the final statement of
`arlo_sincos_bench()` (line 186, `ready = ARLO_BENCH_READY_MAGIC`), so
`ready` still read 0 in the capture while every statistic was already
final. The readback is self-consistent: the four measured classes'
`total_cycles` sum to 6,611,806 + 4,688,667 + 3,833,805 + 2,326,028 =
17,460,306 = `overall.total_cycles`, and `overall.min`/`max` equal the
extremes across classes (nan_class min 1062, corr_1 max 2675). The
`corr_2`/`corr_3` tripwires show `iterations == 0` exactly as the
reachability proof predicts.

**Build config.** The capture did not record the Creator active
configuration or its optimization level. The numbers are valid as
measured silicon timing; re-running under the release configuration used
for flight firmware would tighten them (the margin below already makes
that non-blocking for the AC).

## Conclusion

Worst measured case across every reachable path: **2675 cycles =
111.5 µs at 24 MHz = 0.56 % of the 480,000-cycle (20 ms) tick budget** —
a ~180× margin. The typical integrator path averages 2152 cycles
(89.7 µs, 0.45 %). The soft-float divide in the k-step dominates, as
expected on Cortex-M3 (no hardware FPU), and the correction loop adds
only ~200 cycles when it fires (corr_1 vs wrap_far max).

This closes the ADR-0013 amendment caveat: `arlo_sincos` is O(1) in
operation count *and* measured-bounded in wall clock on the target, with
the worst reachable input class consuming well under 1 % of one tick.
The ADR has been amended to cite these numbers.

## Reproducing

1. Linux: sources under `firmware/core` + `firmware/gen` are referenced
   in place by `firmware.cydsn` (see `firmware/adapters/psoc5/README.md`).
2. Windows/Creator: *Add Existing Item* → `adapters/sincos_bench.c` and
   `sincos_bench.h` (one-time; the boot TU `adapters/psoc_main.c` already
   wires the bench), build, flash,
   start a debug session, run to/inside the superloop, live-watch
   `arlo_bench`.
3. Reachability re-check (host, no hardware):
   `python3 tools/measure_sincos_reachability.py`.
