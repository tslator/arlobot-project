/* modectl.h — mode FSM core + estop latch (bead workspace-x85.4.1,
 * protocol §5.2/§5.3, safety-v0 §3/§8).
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
 * Latch inputs are plain state setters for now (approved at the E3 split
 * gate): the real sources — physical ESTOP input, NVRAM load fault,
 * loop_overrun fw_fault (safety-v0 §4/§5) — are wired by later beads and
 * additionally force IDLE when they fire while driving; the setters here
 * only record the latch state that gates mode entry.
 *
 * Scope boundaries (E3b/E3c slot in without restructuring):
 *  - RAW two-step arm + 200 ms watchdog (§5.2/§3.2) and the PID CMD_VEL
 *    2 s timeout + clamping (§5.2, safety-v0 §7) are E3b/E3c. Hook
 *    points: the mode-entry/exit callbacks fire on every transition
 *    involving an active mode (settle-hold start, watchdog arm/disarm,
 *    cmd-timeout tracking), and arlo_modectl_tick(now_ms) is the periodic
 *    entry point the watchdog/timeout owners evaluate from.
 *  - arlo_modectl_force_idle() matches the session's §2.2 force-IDLE hook
 *    contract (applies only from PID/RAW; emits nothing) so the
 *    integrator can wire it directly.
 *  - RAW_MOTOR (0x34) is not Control-class: it reports NOT_CONTROL here;
 *    the session owns its liveness accounting (B2) and E3b owns its mode
 *    gating/watchdog.
 *  - CMD_VEL/ODOM_CLEAR/ENC_CLEAR that pass the mode gate are ACKed here
 *    and reported ACCEPTED: the effects (PID setpoint, odom/encoder
 *    resets) belong to the dispatcher and the E3c/odometry paths.
 *
 * Emitted frames use envelope seq 0 (as in session.h): §1.2 reserves the
 * free-running seq for host commands; ACK/NACK carry ref_id/ref_seq.
 *
 * No libc beyond stdint/stddef/string; time arrives only as the now_ms
 * parameter of arlo_modectl_tick.
 */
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
    ARLO_MODECTL_CONSUMED = 0,   /* modectl-owned command (SET_MODE/ESTOP/
                                  * ESTOP_CLEAR): exactly one ACK or NACK was
                                  * emitted and any effect is already applied */
    ARLO_MODECTL_ACCEPTED = 1,   /* gated Control command that passed the mode
                                  * gate (CMD_VEL in PID, ODOM_CLEAR,
                                  * ENC_CLEAR): ACK emitted; the dispatcher
                                  * applies the command's own effect */
    ARLO_MODECTL_REJECTED = 2,   /* NACK emitted, no state change, no effect */
    ARLO_MODECTL_NOT_CONTROL = 3 /* not a Control-class (0x1) command:
                                  * System/Config/Calibration/etc. — modectl
                                  * did not look at it, the dispatcher routes
                                  * it (IDLE accepts System/Config per §5.2) */
} arlo_modectl_result_t;

/* Output sink: called once per emitted frame with the fully encoded wire
 * frame (arlo_frame_encode output: COBS body + trailing 0x00 delimiter).
 * The buffer is valid only for the duration of the call; copy it if it
 * must outlive it. */
typedef void (*arlo_modectl_sink)(void *user, const uint8_t *frame, size_t frame_len);

/* Mode-transition hook (E3b/E3c slot-in points): fired with the mode being
 * entered (entry) or left (exit). Only active modes (PID/RAW) have hooks:
 * entry fires on IDLE -> PID/RAW (settle-hold start, RAW watchdog arm,
 * PID cmd-timeout start), exit fires on PID/RAW -> IDLE for ANY route
 * (SET_MODE(IDLE), ESTOP, force-IDLE, and the future watchdog/timeout
 * auto-exits). IDLE itself is the safe resting state and never fires. */
typedef void (*arlo_modectl_mode_hook_fn)(void *user, uint8_t mode);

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
     * 1500 µs center. Entry into PID/RAW sets relay_on and keeps
     * pwm_center set — the motor path (E3b/E3c) clears pwm_center only
     * once the 500 ms settle hold has elapsed (safety-v0 §3) and it
     * applies off-center PWM. ESTOP/IDLE always give relay_on = 0,
     * pwm_center = 1. */
    unsigned relay_on;
    unsigned pwm_center;
    /* Last now_ms passed to arlo_modectl_tick (wrap-safe delta math per
     * §9); recorded for the E3b/E3c watchdog/timeout owners. */
    uint32_t last_tick_ms;
    arlo_modectl_mode_hook_fn on_mode_entry;
    void *on_mode_entry_user;
    arlo_modectl_mode_hook_fn on_mode_exit;
    void *on_mode_exit_user;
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

/* Handle one Control-class (0x1) command from the dispatcher: classify it
 * against §5.2 and apply the mode/latch rules. System/Config/Calibration/
 * other ids report ARLO_MODECTL_NOT_CONTROL and are untouched (IDLE
 * accepts System/Config per §5.2). Exactly one ACK or NACK is emitted per
 * Control-class command (they are all §3.4 ACKed-class). Null module/body
 * arguments are safe no-ops (body_len 0 is a legitimate empty body). */
arlo_modectl_result_t arlo_modectl_command(arlo_modectl_t *m, uint8_t msg_id, uint8_t seq,
                                           const uint8_t *body, size_t body_len);

/* Latch input setters (plain state setters for now — see the header note;
 * the beads wiring real sources add the force-IDLE behavior on top).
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
 * clock). This bead only records now_ms in last_tick_ms; E3b evaluates
 * the RAW watchdog + settle hold and E3c the PID CMD_VEL timeout here
 * (both auto-exit to IDLE through the same exit path as force-IDLE).
 * NULL module is a no-op. */
void arlo_modectl_tick(arlo_modectl_t *m, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_MODECTL_H */
