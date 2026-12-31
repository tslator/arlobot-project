/* modectl.c — mode FSM core + estop latch (protocol §5.2/§5.3,
 * safety-v0 §3/§8) + RAW two-step arm, RAW watchdog
 * and settle hold (safety-v0 sim cases S2/S12/S13) + PID
 * CMD_VEL 2 s timeout with the injectable ramp-to-zero callback
 * (§3.2/§5.2, safety-v0 sim case S1). See modectl.h for the
 * rule summary and scope boundaries.
 *
 * Pure C11: codec calls only (arlo_* from gen/arlobot_codec.h), no libc
 * beyond string, no ports/ dependency. Outputs are observable state
 * (relay_on, pwm_center, pwm_l_us/pwm_r_us); the hardware adapters drive
 * the pins from them.
 */
#include "modectl.h"
#include "dbc.h"

#include <string.h>

DBC_MODULE_NAME("modectl") // note: no trailing semicolon

/* DBC label registry (core/dbc.h label policy; unique, never reused):
 *  100 mode is one of IDLE/PID/RAW
 *  101 relay_on is set exactly in the active modes (PID/RAW)
 *  102 IDLE implies PWM centered (pwm_center set, both offsets zero)
 *  103 settle_hold implies zero PWM offsets (safety-v0 §3, S13) */

/* Reply buffer size: exact worst-case wire frame for the frozen §1 bound —
 * COBS(n) ≤ n + ceil(n/254) = 161 for n ≤ 160, plus the 0x00 delimiter
 * = 162. arlo_frame_encode bounds every write (NO_SPACE, never overflow),
 * so the worst case fits exactly. */
#define MODECTL_WIRE_MAX (ARLO_FRAME_MAX_PAYLOAD_BYTES + 2U)

/* Wrap-safe elapsed time between two tick-clock stamps. */
static uint32_t elapsed_ms(uint32_t now_ms, uint32_t then_ms) {
    return (uint32_t)(now_ms - then_ms);
}

void arlo_modectl_init(arlo_modectl_t *m, arlo_modectl_sink sink, void *user) {
    if (m == NULL) {
        return;
    }
    memset(m, 0, sizeof *m);
    /* IDLE-safe boot state (safety-v0 §3): relay open, PWM centered,
     * no latches. */
    m->mode = ARLO_MODE_IDLE;
    m->relay_on = 0U;
    m->pwm_center = 1U;
    m->sink = sink;
    m->user = user;
}

void arlo_modectl_set_mode_hooks(arlo_modectl_t *m, arlo_modectl_mode_hook_fn on_entry,
                                 void *on_entry_user, arlo_modectl_mode_hook_fn on_exit,
                                 void *on_exit_user) {
    if (m == NULL) {
        return;
    }
    m->on_mode_entry = on_entry;
    m->on_mode_entry_user = on_entry_user;
    m->on_mode_exit = on_exit;
    m->on_mode_exit_user = on_exit_user;
}

void arlo_modectl_set_ramp_to_zero(arlo_modectl_t *m, arlo_modectl_ramp_fn fn, void *user) {
    if (m == NULL) {
        return;
    }
    m->ramp_to_zero = fn;
    m->ramp_to_zero_user = user;
}

void arlo_modectl_set_estop_latched(arlo_modectl_t *m, unsigned latched) {
    if (m == NULL) {
        return;
    }
    m->estop_latched = latched ? 1U : 0U;
}

void arlo_modectl_set_nvm_error(arlo_modectl_t *m, unsigned active) {
    if (m == NULL) {
        return;
    }
    m->nvm_error = active ? 1U : 0U;
}

void arlo_modectl_set_fw_fault(arlo_modectl_t *m, unsigned active) {
    if (m == NULL) {
        return;
    }
    m->fw_fault = active ? 1U : 0U;
}

/* Encode one reply frame (envelope seq 0, see modectl.h) and push it to
 * the sink. Silently drops on encode failure (a reply that cannot fit the
 * §1 bound is a build bug, not link data). */
static void emit(arlo_modectl_t *m, uint8_t msg_id, const uint8_t *body, size_t body_len) {
    uint8_t wire[MODECTL_WIRE_MAX];
    size_t n = 0;
    if (m->sink == NULL) {
        return;
    }
    if (arlo_frame_encode(wire, sizeof wire, &n, msg_id, 0U, body, body_len) != ARLO_OK) {
        return;
    }
    m->sink(m->user, wire, n);
}

/* ACK (ref_id, ref_seq) — §4/§3.4: exactly one response per ACKed-class
 * command. */
static void emit_ack(arlo_modectl_t *m, uint8_t ref_id, uint8_t ref_seq) {
    arlo_ack_fields_t f;
    uint8_t body[ARLO_ACK_BODY_BYTES];
    size_t n = 0;
    f.ref_id = ref_id;
    f.ref_seq = ref_seq;
    if (arlo_ack_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit(m, ARLO_MSG_ACK, body, n);
    }
}

/* NACK (ref_id, ref_seq, err) — §4/§5.3. */
static void emit_nack(arlo_modectl_t *m, uint8_t ref_id, uint8_t ref_seq, uint8_t err_code) {
    arlo_nack_fields_t f;
    uint8_t body[ARLO_NACK_BODY_BYTES];
    size_t n = 0;
    f.ref_id = ref_id;
    f.ref_seq = ref_seq;
    f.err_code = err_code;
    if (arlo_nack_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit(m, ARLO_MSG_NACK, body, n);
    }
}

static int is_active_mode(uint8_t mode) {
    return mode == ARLO_MODE_PID || mode == ARLO_MODE_RAW;
}

/* FSM state invariant, checked at every exit of the three public entry
 * points (command/tick/force_idle, after their NULL guards): the four
 * documented safety properties of the observable state (modectl.h field
 * notes) — a valid mode, the relay closed exactly in the active modes,
 * IDLE always PWM-centered, and the settle hold never admits off-center
 * output. The latches (nvm_error/fw_fault/estop_latched) are deliberately
 * NOT tied to IDLE: the setters record them without forcing IDLE (the
 * integration layer adds that on top). A violation means internal
 * corruption; the fault handler never returns. */
static void check_invariants(const arlo_modectl_t *m) {
    DBC_INVARIANT(100U, m->mode == ARLO_MODE_IDLE || m->mode == ARLO_MODE_PID ||
                            m->mode == ARLO_MODE_RAW);
    DBC_INVARIANT(101U, (m->relay_on != 0U) == (is_active_mode(m->mode) != 0));
    DBC_INVARIANT(102U, m->mode != ARLO_MODE_IDLE ||
                            (m->pwm_center != 0U && m->pwm_l_us == 0 && m->pwm_r_us == 0));
    DBC_INVARIANT(103U, m->settle_hold == 0U || (m->pwm_l_us == 0 && m->pwm_r_us == 0));
}

/* Non-finite test on one raw little-endian binary32 word (CMD_VEL f32
 * payload, safety-v0 §7 C22): exponent-all-ones (0xFF) means ±inf or
 * NaN — quiet OR signaling — so the word is rejected without ever
 * forming a float. Pure integer byte arithmetic (no libm, no float
 * operations, independent of rounding mode and -ffast-math): byte 3
 * holds sign + exponent MSBs, byte 2 the exponent LSB + mantissa MSB. */
static int f32_raw_nonfinite(const uint8_t *b) {
    return (((uint32_t)(b[3] & 0x7FU) << 1) | (uint32_t)(b[2] >> 7)) == 0xFFU;
}

/* Zero the applied PWM output (1500 µs center on both channels). */
static void zero_pwm(arlo_modectl_t *m) {
    m->pwm_l_us = 0;
    m->pwm_r_us = 0;
    m->pwm_center = 1U;
}

/* Apply the RAW PWM request to the output (clears pwm_center when
 * off-center). Called when the settle hold is not blocking. */
static void apply_raw_pwm(arlo_modectl_t *m, int16_t l_us, int16_t r_us) {
    m->pwm_l_us = l_us;
    m->pwm_r_us = r_us;
    m->pwm_center = (l_us == 0 && r_us == 0) ? 1U : 0U;
}

/* RAW PWM clamp (CLAMP policy, see modectl.h): saturate one RAW_MOTOR
 * offset to ±ARLO_RAW_PWM_MAX_US. Applied at ingest so every downstream
 * consumer — the energize test, the settle-hold store, the apply path,
 * and the watchdog stamp — sees only in-range values. */
static int16_t clamp_raw_pwm_us(int16_t us) {
    if (us > (int16_t)ARLO_RAW_PWM_MAX_US) {
        return (int16_t)ARLO_RAW_PWM_MAX_US;
    }
    if (us < -(int16_t)ARLO_RAW_PWM_MAX_US) {
        return -(int16_t)ARLO_RAW_PWM_MAX_US;
    }
    return us;
}

/* Clear the RAW sub-state and settle bookkeeping on leaving an active
 * mode. raw_expired is NOT touched: it records a watchdog expiry and is
 * cleared on the next successful PID or RAW entry. */
static void clear_raw_substate(arlo_modectl_t *m) {
    m->raw_armed = 0U;
    m->raw_energized = 0U;
    m->settle_hold = 0U;
    m->pwm_req_pending = 0U;
    m->pwm_l_req_us = 0;
    m->pwm_r_req_us = 0;
}

/* Clear the PID CMD_VEL timeout bookkeeping: the timeout is
 * armed only by an accepted CMD_VEL in PID, so leaving PID always
 * disarms it (and a fresh entry starts clean). */
static void clear_pid_substate(arlo_modectl_t *m) {
    m->pid_cmd_active = 0U;
    m->pid_ramping = 0U;
    m->cmd_timeout_active = 0U;
    m->pid_last_cmd_ms = 0U;
}

/* Drop to IDLE: exit hook for the active mode being left (IDLE never
 * fires), relay cut, PWM centered. Shared by SET_MODE(IDLE), ESTOP,
 * force-IDLE, the RAW-watchdog auto-exit, and the PID-timeout
 * auto-exit (once the ramp callback reports completion). */
static void exit_to_idle(arlo_modectl_t *m) {
    if (is_active_mode(m->mode)) {
        if (m->on_mode_exit != NULL) {
            m->on_mode_exit(m->on_mode_exit_user, m->mode);
        }
    }
    m->mode = ARLO_MODE_IDLE;
    m->relay_on = 0U;
    clear_raw_substate(m);
    clear_pid_substate(m);
    zero_pwm(m);
}

/* §5.2 mode-entry latch blocking, checked in the §5.2 enumeration order:
 * ESTOP_ACTIVE (4) > NVM_ERROR (6) > FW_FAULT (11). Returns 1 and fills
 * *err when entry must be NACKed. */
static int entry_block_err(const arlo_modectl_t *m, uint8_t *err) {
    if (m->estop_latched) {
        *err = ARLO_NACK_ESTOP_ACTIVE;
        return 1;
    }
    if (m->nvm_error) {
        *err = ARLO_NACK_NVM_ERROR;
        return 1;
    }
    if (m->fw_fault) {
        *err = ARLO_NACK_FW_FAULT;
        return 1;
    }
    return 0;
}

/* Command handling body: every path is an exit of the public wrapper
 * below, which applies the state invariant once after this returns. The
 * NULL-module guard lives in the wrapper (documented no-op). */
static arlo_modectl_result_t command_impl(arlo_modectl_t *m, uint8_t msg_id, uint8_t seq,
                                          const uint8_t *body, size_t body_len) {
    /* Per-call reject-reason reset: only the CMD_VEL non-finite guard
     * below sets NONFINITE (safety-v0 §7 C22), so a stale value from an
     * earlier call can never leak into the dispatcher's
     * cmd_reject_count accounting. */
    m->reject_reason = ARLO_MODECTL_REJECT_NONE;
    if (msg_id == ARLO_MSG_PING && m->mode == ARLO_MODE_RAW && !m->raw_expired) {
        /* §3.2: only a decodable PING feeds the RAW watchdog alongside
         * RAW_MOTOR — a garbage-body PING must not hold the watchdog
         * off. PING itself stays NOT_CONTROL — the session answers it
         * (and NACKs malformed payloads); modectl only refreshes its
         * liveness stamp (taken from the last tick) on a valid body. */
        arlo_ping_fields_t p;
        if (arlo_ping_decode(body, body_len, &p) == ARLO_OK) {
            m->raw_last_alive_ms = m->last_tick_ms;
        }
    }
    switch (msg_id) {
    case ARLO_MSG_SET_MODE: {
        arlo_set_mode_fields_t f;
        uint8_t err = 0U;
        if (arlo_set_mode_decode(body, body_len, &f) != ARLO_OK || f.mode > ARLO_MODE_RAW) {
            /* Wrong body length or an unassigned mode value (§4: 0/1/2). */
            emit_nack(m, msg_id, seq, ARLO_NACK_BAD_PAYLOAD);
            return ARLO_MODECTL_REJECTED;
        }
        if (f.mode == m->mode) {
            /* Idempotent re-request: ACK, no entry, no latch check, no
             * hooks, no relay change (duplicate commands are harmless,
             * safety-v0 §7). */
            emit_ack(m, msg_id, seq);
            return ARLO_MODECTL_CONSUMED;
        }
        if (f.mode == ARLO_MODE_IDLE) {
            /* PID/RAW -> IDLE (§5.2): ACK-then-act. */
            emit_ack(m, msg_id, seq);
            exit_to_idle(m);
            return ARLO_MODECTL_CONSUMED;
        }
        if (is_active_mode(m->mode)) {
            /* Direct PID <-> RAW swap is not a §5.2 diagram transition:
             * it must route through SET_MODE(IDLE) first. */
            emit_nack(m, msg_id, seq, ARLO_NACK_WRONG_MODE);
            return ARLO_MODECTL_REJECTED;
        }
        /* IDLE -> PID/RAW entry: blocked while any latch is set (§5.2). */
        if (entry_block_err(m, &err)) {
            emit_nack(m, msg_id, seq, err);
            return ARLO_MODECTL_REJECTED;
        }
        emit_ack(m, msg_id, seq);
        m->mode = f.mode;
        m->relay_on = 1U;
        zero_pwm(m); /* center held through the settle hold (safety-v0 §3) */
        /* Settle hold starts at relay-on, stamped from the last tick;
         * either active-mode entry clears the RAW expiry record. */
        m->settle_hold = 1U;
        m->relay_on_ms = m->last_tick_ms;
        m->raw_expired = 0U;
        /* Defensive: the timeout bookkeeping is already clear on every
         * exit_to_idle; a fresh entry starts disarmed until the first
         * accepted CMD_VEL arms it. */
        clear_pid_substate(m);
        if (f.mode == ARLO_MODE_RAW) {
            /* Two-step arm: entry only arms; the first nonzero
             * RAW_MOTOR energizes (§5.2). The watchdog runs from entry
             * ("while armed or energized", §3.2). */
            m->raw_armed = 1U;
            m->raw_last_alive_ms = m->last_tick_ms;
        }
        if (m->on_mode_entry != NULL) {
            m->on_mode_entry(m->on_mode_entry_user, f.mode);
        }
        return ARLO_MODECTL_CONSUMED;
    }
    case ARLO_MSG_ESTOP: {
        arlo_estop_fields_t f;
        /* §4: ESTOP's body is empty; a NULL pointer with length 0 is a
         * legitimate empty body (the codec decode demands non-NULL), a
         * non-empty one is BAD_PAYLOAD. */
        if (body_len != ARLO_ESTOP_BODY_BYTES ||
            (body_len > 0 && arlo_estop_decode(body, body_len, &f) != ARLO_OK)) {
            emit_nack(m, msg_id, seq, ARLO_NACK_BAD_PAYLOAD);
            return ARLO_MODECTL_REJECTED;
        }
        /* ESTOP is accepted in EVERY mode incl. IDLE (§5.2 v0.2,
         * safety-v0 §8): relay cut + PWM center + latch; active modes
         * also drop to IDLE. In IDLE it still latches — a surprise mode
         * entry stays blocked. */
        emit_ack(m, msg_id, seq);
        m->estop_latched = 1U;
        exit_to_idle(m);
        return ARLO_MODECTL_CONSUMED;
    }
    case ARLO_MSG_ESTOP_CLEAR: {
        arlo_estop_clear_fields_t f;
        if (arlo_estop_clear_decode(body, body_len, &f) != ARLO_OK ||
            f.magic != ARLO_ESTOP_CLEAR_MAGIC) {
            /* Wrong length or wrong magic: the latch is the whole point,
             * so a bad payload is a loud reject and changes nothing. */
            emit_nack(m, msg_id, seq, ARLO_NACK_BAD_PAYLOAD);
            return ARLO_MODECTL_REJECTED;
        }
        /* Accepted in every mode; releases the latch only — it does not
         * imply intent to move (§5.2, safety-v0 §8) and never changes the
         * mode or the relay. */
        emit_ack(m, msg_id, seq);
        m->estop_latched = 0U;
        return ARLO_MODECTL_CONSUMED;
    }
    case ARLO_MSG_CMD_VEL: {
        arlo_cmd_vel_fields_t f;
        /* C22/v0.8 precedence: length validation, then the finiteness
         * guard on the RAW wire bytes, both BEFORE the PID mode gate —
         * a decodable NaN/inf CMD_VEL is NACK(BAD_PAYLOAD) in every
         * mode, never WRONG_MODE, and touches no timeout bookkeeping
         * (a NaN-flooding host still times out at 2 s, S11). An
         * UNDECODABLE body keeps the §5.2 mode rules: WRONG_MODE
         * outside PID, BAD_PAYLOAD inside, and never a counted
         * non-finite reject. */
        if (body == NULL || body_len != ARLO_CMD_VEL_BODY_BYTES) {
            emit_nack(m, msg_id, seq,
                      m->mode == ARLO_MODE_PID ? ARLO_NACK_BAD_PAYLOAD : ARLO_NACK_WRONG_MODE);
            return ARLO_MODECTL_REJECTED;
        }
        if (f32_raw_nonfinite(body) || f32_raw_nonfinite(body + 4)) {
            m->reject_reason = ARLO_MODECTL_REJECT_NONFINITE;
            emit_nack(m, msg_id, seq, ARLO_NACK_BAD_PAYLOAD);
            return ARLO_MODECTL_REJECTED;
        }
        if (m->mode != ARLO_MODE_PID) {
            /* §4: CMD_VEL is PID mode only — IDLE and RAW both
             * NACK(WRONG_MODE) for a finite payload. */
            emit_nack(m, msg_id, seq, ARLO_NACK_WRONG_MODE);
            return ARLO_MODECTL_REJECTED;
        }
        if (arlo_cmd_vel_decode(body, body_len, &f) != ARLO_OK) {
            emit_nack(m, msg_id, seq, ARLO_NACK_BAD_PAYLOAD);
            return ARLO_MODECTL_REJECTED;
        }
        /* Accepted: refresh the 2 s CMD_VEL timeout (stamped from the
         * last tick, like the RAW watchdog) and cancel any ramp the
         * expiry had started (§5.2 PID bullet). The PID pipeline
         * (pid.h) applies clamping and the accel ramp to the
         * setpoint. */
        emit_ack(m, msg_id, seq);
        m->pid_cmd_active = 1U;
        m->pid_ramping = 0U;
        m->cmd_timeout_active = 0U;
        m->pid_last_cmd_ms = m->last_tick_ms;
        return ARLO_MODECTL_ACCEPTED;
    }
    case ARLO_MSG_ODOM_CLEAR:
    case ARLO_MSG_ENC_CLEAR: {
        if (!is_active_mode(m->mode)) {
            /* Control-class in IDLE: §5.2 accepts only System/Config/
             * SET_MODE/ESTOP/ESTOP_CLEAR there. */
            emit_nack(m, msg_id, seq, ARLO_NACK_WRONG_MODE);
            return ARLO_MODECTL_REJECTED;
        }
        /* Accepted in the active modes; the odom/encoder paths own the
         * effect. */
        emit_ack(m, msg_id, seq);
        return ARLO_MODECTL_ACCEPTED;
    }
    case ARLO_MSG_RAW_MOTOR: {
        arlo_raw_motor_fields_t f;
        if (m->mode != ARLO_MODE_RAW) {
            /* RAW_MOTOR is RAW-mode only and not Control-class: outside
             * RAW modectl leaves it to the dispatcher (the session owns
             * its liveness accounting, protocol B2). Never answered. */
            return ARLO_MODECTL_NOT_CONTROL;
        }
        if (arlo_raw_motor_decode(body, body_len, &f) != ARLO_OK) {
            /* Malformed frame: dropped silently — RAW_MOTOR is exempt
             * from ACK scope (protocol B2), so there is nothing to answer. */
            return ARLO_MODECTL_RAW_MOTOR;
        }
        /* CLAMP policy (see modectl.h): saturate both offsets to
         * ±ARLO_RAW_PWM_MAX_US right here at ingest — before the
         * energize test, the settle-hold store, and the liveness
         * refresh below — so a clamped frame is treated exactly like an
         * in-range one: it refreshes the watchdog and energizes on
         * nonzero clamped PWM (a saturated ±32767 request still
         * energizes — accepted under CLAMP, consistent with CMD_VEL
         * clamping and the PID output saturation). */
        f.pwm_l_us = clamp_raw_pwm_us(f.pwm_l_us);
        f.pwm_r_us = clamp_raw_pwm_us(f.pwm_r_us);
        if (m->raw_expired) {
            /* Post-expiry rejection (§5.2, S2): no liveness refresh, no
             * energize, no output — until RAW is re-entered. Defensive:
             * the watchdog auto-exit already dropped the mode to IDLE. */
            return ARLO_MODECTL_RAW_MOTOR;
        }
        /* Valid RAW_MOTOR feeds the 200 ms watchdog (§3.2), stamped
         * from the last tick. */
        m->raw_last_alive_ms = m->last_tick_ms;
        if ((f.pwm_l_us != 0 || f.pwm_r_us != 0) && !m->raw_energized) {
            /* Two-step arm completes: ARMED -> ENERGIZED on the first
             * nonzero PWM (§5.2). Zero PWM keeps the sub-state armed. */
            m->raw_armed = 0U;
            m->raw_energized = 1U;
        }
        if (m->settle_hold) {
            /* S13: refuse off-center output inside the settle window —
             * remember the request (last one wins); tick() applies it
             * when the window elapses. */
            m->pwm_l_req_us = f.pwm_l_us;
            m->pwm_r_req_us = f.pwm_r_us;
            m->pwm_req_pending = 1U;
        } else {
            apply_raw_pwm(m, f.pwm_l_us, f.pwm_r_us);
        }
        return ARLO_MODECTL_RAW_MOTOR;
    }
    default:
        /* System (0x0), Config (0x4), Calibration (0x3), FAULT (0x5) and
         * everything else are not Control-class: IDLE accepts
         * System/Config (§5.2) and the dispatcher routes the rest.
         * RAW_MOTOR (0x34) is handled in its own case above while in
         * RAW; elsewhere the session owns its liveness accounting
         * (protocol B2). */
        return ARLO_MODECTL_NOT_CONTROL;
    }
}

arlo_modectl_result_t arlo_modectl_command(arlo_modectl_t *m, uint8_t msg_id, uint8_t seq,
                                           const uint8_t *body, size_t body_len) {
    if (m == NULL) {
        return ARLO_MODECTL_NOT_CONTROL;
    }
    /* Checking after command_impl returns covers every command exit —
     * including each early return — with a single invariant call. */
    const arlo_modectl_result_t result = command_impl(m, msg_id, seq, body, body_len);
    check_invariants(m);
    return result;
}

arlo_modectl_reject_reason_t arlo_modectl_reject_reason(const arlo_modectl_t *m) {
    if (m == NULL) {
        return ARLO_MODECTL_REJECT_NONE;
    }
    return m->reject_reason;
}

void arlo_modectl_force_idle(arlo_modectl_t *m) {
    if (m == NULL) {
        return;
    }
    /* §2.2 handover contract: applies only if the mode is PID or RAW;
     * emits nothing; latches untouched. */
    if (is_active_mode(m->mode)) {
        exit_to_idle(m);
    }
    check_invariants(m);
}

void arlo_modectl_tick(arlo_modectl_t *m, uint32_t now_ms) {
    if (m == NULL) {
        return;
    }
    /* RAW watchdog (§3.2/§5.2, S2): 200 ms without a valid RAW_MOTOR or
     * PING while armed or energized → zero motors → IDLE. The exit
     * happens exactly once: the mode leaves RAW, so later ticks find
     * nothing to do; raw_expired records the expiry in IDLE, where
     * RAW_MOTOR frames are not handled by modectl. */
    if (m->mode == ARLO_MODE_RAW && !m->raw_expired &&
        elapsed_ms(now_ms, m->raw_last_alive_ms) >= ARLO_RAW_WATCHDOG_MS) {
        m->raw_expired = 1U;
        exit_to_idle(m); /* relay cut + zero PWM + single exit hook */
    }
    /* Settle hold (safety-v0 §3, S13): once 500 ms have passed since the
     * relay energized, release the clamp and apply the RAW request the
     * hold was blocking (if any). The PID path shares settle_hold. */
    if (m->settle_hold && elapsed_ms(now_ms, m->relay_on_ms) >= ARLO_SETTLE_HOLD_MS) {
        m->settle_hold = 0U;
        if (m->mode == ARLO_MODE_RAW && m->pwm_req_pending) {
            m->pwm_req_pending = 0U;
            apply_raw_pwm(m, m->pwm_l_req_us, m->pwm_r_req_us);
        }
    }
    /* PID CMD_VEL timeout (§3.2/§5.2, S1): 2 s without an accepted
     * CMD_VEL while the timeout is armed → run the accel-limiter ramp
     * callback once per tick (cmd_timeout_active records the ramp,
     * STATUS bit 1) → auto-exit to IDLE exactly once when the callback
     * reports completion (exit hook fires through the shared
     * exit_to_idle path). A NULL callback completes the ramp
     * immediately, so the expiry drops straight to IDLE. */
    if (m->mode == ARLO_MODE_PID && m->pid_cmd_active && !m->pid_ramping &&
        elapsed_ms(now_ms, m->pid_last_cmd_ms) >= ARLO_PID_CMD_TIMEOUT_MS) {
        m->pid_ramping = 1U;
        m->cmd_timeout_active = 1U;
    }
    if (m->mode == ARLO_MODE_PID && m->pid_ramping) {
        int ramp_done = (m->ramp_to_zero == NULL) || m->ramp_to_zero(m->ramp_to_zero_user);
        if (ramp_done) {
            exit_to_idle(m); /* single exit hook + relay cut + zero PWM */
        }
    }
    m->last_tick_ms = now_ms;
    check_invariants(m);
}
