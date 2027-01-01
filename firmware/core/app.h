/* =========================================================================
 * app.h — the firmware superloop policy (bead arlobot-8yy).
 *
 * This is the single implementation of the machine-independent superloop
 * policy that the sim and the PSoC target share: the fixed-period control
 * tick (20 ms, skip-missed-ticks re-prime — repo-plan E4/B10), the safety
 * wiring (tick, fault mirror, force-idle, event-driven FAULT push), the
 * NVRAM commit suspend windows (safety-v0 §4), the WDT feed points, the
 * framed-command dispatch (core/session.h), and the telemetry scheduling
 * (STATUS at 5 Hz plus the telem-key-gated ODOM / ENCODERS / SAMPLE
 * streams, protocol §4).
 *
 * The core discipline holds here like every other core module: pure C11,
 * no libc beyond <stdint.h>/<string.h>, no libm, no sockets, no threads,
 * no process APIs. It reaches the machine ONLY through the frozen port
 * contracts (firmware/ports/): link_read / link_write_all / link_flush,
 * time_ms, fault_wdt_feed, motor_set_pwm / motor_set_relay,
 * encoder_get_counts / encoder_clear. The NVRAM medium arrives as an
 * arlo_nvm_ops_t in the config (the sim binds its fault-injection
 * wrappers through it; NULL binds ports/nvm.h globals).
 *
 * What stays adapter-side (the sim's main.c is the reference shell):
 *   - process lifecycle: argv/env parsing, the poll() shell, the TCP
 *     listener/accept/refuse policy, client fd ownership, SIGPIPE policy;
 *   - the wall-clock source behind time_ms and the watchdog mechanism
 *     itself (the sim's monitor thread); the app only feeds the WDT at
 *     the policy's feed points and reports reboot requests;
 *   - reboot mechanics: arlo_app_step() returns 1 when the loop must
 *     reboot; the adapter runs the physical reset (the sim: drop the
 *     client, re-arm the WDT, then call arlo_app_boot());
 *   - fault-injection plumbing (the sim's faultinj hooks run inside its
 *     port adapters, i.e. inside the plant step behind motor_set_pwm,
 *     the encoder reads, and the nvm ops).
 *
 * Usage contract:
 *   arlo_app_init(&app, &cfg);        // once at power-on
 *   while (1) {
 *       if (arlo_app_step(&app)) {    // drain link, run due ticks
 *           // reboot requested (RESET / NVM_ERASE): boot FIRST while the
 *           // link is still open (a fault boot pushes its FAULT frame on
 *           // the wire before the sever, safety-v0 §3), then drop the
 *           // client, call arlo_app_link_down(), and re-arm the watchdog.
 *           arlo_app_boot(&app, cause);
 *           close_client(); arlo_app_link_down(&app); wdt_rearm();
 *       }
 *       if (arlo_app_take_tx_error(&app)) // link write failed: drop client
 *           ...;
 *       poll(..., arlo_app_timeout_ms(&app));
 *   }
 *   // link lifecycle (adapter calls on accept / client loss):
 *   arlo_app_link_up(&app);           // HELLO required before traffic
 *   arlo_app_link_down(&app);         // drop ≠ reboot: state survives
 * ========================================================================= */
#ifndef ARLO_CORE_APP_H
#define ARLO_CORE_APP_H

#include <stdbool.h>
#include <stdint.h>

#include "caltab.h"
#include "config.h"
#include "framing.h"
#include "modectl.h"
#include "nvmcore.h"
#include "odom.h"
#include "pid.h"
#include "safety.h"
#include "session.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The control tick period, ms (repo-plan §7, fixed-dt rule E4/B10). */
#define ARLO_APP_TICK_MS 20U

/* Upper bound for the poll timeout handed to the adapter (ms). The link
 * is drained every loop pass anyway, so this only bounds clock-skew
 * stalls; it matches the sim's historical SIM_POLL_TIMEOUT_MS. */
#define ARLO_APP_POLL_MAX_MS 100U

/* The app state. Exposed so callers can embed or statically allocate it;
 * arlo_app_init() fully installs it. */
typedef struct arlo_app {
    /* Core modules (the single instances the loop drives). */
    arlo_modectl_t modectl;
    arlo_safety_t safety;
    arlo_pid_t pid;
    arlo_nvm_t nvm;
    arlo_session_t session;
    arlo_framing_t reader;
    arlo_config_t cfg;

    /* Boot identity echoed in HELLO_ACK (copied from the config). */
    uint32_t board_id;
    uint8_t fw_major;
    uint8_t fw_minor;
    uint8_t fw_patch;
    const char *git_hash; /* exactly 8 bytes, adapter-owned storage */
    uint32_t build_date;
    /* Capability set declared at HELLO (C7): the adapter's static caps
     * OR'd with ARLO_CAP_CAL_TABLES_PRESENT when the process-boot nvm
     * boot found valid cal tables (fixed for the process lifetime,
     * matching the sim's historical session identity). */
    uint16_t caps;
    uint8_t caps_valid; /* 0 until the first boot derived caps */
    /* Telemetry ceiling from the adapter (sim: 100 Hz). */
    uint8_t max_sample_hz;

    /* Adapter bindings kept for re-boot (arlo_app_boot re-runs the boot
     * sequence with these). */
    const arlo_nvm_ops_t *nvm_ops;
    arlo_pid_params_t pid_params;
    arlo_pid_limits_t pid_limits;
    arlo_odom_params_t odom_params;

    /* Link state: 1 while a client connection carries protocol traffic
     * (adapter-driven; gates the boot-fault FAULT push). */
    unsigned link_up;

    /* Tick scheduling: the next tick deadline in time_ms() units. */
    uint32_t next_tick;

    /* Raw encoder counts as of the last tick and the previous counts for
     * the wrap-safe per-tick deltas fed to arlo_safety_enc_sample. */
    int32_t enc_l;
    int32_t enc_r;
    int32_t prev_enc_l;
    int32_t prev_enc_r;
    /* Sanitized wheel speeds (safety §6 substituted rate): cps (the
     * ENCODERS/SAMPLE wire domain) and m/s (the PID feedback domain). */
    int32_t meas_cps_l;
    int32_t meas_cps_r;
    float meas_l;
    float meas_r;
    /* Virtual encoder counts fed to the odometer (safety-v0 §6: the
     * odometer integrates the SANITIZED cps, never raw counts), with the
     * sub-count carry the plant's integrator uses. */
    int32_t virt_enc_l;
    int32_t virt_enc_r;
    float odom_acc_l;
    float odom_acc_r;

    /* Telemetry rate accumulators (telem.* hz fed per tick, emitted when
     * the accumulator crosses one tick period's budget; the overshoot
     * carries — see telem_due). */
    float telem_status_acc;
    float telem_odom_acc;
    float telem_enc_acc;
    float telem_sample_acc;

    /* Since-boot uptime the policy tracks (ms). */
    uint32_t uptime_ms;
    /* STATUS.packet_number (persists across a simulated reboot, matching
     * the sim's historical boot table) and the reader resync count seen
     * at the last STATUS (STATUS.resynced source; resets with the reader
     * at boot). */
    uint16_t status_pkt;
    uint32_t status_resync_last;

    /* The active config (CFG_SET applies immediately, protocol §7). */
    /* The committed cal-blob body (CAL_GET_TABLE source). */
    uint8_t cal_body[ARLO_NVM_CAL_PAYLOAD];
    /* The active per-wheel magnitude curves decoded from cal_body (the
     * final commanded-cps -> PWM stage in the control tick). n = 0 is
     * the §6 identity fallback; reloaded at boot, on CAL_WRITE_TABLE
     * commit and on CAL_CLEAR (see app.c caltabs_reload). */
    arlo_caltab_t cal_l;
    arlo_caltab_t cal_r;

    /* Sticky flags for the adapter:
     * - reboot_pending: a RESET / NVM_ERASE committed; the loop must
     *   reboot (arlo_app_take_reboot takes it).
     * - tx_error: a link_write_all returned DEAD (no link / peer gone /
     *   hard error); the adapter drops the client (the framing reader
     *   keeps its partial state). Backpressure (DROPPED) never sets
     *   this — protocol §1 keeps the session alive and loses frames. */
    unsigned reboot_pending;
    uint16_t reboot_code;
    unsigned tx_error;
    /* Diagnostic: frames the link refused with DROPPED (backpressure)
     * since boot. Never cleared; wraps like a free-running counter. */
    uint32_t tx_drops;
} arlo_app_t;

/* Boot configuration: everything the policy needs that is adapter- or
 * board-owned. The pointed-to storage (git hash, nvm ops) must outlive
 * init; the app copies the scalars and the small parameter structs. */
typedef struct {
    uint32_t board_id; /* HELLO_ACK board_id field */
    uint8_t fw_major;
    uint8_t fw_minor;
    uint8_t fw_patch;
    const char *git_hash; /* exactly 8 bytes (HELLO_ACK field 5) */
    uint32_t build_date;
    uint16_t caps;                 /* adapter's static capability bits */
    uint8_t max_sample_hz;         /* SAMPLE-rate ceiling advertised in HELLO_ACK */
    const arlo_nvm_ops_t *nvm_ops; /* NULL binds ports/nvm.h globals */
    /* Initial PID parameters/limits and odometer kinematics. The app
     * installs them at every boot (the live config store may override
     * pid/lim keys at runtime through CFG_SET; kin.* persists in the
     * store for its consumers, matching the sim's historical wiring).
     * pid_params/pid_limits may be NULL (the app keeps its zeroed
     * defaults until the store or CFG_SET supplies them); odom_params
     * is REQUIRED: the odometer divides by r, L and cpr every tick, so
     * it must be non-NULL with all three strictly positive. */
    const arlo_pid_params_t *pid_params;
    const arlo_pid_limits_t *pid_limits;
    const arlo_odom_params_t *odom_params; /* required, see above */
} arlo_app_cfg_t;

/* Install the app: binds every core module and runs the boot sequence
 * (nvm boot, config load, cal image, safety init) with a clean boot
 * cause. Call once at power-on. Preconditions (DBC_REQUIRE, labels 10..15
 * of the "app" module): app and cfg non-NULL, cfg->odom_params non-NULL
 * with r, L and cpr all strictly positive (a zero kinematic is a
 * zero-divisor in the odometer). */
void arlo_app_init(arlo_app_t *app, const arlo_app_cfg_t *cfg);

/* The boot sequence proper (what a physical reset re-runs): re-inits
 * modectl/safety/pid/config/session/framing, re-boots NVRAM, applies the
 * stored config, re-clears the encoders (the sim re-inits its plant),
 * zeroes the loop's measurement/telemetry ledgers, and latches
 * boot_code as a fault when nonzero (safety §5 codes: 2 = WDT, 6 = NVM
 * erase failed) — mirrored into modectl so the rebooted app stays
 * IDLE-blocked, with one FAULT frame pushed before the link is severed
 * (§3). The adapter calls this while the link is still open, then closes
 * the client and calls arlo_app_link_down(); the
 * sim passes the boot cause directly where the PSoC build would carry it
 * in a .noinit marker across the physical reset. */
void arlo_app_boot(arlo_app_t *app, uint16_t boot_code);

/* One superloop pass: drain the link through the framing reader and the
 * session dispatcher, flush replies, run the control tick if due, flush
 * again. The drain is bounded (arlobot-4jd6.10): it yields once the
 * control tick has become due or after a fixed number of reads, so
 * sustained input cannot starve the tick; undrained bytes stay on the
 * link for the next pass in arrival order. Returns 1 when a reboot was
 * requested (RESET / NVM_ERASE); the adapter then performs the reset and
 * calls arlo_app_boot(). When a reboot is pending this returns
 * immediately after flushing — no further ticks run (C21: the ACK's bytes
 * are already fully written). */
int arlo_app_step(arlo_app_t *app);

/* Milliseconds to wait for the next poll() timeout: the distance to the
 * next control tick, clamped to [1, ARLO_APP_POLL_MAX_MS]. */
uint32_t arlo_app_timeout_ms(const arlo_app_t *app);

/* Re-prime the tick clock to now + one tick (drops overdue ticks —
 * fixed-dt rule E4/B10). The adapter calls this after a sanctioned
 * external blocker (the sim's fault-injection loop stall) so the loop
 * resumes on a fresh period instead of bursting. */
void arlo_app_reprime_tick(arlo_app_t *app);

/* Link lifecycle (adapter: accept → link_up; EOF/error/close → link_down).
 * link_up flushes the framing decoder (a newcomer starts clean; the
 * protocol's HELLO gate itself is enforced by the session). link_down
 * returns the session to UNSYNC and flushes the decoder; plant/odometer/
 * fault state is NOT reset (a link drop is not a reboot). */
void arlo_app_link_up(arlo_app_t *app);
void arlo_app_link_down(arlo_app_t *app);

/* Takes-and-clears the reboot request: stores the reboot code (protocol
 * §4 RESET field) in *code when code is non-NULL. Returns 1 when a
 * reboot is pending. */
int arlo_app_take_reboot(arlo_app_t *app, uint16_t *code);

/* Takes-and-clears the tx_error flag (a link_write_all returned DEAD; the
 * adapter drops the client). DROPPED (backpressure) frames never set it —
 * they only increment the drop counter below. */
int arlo_app_take_tx_error(arlo_app_t *app);

/* Monotonic count of frames the link refused with DROPPED (backpressure)
 * since boot, including any adapter-side buffer evictions the port counts
 * (see link_usbuart_tx_drop_count for the psoc5 flush-cap source). */
uint32_t arlo_app_tx_drop_count(const arlo_app_t *app);

/* Pushes a FAULT frame now (adapter use: the S6 boot-fault injection
 * pushes the fault the app latched silently at boot, once a link
 * exists). */
void arlo_app_push_fault(arlo_app_t *app);

/* The 20 ms control tick body (public so an adapter's fault-injection
 * harness can drive it directly): modectl/safety ticks, PID/limiter,
 * actuator outputs, encoder read + sanitize, odometer, WDT feed,
 * telemetry scheduling. arlo_app_step() calls it when a tick is due. */
void arlo_app_control_tick(arlo_app_t *app);

#ifdef __cplusplus
}
#endif

#endif /* ARLO_CORE_APP_H */
