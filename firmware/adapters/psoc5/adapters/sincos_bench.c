/* sincos_bench.c — PSoC 5 wall-clock timing of arlo_sincos (arlobot-a4r).
 *
 * Method: the Cortex-M3 DWT cycle counter (CYCCNT) counts CPU cycles and
 * is enabled via DEMCR.TRCENA + DWT_CTRL.CYCCNTENA — no debug probe needs
 * to be attached and no Creator design components are added. Each probe
 * input is timed with a CYCCNT read pair around the arlo_sincos call;
 * the read-pair + loop overhead is measured separately with an empty loop
 * and subtracted from every sample. Interrupts are masked for the sweep
 * (the bench runs before the superloop, so nothing is pending anyway).
 *
 * Path coverage (see a4r report for the reachability analysis):
 *   typical   |theta| <= pi — the odometry integrator's real path
 *   wrap_far  large finite theta, k-step lands inside [-pi, pi] (0 corrections)
 *   corr_1    theta whose k-step residual forces exactly 1 correction
 *   corr_2    exactly 2 corrections — UNREACHABLE per exhaustive float32
 *             scan of [2^21, 2^27) plus random sweep; never run, stays at
 *             iterations == 0 as a tripwire if the wrap is ever changed
 *   corr_3    exactly 3 — same (the ADR's "<= 3" is a proven bound, not a
 *             reachable count)
 *   nan_class NaN, +-Inf, |theta| >= 2^27 guard path
 *
 * Inputs are stored as uint32_t bit patterns so the probe set is exact
 * and independent of compiler float-literal handling. arlo_wrap_pi is
 * static in odom.c and is timed as part of every arlo_sincos path.
 */
#include "project.h"

#include "odom.h"
#include "sincos_bench.h"

#define BENCH_REPS 256u

volatile ArloBenchResult arlo_bench;

/* Sink so the optimizer cannot delete the calls under -O1/-Os. */
static volatile float bench_sink;

/* --- probe input sets (IEEE-754 float32 bit patterns) ------------------- */

/* |theta| <= pi, incl. both zeros, pi and pi/2 endpoints. */
static const uint32_t bench_typical[] = {
    0x00000000u, 0x80000000u, /* +-0        */
    0x3DCCCCCDu, 0xBDCCCCCDu, /* +-0.1      */
    0x3F800000u, 0xBF800000u, /* +-1.0      */
    0x3FC90FDBu, 0xBFC90FDBu, /* +-pi/2     */
    0x40490FDBu, 0xC0490FDBu, /* +-pi       */
    0x402DF3B6u, 0xC02DF3B6u, /* +-2.71828  */
};

/* large finite theta whose k-step lands inside [-pi, pi]: exercises the
 * soft-float divide and int-cvt at magnitude without corrections. */
static const uint32_t bench_wrap_far[] = {
    0x40CC430Eu, 0xC0CC430Eu, /* +-6.3831855 (2pi + 0.1) */
    0x441D1462u, 0xC41D1462u, /* +-628.3185  (100 pi)    */
    0x49742400u, 0xC9742400u, /* +-1.0e6f              */
    0x4BFBC520u, 0xCBFBC520u, /* +-3.3e7f              */
};

/* theta whose k-step residual falls just outside +/-pi, forcing exactly
 * one correction subtraction/addition (verified offline in float32). */
static const uint32_t bench_corr_1[] = {
    0x4646F380u, 0xC646F380u, /* +-12732.875   (smallest |theta| found) */
    0x4ADACAB2u,              /*  7169369.0                             */
    0xCB027B6Au,              /* -8551274.0                             */
    0xCAC2DE81u,              /* -6385472.5                             */
    0xCAE632E7u,              /* -7543155.5                             */
};

/* corr_2 / corr_3 have no probe set: unreachable per the exhaustive
 * float32 scan (tools/measure_sincos_reachability.py). Their stat slots
 * stay at iterations == 0 as tripwires if the wrap ever changes. */

/* NaN, +-Inf, and the |theta| >= 2^27 guard (both boundary values). */
static const uint32_t bench_nan_class[] = {
    0x4D000000u, 0xCD000000u, /* +-2^27 (guard boundary) */
    0x7149F2CAu, 0xF149F2CAu, /* +-1e30f               */
    0x7FC00000u,              /* quiet NaN             */
    0x7F800000u, 0xFF800000u, /* +-Inf                 */
};

/* --- measurement core ---------------------------------------------------- */

static void bench_reset(volatile ArloBenchStat *st) {
    st->min_cycles = 0xFFFFFFFFu;
    st->max_cycles = 0u;
    st->total_cycles = 0u;
    st->iterations = 0u;
}

/* Cycles consumed by the timing scaffold itself: two CYCCNT reads, the
 * sink store, and loop bookkeeping, with no call between the reads. */
static uint32_t bench_overhead(void) {
    uint32_t best = 0xFFFFFFFFu;
    uint32_t r;
    for (r = 0; r < 64u; r++) {
        union {
            uint32_t u;
            float f;
        } in;
        float s = 0.0f, c = 0.0f;
        uint32_t t0, dt;
        in.u = 0x3F800000u;
        t0 = DWT->CYCCNT;
        dt = DWT->CYCCNT - t0;
        bench_sink = s + c;
        if (dt < best) {
            best = dt;
        }
    }
    return best;
}

static void bench_run(const uint32_t *inputs, uint32_t n, uint32_t overhead,
                      volatile ArloBenchStat *st) {
    uint32_t r, i;
    for (r = 0; r < BENCH_REPS; r++) {
        for (i = 0; i < n; i++) {
            union {
                uint32_t u;
                float f;
            } in;
            float s = 0.0f, c = 0.0f;
            uint32_t t0, dt;
            in.u = inputs[i];
            t0 = DWT->CYCCNT;
            arlo_sincos(in.f, &s, &c);
            dt = DWT->CYCCNT - t0;
            bench_sink = s + c;
            dt = (dt > overhead) ? (dt - overhead) : 0u;
            if (dt < st->min_cycles) {
                st->min_cycles = dt;
            }
            if (dt > st->max_cycles) {
                st->max_cycles = dt;
            }
            st->total_cycles += dt;
            st->iterations++;
            if (dt < arlo_bench.overall.min_cycles) {
                arlo_bench.overall.min_cycles = dt;
            }
            if (dt > arlo_bench.overall.max_cycles) {
                arlo_bench.overall.max_cycles = dt;
            }
            arlo_bench.overall.total_cycles += dt;
            arlo_bench.overall.iterations++;
        }
    }
}

void arlo_sincos_bench(void) {
    uint32_t primask = __get_PRIMASK();
    uint32_t overhead;

    /* DWT cycle counter: TRCENA (bus access) then CYCCNTENA (counting). */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0u;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    __disable_irq();

    arlo_bench.ready = 0u;
    bench_reset(&arlo_bench.typical);
    bench_reset(&arlo_bench.wrap_far);
    bench_reset(&arlo_bench.corr_1);
    bench_reset(&arlo_bench.corr_2);
    bench_reset(&arlo_bench.corr_3);
    bench_reset(&arlo_bench.nan_class);
    bench_reset(&arlo_bench.overall);

    overhead = bench_overhead();
    arlo_bench.loop_overhead = overhead;

    bench_run(bench_typical, sizeof(bench_typical) / sizeof(uint32_t),
              overhead, &arlo_bench.typical);
    bench_run(bench_wrap_far, sizeof(bench_wrap_far) / sizeof(uint32_t),
              overhead, &arlo_bench.wrap_far);
    bench_run(bench_corr_1, sizeof(bench_corr_1) / sizeof(uint32_t), overhead,
              &arlo_bench.corr_1);
    /* corr_2 / corr_3: never run — no reachable inputs, stats stay at
     * iterations == 0 (see header comment and a4r report) */
    bench_run(bench_nan_class, sizeof(bench_nan_class) / sizeof(uint32_t),
              overhead, &arlo_bench.nan_class);

    __set_PRIMASK(primask);

    arlo_bench.ready = ARLO_BENCH_READY_MAGIC;
}
