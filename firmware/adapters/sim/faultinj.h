/* faultinj.h — sim fault-injection hooks (cal-capture-v0 §10 fault case:
 * a wheel stalls during the cal capture).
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
 * S5 superloop hang too, so plant-stall-only runs use the dedicated pins
 * below (or set only the seed).
 *
 * Plant-stall-only window pins: when the seed envelope
 * cannot reach a target window (e.g. cal-capture §10 mid-ladder stalls),
 * ARLO_SIM_STALL_START_MS=<ms> (0..10000, boot-relative) and
 * ARLO_SIM_STALL_DURATION_MS=<ms> (0..5000) pin the stall window directly
 * WITHOUT arming the S5 hang — the S5 path stays gated solely on
 * ARLO_SIM_STALL_AFTER_MS. The pins override the seed/AFTER start and the
 * seed duration when set (a pinned start of 0 is a real pin); unset or
 * empty keeps the seed envelope byte-identical. main.c validates the pins
 * at startup and refuses boot (exit 2) on an invalid value.
 *
 * Alternatively, ARLO_SIM_STALL_TRIGGER_CPS=<cps> (1..8000) starts the
 * window when the selected wheel's positive raw plant speed first reaches
 * that threshold. It cannot be combined with STALL_START_MS. The duration
 * pin still applies; no stall occurs if the threshold is never reached.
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
 * boot-relative tick clock (the value control_tick holds at the tick).
 * NULL plant is a no-op. During the stall window the hook mutates the
 * stalled wheel in place: cps/omega/cps_meas/acc zeroed and enc pinned
 * to the count at the last tick before the window. */
void arlo_faultinj_plant_hook(arlo_sim_plant_t *plant, uint32_t uptime_ms);

/* Loop-timing hook: call once per control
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

/* Encoder-spike hook: call once per
 * control tick from main.c control_tick immediately after
 * arlo_faultinj_plant_hook() (same #ifdef), before the enc reads. Adds a
 * fixed +1000-count jump to the LEFT plant encoder on each of N
 * consecutive ticks (mutates plant->left.enc in place; NULL plant is a
 * no-op), so that tick's delta reads 50 000 cps at the 20 ms
 * tick — far over ARLO_SAFETY_ENC_MAX_CPS (8000, safety-v0 §6). The
 * monitor substitutes the wheel's previous rate (motion stays sane) and
 * bumps enc_spike_count; a run of 5+ raises encoder_implausible.
 * One-shot, env-armed once per process:
 *   ARLO_SIM_ENC_SPIKE_AFTER_MS=<ms>  required to arm; boot-relative
 *       uptime delay before the first spiked tick (unset = no-op),
 *   ARLO_SIM_ENC_SPIKE_TICKS=<n>      consecutive ticks to spike
 *       (default 1). The S9 smoke case arms 1 (single substituted
 *       spike, no fault); S10 arms 6 (run of 5 latches the fault). */
void arlo_faultinj_enc_hook(arlo_sim_plant_t *plant, uint32_t uptime_ms);

/* NVM commit-latency hook: call from the sim's write_rows op wrapper
 * (main.c's sim_nvm_write_rows) once per write_rows call. The blob core's
 * commit loop is row-granular (one write_rows per row), so this fires
 * once per row. ARLO_SIM_NVM_ROW_DELAY_MS=<ms> (1..50) arms the injection
 * once per process; while armed every row write/erase busy-waits <ms>
 * first (the loop-block lb_busy_wait precedent — same monotonic clock the
 * sim's now_ms reads), modeling the PSoC worst-case row timing: 20 ms/row
 * puts a 10-row CAL commit at ~200 ms, inside the 500 ms save-ACK budget
 * (safety-v0 §4 S17), and a 64-row NVM_ERASE at ~1.3 s (S18 — survivable
 * only because the core feeds the WDT between rows, ADR-0031). Unset or
 * invalid = no-op. Unlike the one-shot loop-block schedule this stays
 * armed for the process lifetime — every commit sees the delay (the smoke
 * case drives exactly one). The sim's nvm_file backend has no latency
 * guarantee, so this explicit injection is the only way S17/S18's
 * worst-case timing is exercisable in the sim. */
void arlo_faultinj_nvm_hook(void);

/* NVM erase-row hook: call from the sim's erase_rows op wrapper
 * (main.c's sim_nvm_erase_rows) once per erase_rows call; applies the
 * same ARLO_SIM_NVM_ROW_DELAY_MS per-row delay as the write hook (S18's
 * worst-case erase needs erase latency too), then checks the one-shot
 * failure arm ARLO_SIM_NVM_ERASE_FAIL_ROW=<row> (0..63): the single-row
 * erase of that row fails exactly ONCE and the arm disarms — a transient
 * failure, so a re-issued NVM_ERASE succeeds (nvram-blob T18: the fault
 * is not sticky beyond the reboot). Returns 1 = fail this row (the caller
 * returns false WITHOUT touching the medium), 0 = proceed. Unarmed = 0. */
int arlo_faultinj_nvm_erase_hook(uint16_t off, uint16_t n_rows);

/* Ops feed-hook gate: ARLO_SIM_NVM_NO_FEED=1 arms once per process and
 * makes the sim's ops feed hook a no-op (main.c's sim_nvm_feed). This is
 * the S18 negative control: with the same row delay that a fed erase
 * survives, an unfed erase must trip the 200 ms sim WDT — proving the
 * per-row feed hook (not luck) is what keeps the watchdog quiet.
 * Unset or invalid = 0 (feed passes through). */
int arlo_faultinj_nvm_no_feed(void);

/* Low-voltage event injection (arlobot-thlj.3): ARLO_SIM_LVD_AFTER_MS=<ms>
 * (1..600000, boot-relative port uptime — the same clock as the stall
 * pins) arms a ONE-SHOT low-voltage event: the hook returns 1 exactly
 * once, on the first poll at or after <ms>, mirroring the PSoC sticky-bit
 * semantics (the first consumer to poll consumes the latch). This is how
 * the sim demonstrates the core's LVD consumers end-to-end: the control-
 * tick poll and the inter-row polls of the blocking commit/erase loops
 * (core/app.c, core/nvmcore.c). Unset or invalid = always 0. */
int arlo_faultinj_lvd_hook(uint32_t uptime_ms);

/* Boot-fault marker (safety-v0 §2 case S6): returns
 * the taxonomy code the fi build must latch at boot from
 * ARLO_SIM_BOOT_FAULT. Only "hard_fault" is modelled (code 3 -> mask bit
 * 2, 0x0004); unset returns 0 and an unknown value warns and returns 0.
 * The caller (main.c) owns the arlo_safety_boot_latch + modectl mirror
 * and pushes the FAULT frame once a client is connected. */
unsigned arlo_faultinj_boot_fault_code(void);

/* Test seams (test/test_faultinj.c): arm() derives and installs the
 * schedule for `seed` (start_ms_override == 0 keeps the seed-derived
 * start), disarm() disables injection, schedule() reports the currently
 * installed (post-pin) schedule — each out-param may be NULL if unwanted
 * (wheel: 0 = left, 1 = right). */
void arlo_faultinj_arm(uint32_t seed, uint32_t start_ms_override);
void arlo_faultinj_disarm(void);
void arlo_faultinj_schedule(int *wheel_out, uint32_t *start_ms_out, uint32_t *duration_ms_out);

/* Startup validation of the plant-stall-only pins:
 * returns 0 when the start, duration and trigger pins are valid, -1 when
 * a pin is invalid or start and trigger are both set (the error has been
 * reported on stderr). main.c calls this before serving and refuses boot
 * (exit 2) on -1; the pins themselves are applied by the env arming and
 * never arm the S5 hang. */
int arlo_faultinj_stall_pin_check(void);

/* Test seam: run the plant-stall env arming now (the once-per-process
 * lazy self-arm latch is consumed). Returns 0 when armed cleanly or the
 * seed is unset (unset seed short-circuits before pins are consulted),
 * -1 only when the seed is set and a pin var is invalid. Boot pin
 * validation is main.c's separate arlo_faultinj_stall_pin_check() gate. */
int arlo_faultinj_rearm_from_env(void);

#endif /* ARLO_FAULT_INJECTION */

#endif /* ARLOBOT_SIM_FAULTINJ_H */
