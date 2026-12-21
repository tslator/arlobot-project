/* modectl.c — mode FSM core + estop latch (bead workspace-x85.4.1,
 * protocol §5.2/§5.3, safety-v0 §3/§8). See modectl.h for the rule
 * summary and scope boundaries.
 *
 * Pure C11: codec calls only (arlo_* from gen/arlobot_codec.h), no libc
 * beyond string, no ports/ dependency. Outputs are observable state
 * (relay_on, pwm_center); the hardware adapters drive the pins from them.
 */
#include "modectl.h"

#include <string.h>

/* Worst-case encoded frame: COBS(160-byte payload) ≤ 161 bytes + the
 * 0x00 delimiter (§1.1). */
#define MODECTL_WIRE_MAX (ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U)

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

/* Drop to IDLE: exit hook for the active mode being left (IDLE never
 * fires), relay cut, PWM centered. Shared by SET_MODE(IDLE), ESTOP, and
 * force-IDLE; the E3b/E3c watchdog/timeout auto-exits ride it too. */
static void exit_to_idle(arlo_modectl_t *m) {
    if (is_active_mode(m->mode)) {
        if (m->on_mode_exit != NULL) {
            m->on_mode_exit(m->on_mode_exit_user, m->mode);
        }
    }
    m->mode = ARLO_MODE_IDLE;
    m->relay_on = 0U;
    m->pwm_center = 1U;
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

arlo_modectl_result_t arlo_modectl_command(arlo_modectl_t *m, uint8_t msg_id, uint8_t seq,
                                           const uint8_t *body, size_t body_len) {
    if (m == NULL) {
        return ARLO_MODECTL_NOT_CONTROL;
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
        m->pwm_center = 1U; /* center held through the settle hold (safety-v0 §3) */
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
        if (m->mode != ARLO_MODE_PID) {
            /* §4: CMD_VEL is PID mode only — IDLE and RAW both
             * NACK(WRONG_MODE). */
            emit_nack(m, msg_id, seq, ARLO_NACK_WRONG_MODE);
            return ARLO_MODECTL_REJECTED;
        }
        if (arlo_cmd_vel_decode(body, body_len, &f) != ARLO_OK) {
            emit_nack(m, msg_id, seq, ARLO_NACK_BAD_PAYLOAD);
            return ARLO_MODECTL_REJECTED;
        }
        /* Accepted: the PID path (E3c) applies clamping, the accel ramp,
         * and the 2 s cmd timeout. */
        emit_ack(m, msg_id, seq);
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
    default:
        /* System (0x0), Config (0x4), Calibration (0x3), FAULT (0x5) and
         * everything else are not Control-class: IDLE accepts
         * System/Config (§5.2) and the dispatcher routes the rest.
         * RAW_MOTOR (0x34) is the session's (B2 liveness; E3b gates it). */
        return ARLO_MODECTL_NOT_CONTROL;
    }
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
}

void arlo_modectl_tick(arlo_modectl_t *m, uint32_t now_ms) {
    if (m == NULL) {
        return;
    }
    /* E3b: RAW watchdog (200 ms) + settle-hold expiry; E3c: PID CMD_VEL
     * 2 s timeout — both evaluate here and auto-exit through
     * exit_to_idle(). This bead only keeps the clock. */
    m->last_tick_ms = now_ms;
}
