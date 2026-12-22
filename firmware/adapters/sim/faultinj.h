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

/* Test seams (test/test_faultinj.c): arm() derives and installs the
 * schedule for `seed` (start_ms_override == 0 keeps the seed-derived
 * start), disarm() disables injection, schedule() reports the derived
 * schedule (wheel: 0 = left, 1 = right) for assertions. */
void arlo_faultinj_arm(uint32_t seed, uint32_t start_ms_override);
void arlo_faultinj_disarm(void);
void arlo_faultinj_schedule(int *wheel_out, uint32_t *start_ms_out, uint32_t *duration_ms_out);

#endif /* ARLO_FAULT_INJECTION */

#endif /* ARLOBOT_SIM_FAULTINJ_H */
