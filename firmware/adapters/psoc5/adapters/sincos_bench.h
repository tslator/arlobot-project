/* sincos_bench.h — PSoC 5 wall-clock timing harness for arlo_sincos
 * (arlobot-a4r, closes the ADR-0013 "wall clock unmeasured" caveat).
 *
 * Measures arlo_sincos (which includes the static arlo_wrap_pi reduction
 * on every path) on Cortex-M3 silicon using the DWT cycle counter, so no
 * external instrumentation and no new Creator components are required.
 * Results are published to the volatile `arlo_bench` struct for readback
 * through the Creator debugger live-watch; `ready` holds
 * ARLO_BENCH_READY_MAGIC only after the full sweep completes.
 *
 * The harness adds no libm/libc/heap use (integer + core float only).
 * Call it from main() before the superloop; it masks interrupts for the
 * duration of the sweep (sub-second at any supported SysClk).
 *
 * Cycle counts are raw CPU cycles. Convert to time with the design's
 * SysClk from firmware.cydwr (Clock Debugger shows the live value);
 * the a4r session ran SysClk = 24 MHz, so the 20 ms tick budget
 * (B10) is 480,000 cycles.
 */
#ifndef SINCOS_BENCH_H
#define SINCOS_BENCH_H

#include <stdint.h>

/* Written last; read this before trusting any other field. */
#define ARLO_BENCH_READY_MAGIC 0xA4B7C0DEu

typedef struct {
    uint32_t min_cycles;    /* per-call, loop overhead already subtracted */
    uint32_t max_cycles;    /* per-call worst case — the number the AC wants */
    uint32_t total_cycles;  /* sum over `iterations` calls */
    uint32_t iterations;
} ArloBenchStat;

typedef struct {
    uint32_t ready;          /* ARLO_BENCH_READY_MAGIC when complete */
    uint32_t loop_overhead;  /* cycles subtracted from every measurement */
    ArloBenchStat typical;   /* |theta| <= pi: the integrator's real path */
    ArloBenchStat wrap_far;  /* large finite theta: k-step, 0 corrections */
    ArloBenchStat corr_1;    /* exactly 1 correction subtraction/addition */
    ArloBenchStat corr_2;    /* exactly 2 — unreachable (exhaustive float32
                              * scan); never run, iterations stays 0 as a
                              * tripwire if the wrap is ever changed */
    ArloBenchStat corr_3;    /* exactly 3 — same (the ADR's "<= 3" is a
                              * proven bound, not a reachable count) */
    ArloBenchStat nan_class; /* NaN, +-Inf, |theta| >= 2^27 guard path */
    ArloBenchStat overall;   /* min/max across every measured call */
} ArloBenchResult;

/* Zeroed until arlo_sincos_bench() runs. Volatile so the debugger can
 * live-watch it and the compiler cannot reorder or elide the writes. */
extern volatile ArloBenchResult arlo_bench;

/* Runs the full sweep. Non-reentrant; call once at startup. */
void arlo_sincos_bench(void);

#endif /* SINCOS_BENCH_H */
