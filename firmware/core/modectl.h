/* modectl.h — mode FSM core + estop latch (protocol §5.2/§5.3,
 * safety-v0 §3/§8) + RAW two-step arm, RAW watchdog and settle hold
 * (§5.2 RAW bullet, §3.2 RAW watchdog row, safety-v0 §3 settle hold:
 * sim cases S2/S12/S13).
 *
 * Pure-C11 module: owns the IDLE/PID/RAW mode state, the safety latches
 * (estop_latched, nvm_error, fw_fault), and the observable motor-enable
 * outputs (relay_on, pwm_center) as plain state — no hardware calls, no
 * ports/ dependency. Commands arrive as decoded (msg_id, seq, body)
 * triples (the framing reader + session have already validated the frame
 * and the §2/§3.3 gates); replies leave as fully encoded ACK/NACK wire
 * frames through the output sink, exactly like the session module.
 *
 * Rules implemented here (§5.2, safety-v0 §8):
 *  - IDLE accepts System/Config/SET_MODE/ESTOP_CLEAR plus ESTOP (v0.2:
 *    ESTOP is accepted in EVERY mode; in IDLE it still latches, so a
 *    surprise mode entry is blocked — safety-v0 §8). Other Control-class
 *    commands in IDLE -> NACK(WRONG_MODE) (err 3).
 *  - SET_MODE transitions follow the §5.2 diagram: IDLE -> PID, IDLE ->
 *    RAW, PID/RAW -> IDLE. A direct PID <-> RAW swap is not a diagram
 *    transition: it is NACK(WRONG_MODE) and must route through IDLE.
 *    SET_MODE to the current mode is an idempotent ACK no-op (no entry
 *    occurs, so no latch check, no hooks, no relay change).
 *  - Mode entry into PID/RAW is blocked while latched: NACK(ESTOP_ACTIVE)
 *    (err 4), NACK(NVM_ERROR) (err 6), NACK(FW_FAULT) (err 11), checked
 *    in that order (the §5.2 enumeration order) when several latch at
 *    once.
 *  - ESTOP (any mode): ACK, then relay cut + PWM center + latch
 *    (active modes also drop to IDLE, §5.2). Only ESTOP_CLEAR with the
 *    §4 magic 0x53544F50 ("STOP", ARLO_ESTOP_CLEAR_MAGIC in the codec)
 *    releases the latch; a wrong magic or malformed body is
 *    NACK(BAD_PAYLOAD) and leaves the latch set. ESTOP_CLEAR is accepted
 *    in every mode and changes nothing but the latch.
 *  - ACK-then-act (protocol §3 convention, as in session.c): the ACK is
 *    emitted BEFORE the state effect is applied.
 *
 * Latch inputs are plain state setters: the real sources — physical
 * ESTOP input, NVRAM load fault, loop_overrun fw_fault (safety-v0
 * §4/§5) — are wired by the integration layer, which additionally forces
 * IDLE when they fire while driving; the setters here only record the
 * latch state that gates mode entry.
 *
 * RAW two-step arm + watchdog + settle hold (§5.2 RAW bullet, §3.2
 * RAW watchdog row, safety-v0 §3; sim cases S2/S12/S13):
 *  - SET_MODE(RAW) only ARMS (raw_armed); the motors energize on the
 *    first RAW_MOTOR with nonzero PWM (raw_energized). While armed or
 *    energized, 200 ms (ARLO_RAW_WATCHDOG_MS) without a valid RAW_MOTOR
 *    or PING zeroes the motors and drops to IDLE through the same exit
 *    path as force-IDLE (exit hook fires exactly once); the expiry is
 *    observable as raw_expired in IDLE; a successful entry into PID or
 *    RAW clears it. RAW_MOTOR is never ACKed (B2: fire-and-forget),
 *    so handling it emits nothing and reports ARLO_MODECTL_RAW_MOTOR;
 *    outside RAW mode it stays NOT_CONTROL (the session owns its liveness
 *    accounting, protocol B2 — modectl stays independent of session.c).
 *  - RAW PWM clamp (CLAMP policy): at ingest, each RAW_MOTOR offset is
 *    saturated to ±ARLO_RAW_PWM_MAX_US (500 µs) BEFORE the energize
 *    test, the settle-hold store, and the watchdog liveness refresh, so
 *    a clamped frame behaves exactly like an in-range one: it refreshes
 *    the watchdog and energizes on nonzero clamped PWM (a saturated
 *    ±32767 µs request still energizes — accepted under CLAMP, and
 *    consistent with CMD_VEL clamping and the PID output saturation in
 *    pid.h). Malformed (undecodable) bodies keep the previous behavior:
 *    silent drop, no liveness refresh, no energize.
 *  - Settle hold (safety-v0 §3, S13): ARLO_SETTLE_HOLD_MS (500 ms,
 *    compile-time constant — deliberately not a config key) after relay
 *    energizes, off-center PWM output is refused: the RAW request is
 *    remembered but the applied output (pwm_l_us/pwm_r_us, offsets from
 *    the 1500 µs center) stays centered until the window elapses, then
 *    the remembered request is applied automatically.
 *  - Timestamps: commands carry no clock, so RAW_MOTOR/PING/relay-on are
 *    stamped with the most recent arlo_modectl_tick(now_ms) value
 *    (last_tick_ms). The 50 Hz tick therefore quantizes the watchdog and
 *    settle windows by at most one tick period, early (safe) side.
 *
 * PID CMD_VEL timeout + ramp-to-zero (§3.2 "PID command timeout"
 * row, §5.2 PID bullet; safety-v0 sim case S1):
 *  - The first accepted CMD_VEL in PID arms a 2.0 s timeout (the
 *    tmo.cmd_s default, ARLO_PID_CMD_TIMEOUT_MS); every further accepted
 *    CMD_VEL refreshes it, stamped from the last tick exactly like the
 *    RAW watchdog. After the timeout elapses the commanded velocity
 *    ramps to zero through the injectable accel-limiter callback
 *    (arlo_modectl_set_ramp_to_zero; arlo_pid_modectl_ramp_fn in pid.h
 *    is the shipped limiter adapter — the
 *    callback runs once per tick and reports completion with its return
 *    value; NULL completes immediately), then the mode auto-exits to
 *    IDLE through the same exit path as force-IDLE (exit hook fires
 *    exactly once, nothing emitted). cmd_timeout_active records the
 *    ramp (STATUS bit 1, §5.1). A CMD_VEL accepted during the ramp
 *    cancels it and re-arms the timeout. No timeout runs in IDLE/RAW,
 *    and none runs in PID before the first accepted CMD_VEL (there is
 *    no setpoint to time out yet).
 *
 * CMD_VEL non-finite payload guard (safety-v0 §7 Amendment C22, protocol
 * Amendment v0.8 — precedence is normative):
 *  - A CMD_VEL whose body decodes (exactly 8 bytes) but carries a NaN or
 *    ±inf in either f32 word is NACK(BAD_PAYLOAD) in EVERY mode — the
 *    finiteness check runs BEFORE the PID mode gate, never
 *    NACK(WRONG_MODE) — and touches no timeout bookkeeping (the cmd
 *    timeout is not refreshed, so a NaN-flooding host still times out
 *    at 2 s, S11). The check inspects the raw little-endian binary32
 *    bytes (exponent-all-ones test) before any decode, so no float is
 *    ever formed: no libm, no arithmetic, independent of rounding mode
 *    and -ffast-math. An UNDECODABLE body keeps the §5.2 mode rules:
 *    NACK(WRONG_MODE) outside PID, NACK(BAD_PAYLOAD) inside PID, and
 *    never counts as a non-finite reject. reject_reason reports
 *    NONFINITE for exactly this guard and resets per call so the
 *    dispatcher can count only these in cmd_reject_count (C22).
 *
 * Scope boundaries (integration points):
 *  - CMD_VEL clamping to lim.v_max/lim.w_max and the accel ramp are
 *    applied downstream of this module (the
 *    dispatcher and the PID pipeline in pid.h); the settle_hold flag is
 *    shared (PID off-center output must
 *    respect it too), and arlo_modectl_tick(now_ms) is the periodic
 *    entry point the timeout owner evaluates from.
 *  - arlo_modectl_force_idle() matches the session's §2.2 force-IDLE hook
 *    contract (applies only from PID/RAW; emits nothing) so the
 *    integrator can wire it directly.
 *  - RAW_MOTOR (0x34) is not Control-class: it reports NOT_CONTROL here;
 *    the session owns its liveness accounting (protocol B2) and modectl
 *    owns its mode gating/watchdog.
 *  - CMD_VEL/ODOM_CLEAR/ENC_CLEAR that pass the mode gate are ACKed here
 *    and reported ACCEPTED: the effects (PID setpoint, odom/encoder
 *    resets) belong to the dispatcher and the PID/odometry paths.
 *
 * Emitted frames use envelope seq 0 (as in session.h): §1.2 reserves the
 * free-running seq for host commands; ACK/NACK carry ref_id/ref_seq.
 *
 * No libc beyond stdint/stddef/string; time arrives only as the now_ms
 * parameter of arlo_modectl_tick.
 */
/* design: arlobot-protocol-v0 §5.2/§5.3 */
/* design: safety-v0 §3/§8 */
#ifndef ARLOBOT_MODECTL_H
#define ARLOBOT_MODECTL_H

#include <stddef.h>
#include <stdint.h>

#include "arlobot_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Result of arlo_modectl_command(). */
typedef enum {
    ARLO_MODECTL_CONSUMED = 0,    /* modectl-owned command (SET_MODE/ESTOP/
                                   * ESTOP_CLEAR): exactly one ACK or NACK was
                                   * emitted and any effect is already applied */
    ARLO_MODECTL_ACCEPTED = 1,    /* gated Control command that passed the mode
                                   * gate (CMD_VEL in PID, ODOM_CLEAR,
                                   * ENC_CLEAR): ACK emitted; the dispatcher
                                   * applies the command's own effect */
    ARLO_MODECTL_REJECTED = 2,    /* NACK emitted, no state change, no effect */
    ARLO_MODECTL_NOT_CONTROL = 3, /* not a Control-class (0x1) command:
                                   * System/Config/Calibration/etc. — modectl
                                   * did not look at it, the dispatcher routes
                                   * it (IDLE accepts System/Config per §5.2) */
    ARLO_MODECTL_RAW_MOTOR = 4    /* RAW_MOTOR (0x34) handled in RAW mode:
                                   * two-step arm / settle hold / watchdog
                                   * refresh applied per §5.2. Nothing was
                                   * emitted: RAW_MOTOR is never ACKed (B2
                                   * fire-and-forget), and a post-expiry or
                                   * malformed frame is silently dropped. */
} arlo_modectl_result_t;

/* Reason for the most recent arlo_modectl_command() call's rejection, as
 * reported by arlo_modectl_reject_reason(). Reset to NONE at the top of
 * every call; only the CMD_VEL non-finite guard (safety-v0 §7 C22) sets
 * NONFINITE, so the dispatcher can distinguish non-finite rejects — the
 * only ones that count in cmd_reject_count — from malformed-body
 * BAD_PAYLOADs and every other NACK. */
typedef enum {
    ARLO_MODECTL_REJECT_NONE = 0,     /* this call was not a non-finite
                                       * CMD_VEL reject */
    ARLO_MODECTL_REJECT_NONFINITE = 1 /* CMD_VEL with a NaN/±inf f32 word:
                                       * NACK(BAD_PAYLOAD) emitted before
                                       * the mode gate, no timeout
                                       * bookkeeping touched */
} arlo_modectl_reject_reason_t;

/* Output sink: called once per emitted frame with the fully encoded wire
 * frame (arlo_frame_encode output: COBS body + trailing 0x00 delimiter).
 * The buffer is valid only for the duration of the call; copy it if it
 * must outlive it. */
typedef void (*arlo_modectl_sink)(void *user, const uint8_t *frame, size_t frame_len);

/* Mode-transition hook: fired with the mode being
 * entered (entry) or left (exit). Only active modes (PID/RAW) have hooks:
 * entry fires on IDLE -> PID/RAW (settle-hold start, RAW watchdog arm,
 * PID cmd-timeout start), exit fires on PID/RAW -> IDLE for ANY route
 * (SET_MODE(IDLE), ESTOP, force-IDLE, and the RAW-watchdog and
 * PID-timeout auto-exits). IDLE itself is the safe resting state and
 * never fires. */
typedef void (*arlo_modectl_mode_hook_fn)(void *user, uint8_t mode);

/* Accel-limiter ramp-to-zero callback: while the PID CMD_VEL timeout
 * ramp runs, arlo_modectl_tick calls it once per tick. Return 0 while
 * the ramp is still bringing the commanded velocity down, 1 once it has
 * reached zero — modectl then auto-exits to IDLE through the mode-exit
 * path. NULL means the ramp completes immediately (the expiry drops
 * straight to IDLE). The shipped adapter is arlo_pid_modectl_ramp_fn
 * (pid.h), bound with arlo_modectl_set_ramp_to_zero(). */
typedef int (*arlo_modectl_ramp_fn)(void *user);

/* RAW-mode watchdog (§3.2 row "RAW-mode watchdog", §5.2 RAW bullet):
 * 200 ms without a valid RAW_MOTOR or PING while armed or energized →
 * zero motors → IDLE. Compile-time constant here; the tmo.raw_watchdog_ms
 * config key (ROM bounds [50, 500], safety-v0 §7 C5) is applied by the
 * integrator if it ever needs a non-default value. */
#define ARLO_RAW_WATCHDOG_MS 200U

/* RAW PWM clamp bound (CLAMP policy — see the rule summary): a
 * RAW_MOTOR offset outside [-ARLO_RAW_PWM_MAX_US, +ARLO_RAW_PWM_MAX_US]
 * saturates to the bound at ingest and the frame is then applied like
 * any valid frame. Shared integer constant for the ingest validation;
 * deliberately separate from the PID output domain in pid.h
 * (ARLO_PID_CMD_CPS_MAX: the PID commands wheel cps and the calibration
 * table maps that to the same ±500 µs actuator range, a different
 * quantity). */
#define ARLO_RAW_PWM_MAX_US 500

/* Settle hold (safety-v0 §3): off-center PWM output is refused until this
 * long after the relay energizes, then the remembered request is applied
 * (S13). Compile-time constant by spec — deliberately NOT a config key
 * (the frozen 76-byte config blob has no room for it). */
#define ARLO_SETTLE_HOLD_MS 500U

/* PID CMD_VEL timeout (§3.2 "PID command timeout" row, §5.2 PID bullet):
 * 2.0 s without an accepted CMD_VEL while the timeout is armed in PID →
 * ramp the commanded velocity to zero through the accel-limiter
 * callback → IDLE. This is the tmo.cmd_s default (config key 0x0400,
 * ROM bounds [0.2, 10] s, safety-v0 §7); like the RAW watchdog it is a
 * compile-time constant here and the integrator applies a non-default
 * config value when that wiring lands. */
#define ARLO_PID_CMD_TIMEOUT_MS 2000U

/* Mode FSM + latch state. Exposed so callers can embed or statically
 * allocate it; treat the sink/hook fields as integrator-owned. */
typedef struct arlo_modectl {
    /* Current mode: an arlo_mode value (ARLO_MODE_IDLE/PID/RAW). */
    uint8_t mode;
    /* Safety latches (§5.2, safety-v0 §5/§8): each blocks PID/RAW entry
     * with its own NACK code; estop_latched releases only via ESTOP_CLEAR
     * with the magic. */
    unsigned estop_latched;
    unsigned nvm_error;
    unsigned fw_fault;
    /* Observable outputs (hardware calls are the adapter's job, driven by
     * these): relay_on = motor relay closed; pwm_center = PWM held at the
     * 1500 µs center; pwm_l_us/pwm_r_us = the applied RAW PWM as offsets
     * from the center (0 = 1500 µs, RAW mode ±500 µs), so pwm_center is
     * exactly (pwm_l_us == 0 && pwm_r_us == 0). Entry into PID/RAW sets
     * relay_on and keeps pwm_center set through the settle hold; the RAW
     * path clears pwm_center only when it applies off-center PWM after
     * the settle window elapses (safety-v0 §3, S13); the PID path
     * must respect settle_hold the same way. ESTOP/IDLE/watchdog-expiry
     * always give relay_on = 0, pwm_center = 1, pwm_l_us = pwm_r_us = 0. */
    unsigned relay_on;
    unsigned pwm_center;
    int16_t pwm_l_us;
    int16_t pwm_r_us;
    /* RAW sub-state (§5.2 two-step arm): SET_MODE(RAW) sets raw_armed;
     * the first RAW_MOTOR with nonzero PWM clears it and sets
     * raw_energized. raw_expired records the watchdog expiry: it is set
     * when the 200 ms watchdog zeroes the motors and drops to IDLE, and
     * it remains set in IDLE until a successful entry into PID or RAW
     * clears it (S2). raw_armed and raw_energized are cleared on exit
     * from an active mode. */
    unsigned raw_armed;
    unsigned raw_energized;
    unsigned raw_expired;
    /* Settle hold (safety-v0 §3): 1 from relay-on until
     * ARLO_SETTLE_HOLD_MS after relay_on_ms elapses in tick. While set,
     * a RAW_MOTOR request is remembered in pwm_l_req_us/pwm_r_req_us
     * (pwm_req_pending) but the applied output stays centered; when the
     * window elapses the remembered request is applied (S13). */
    unsigned settle_hold;
    unsigned pwm_req_pending;
    int16_t pwm_l_req_us;
    int16_t pwm_r_req_us;
    /* Watchdog/settle timestamps, stamped from the most recent tick
     * (commands carry no clock — see the header note): relay_on_ms =
     * relay energized, raw_last_alive_ms = last valid RAW_MOTOR or PING.
     * Compare with wrap-safe unsigned deltas against tick(now_ms). */
    uint32_t relay_on_ms;
    uint32_t raw_last_alive_ms;
    /* PID CMD_VEL timeout (§3.2/§5.2, safety-v0 S1): pid_cmd_active is set
     * by the first accepted CMD_VEL in PID and refreshed by each one
     * (pid_last_cmd_ms stamped from the last tick, like the RAW
     * watchdog). After ARLO_PID_CMD_TIMEOUT_MS without a refresh the
     * ramp runs (pid_ramping and cmd_timeout_active set —
     * cmd_timeout_active is STATUS bit 1, §5.1) and the mode auto-exits
     * to IDLE when the ramp callback reports completion. A CMD_VEL
     * accepted during the ramp cancels it and re-arms. All zero outside
     * PID (cleared on every exit_to_idle). */
    unsigned pid_cmd_active;
    unsigned pid_ramping;
    unsigned cmd_timeout_active;
    uint32_t pid_last_cmd_ms;
    /* Last now_ms passed to arlo_modectl_tick (wrap-safe delta math per
     * protocol §9); recorded for the watchdog/timeout checks. */
    uint32_t last_tick_ms;
    /* Reject reason for the most recent arlo_modectl_command() call
     * (arlo_modectl_reject_reason_t): reset to NONE at the top of every
     * call, set only by the CMD_VEL non-finite guard (safety-v0 §7 C22).
     * Read it after a REJECTED result to decide whether the reject counts
     * in cmd_reject_count. */
    arlo_modectl_reject_reason_t reject_reason;
    arlo_modectl_mode_hook_fn on_mode_entry;
    void *on_mode_entry_user;
    arlo_modectl_mode_hook_fn on_mode_exit;
    void *on_mode_exit_user;
    /* Accel-limiter ramp-to-zero callback (see arlo_modectl_ramp_fn):
     * integrator-owned, like the mode hooks; NULL = immediate ramp
     * completion. */
    arlo_modectl_ramp_fn ramp_to_zero;
    void *ramp_to_zero_user;
    arlo_modectl_sink sink;
    void *user;
} arlo_modectl_t;

/* Initialize (or reset) the mode FSM to the IDLE-safe state: mode IDLE,
 * relay off, PWM centered, no latches (safety-v0 §3 boot table: init
 * terminates IDLE-safe). sink may be NULL to run modectl as a pure state
 * machine with no frame delivery. Mode hooks start unset (see
 * arlo_modectl_set_mode_hooks). */
void arlo_modectl_init(arlo_modectl_t *m, arlo_modectl_sink sink, void *user);

/* Install the mode-entry/exit hooks (see arlo_modectl_mode_hook_fn).
 * Either callback may be NULL to skip that hook; users are passed back
 * verbatim. NULL module is a no-op. */
void arlo_modectl_set_mode_hooks(arlo_modectl_t *m, arlo_modectl_mode_hook_fn on_entry,
                                 void *on_entry_user, arlo_modectl_mode_hook_fn on_exit,
                                 void *on_exit_user);

/* Install the accel-limiter ramp-to-zero callback (see
 * arlo_modectl_ramp_fn): fired once per tick while the PID CMD_VEL
 * timeout ramp runs, and its 1-return triggers the auto-exit to IDLE.
 * NULL fn restores the immediate-completion default; user is passed back
 * verbatim. NULL module is a no-op. */
void arlo_modectl_set_ramp_to_zero(arlo_modectl_t *m, arlo_modectl_ramp_fn fn, void *user);

/* Handle one command from the dispatcher: classify it against §5.2 and
 * apply the mode/latch/RAW rules. Control-class (0x1) commands follow the
 * FSM rules; RAW_MOTOR (0x34) in RAW mode is handled here (two-step arm,
 * settle hold, watchdog refresh; never answered, protocol B2) and reports
 * ARLO_MODECTL_RAW_MOTOR — outside RAW it stays NOT_CONTROL (the session
 * owns its liveness accounting). PING refreshes the RAW watchdog
 * timestamp while in RAW and still reports NOT_CONTROL (the session
 * answers it). System/Config/Calibration/other ids report
 * ARLO_MODECTL_NOT_CONTROL and are untouched (IDLE accepts System/Config
 * per §5.2). Exactly one ACK or NACK is emitted per ACKed-class Control
 * command (they are all §3.4 ACKed-class). A NULL module returns
 * ARLO_MODECTL_NOT_CONTROL. Body validation is command-specific; a
 * zero-length body may be valid, but a NULL body is not generally a no-op. */
arlo_modectl_result_t arlo_modectl_command(arlo_modectl_t *m, uint8_t msg_id, uint8_t seq,
                                           const uint8_t *body, size_t body_len);

/* Reject reason recorded by the most recent arlo_modectl_command() call
 * on this module (arlo_modectl_reject_reason_t): reset to
 * ARLO_MODECTL_REJECT_NONE at the top of every call and set to
 * ARLO_MODECTL_REJECT_NONFINITE only when the CMD_VEL non-finite guard
 * rejected (safety-v0 §7 C22) — the only rejects that count in
 * cmd_reject_count. Meaningful only after a call returned
 * ARLO_MODECTL_REJECTED; any other result leaves it NONE. NULL module
 * reports NONE. */
arlo_modectl_reject_reason_t arlo_modectl_reject_reason(const arlo_modectl_t *m);

/* Latch input setters (plain state setters — see the header note;
 * the integration layer wiring real sources adds the force-IDLE
 * behavior on top).
 * Setting estop_latched directly models the latched outcome of ESTOP;
 * protocol-visible behavior is identical to the ESTOP command minus the
 * ACK. Clearing estop_latched this way bypasses the ESTOP_CLEAR magic
 * gate and is for the NVRAM/boot paths only — the protocol release path
 * is ESTOP_CLEAR. NULL module is a no-op. */
void arlo_modectl_set_estop_latched(arlo_modectl_t *m, unsigned latched);
void arlo_modectl_set_nvm_error(arlo_modectl_t *m, unsigned active);
void arlo_modectl_set_fw_fault(arlo_modectl_t *m, unsigned active);

/* Force IDLE (zero PWM, relay off): applies only when the mode is PID or
 * RAW, emits nothing, and never touches latches. Matches the session's
 * §2.2 force-IDLE handover hook contract (session.h), so the integrator
 * wires it directly as the force_idle callback. NULL module is a no-op. */
void arlo_modectl_force_idle(arlo_modectl_t *m);

/* Periodic entry point (the 50 Hz control task calls it with the boot
 * clock). Evaluates the RAW watchdog (zero motors → IDLE exactly once,
 * raw_expired set), the settle-hold release (applies the remembered
 * RAW request), and the PID CMD_VEL timeout (runs the ramp callback once
 * per tick after expiry; auto-exits to IDLE through the same exit path
 * as force-IDLE when it reports completion). Commands timestamp
 * themselves against the most recent now_ms. NULL module is a no-op. */
void arlo_modectl_tick(arlo_modectl_t *m, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_MODECTL_H */
