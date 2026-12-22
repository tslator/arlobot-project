/* faultinj.h — sim fault-injection hooks (bead arlobot-v71.1.4.2, S1-iv-b;
 * cal-capture-v0 §10 fault case: a wheel stalls during the cal capture).
 *
 * The whole module is compiled only under -DARLO_FAULT_INJECTION=1 (the
 * arlobot_sim_fi test build); the default arlobot_sim target excludes
 * faultinj.c entirely, and the CTest faultinj_symbol_check gate proves the
 * default binary carries no faultinj symbols.
 *
 * Injection model (follows the S5 env-var-armed precedent in main.c,
 * safety-v0 §9): ARLO_SIM_STALL_SEED=<n> arms a deterministic plant stall.
 * A small integer LCG (no libm, no RNG) derives from the seed:
 *   - which wheel stalls (left or right),
 *   - the stall start, 500..2500 ms after boot,
 *   - the stall duration, 200..1000 ms.
 * ARLO_SIM_STALL_AFTER_MS=<ms> (the S5 hook) additionally pins the plant
 * stall start to <ms> when set; note that in an fi build it still arms the
 * S5 superloop hang too, so plant-stall-only runs set only the seed.
 *
 * During the stall window the hook forces the stalled wheel to a dead stop
 * (cps = omega = cps_meas = 0, encoder count frozen at its value at the
 * last tick before the window) while the PWM stays applied — the
 * cal-capture stall model. Same seed => same derived schedule =>
 * bit-identical replay.
 */
#ifndef ARLOBOT_SIM_FAULTINJ_H
#define ARLOBOT_SIM_FAULTINJ_H

#ifdef ARLO_FAULT_INJECTION

#include <stdint.h>

#include "plant.h"

/* Plant-path hook: call once per control tick immediately after
 * arlo_sim_plant_step(), before the enc/meas reads (main.c control_tick).
 * Self-arms from the environment on the first call; a no-op when
 * ARLO_SIM_STALL_SEED is unset or invalid. `uptime_ms` is the sim's
 * boot-relative tick clock (the value control_tick holds at the tick). */
void arlo_faultinj_plant_hook(arlo_sim_plant_t *plant, uint32_t uptime_ms);

/* Loop-timing hook (bead arlobot-x85.7.3.1, E6-iii): call once per control
 * tick from the sim superloop (main.c control_tick, same #ifdef as the
 * plant hook). Busy-waits on the monotonic clock (the S5 sim_hang
 * precedent) on each of N consecutive ticks, so arlo_safety_tick measures
 * a >20 ms gap per blocked tick. One-shot, env-armed once per process:
 *   ARLO_SIM_LOOP_BLOCK_AFTER_MS=<ms>  required to arm; delay from the
 *       first hook call before the block schedule starts (unset = no-op),
 *   ARLO_SIM_LOOP_BLOCK_MS=<ms>        per-tick busy-wait (default 75),
 *   ARLO_SIM_LOOP_BLOCK_TICKS=<n>      consecutive ticks to block
 *       (default 1).
 * safety-v0 §4 counts one missed tick per late tick, so a loop_overrun
 * latch needs 5+ consecutive late ticks: the S3 smoke case arms a single
 * 75 ms block (gap ~95 ms: near-miss band, no fault) and S4 arms 6 x 25 ms
 * (~45 ms gaps: streak 5 latches loop_overrun, ~150 ms total
 * starvation). All blocks stay far under the 600 ms sim WDT, so the S5
 * full-hang model is untouched. */
void arlo_faultinj_loop_hook(void);

/* Test seams (test/test_faultinj.c): arm() derives and installs the
 * schedule for `seed` (start_ms_override == 0 keeps the seed-derived
 * start), disarm() disables injection, schedule() reports the derived
 * schedule (wheel: 0 = left, 1 = right) for assertions. */
void arlo_faultinj_arm(uint32_t seed, uint32_t start_ms_override);
void arlo_faultinj_disarm(void);
void arlo_faultinj_schedule(int *wheel_out, uint32_t *start_ms_out, uint32_t *duration_ms_out);

#endif /* ARLO_FAULT_INJECTION */

#endif /* ARLOBOT_SIM_FAULTINJ_H */
