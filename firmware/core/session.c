/* session.c — session state + HELLO handshake (bead workspace-x85.3.1,
 * protocol §2/§2.1), the pre-HELLO gate + §3.3 unknown-ID NACK and the
 * §3.4 ACK-scope classifier (bead workspace-x85.3.2, E2b), and the
 * window-1 pending slot + RAW_MOTOR fire-and-forget (bead
 * workspace-x85.3.3, E2c, §3.1/§3.2/§3.4 + B2).
 * See session.h for the rule summary and scope.
 *
 * Pure C11: codec calls only (arlo_* from gen/arlobot_codec.h), no libc
 * beyond string, no ports/ dependency.
 */
#include "session.h"

#include <string.h>

/* Worst-case encoded frame: COBS(160-byte payload) ≤ 161 bytes + the
 * 0x00 delimiter (§1.1). */
#define SESSION_WIRE_MAX (ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U)

void arlo_session_init(arlo_session_t *s, const arlo_session_init_t *id, arlo_session_sink sink,
                       void *user) {
    if (s == NULL) {
        return;
    }
    memset(s, 0, sizeof *s);
    s->state = ARLO_SESSION_UNSYNC;
    if (id != NULL) {
        s->id = *id;
    }
    s->sink = sink;
    s->user = user;
}

/* Encode one reply frame (envelope seq 0, see session.h) and push it to
 * the sink. Silently drops on encode failure (a reply that cannot fit the
 * §1 bound is a build bug, not link data). */
static void emit(arlo_session_t *s, uint8_t msg_id, const uint8_t *body, size_t body_len) {
    uint8_t wire[SESSION_WIRE_MAX];
    size_t n = 0;
    if (s->sink == NULL) {
        return;
    }
    if (arlo_frame_encode(wire, sizeof wire, &n, msg_id, 0U, body, body_len) != ARLO_OK) {
        return;
    }
    s->sink(s->user, wire, n);
}

/* NACK (ref_id, ref_seq, err) — §4/§5.3. */
static void emit_nack(arlo_session_t *s, uint8_t ref_id, uint8_t ref_seq, uint8_t err_code) {
    arlo_nack_fields_t f;
    uint8_t body[ARLO_NACK_BODY_BYTES];
    size_t n = 0;
    f.ref_id = ref_id;
    f.ref_seq = ref_seq;
    f.err_code = err_code;
    if (arlo_nack_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit(s, ARLO_MSG_NACK, body, n);
    }
}

/* HELLO_ACK (§4): echo the host proto major/minor, carry the init-time
 * board_id and firmware version plus the capability fields. */
static void emit_hello_ack(arlo_session_t *s) {
    arlo_hello_ack_fields_t f;
    uint8_t body[ARLO_HELLO_ACK_BODY_BYTES];
    size_t n = 0;
    f.major = s->host_major;
    f.minor = s->host_minor;
    f.fw_maj = s->id.fw_major;
    f.fw_min = s->id.fw_minor;
    f.fw_patch = s->id.fw_patch;
    f.board_id = s->id.board_id;
    f.caps = s->id.caps;
    f.max_sample_hz = s->id.max_sample_hz;
    memcpy(f.git_hash, s->id.git_hash, sizeof f.git_hash);
    f.build_date = s->id.build_date;
    if (arlo_hello_ack_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit(s, ARLO_MSG_HELLO_ACK, body, n);
    }
}

/* PONG (§4): echo the PING t_ms. Never ACKed (§3.4). */
static void emit_pong(arlo_session_t *s, uint32_t t_ms) {
    arlo_pong_fields_t f;
    uint8_t body[ARLO_PONG_BODY_BYTES];
    size_t n = 0;
    f.t_ms = t_ms;
    if (arlo_pong_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit(s, ARLO_MSG_PONG, body, n);
    }
}

/* §3.4 ACK-scope classifier (E2b).
 *
 * ACKed: the System commands HELLO/PING/RESET/NVM_ERASE (i.e. the 0x0 class
 * except ACK/NACK/PONG), all Control commands, the Calibration commands,
 * and the Config commands.
 * Never ACKed: telemetry (0x2x), PONG, the whole 0x5 FAULT class (v0.2:
 * FAULT_GET is answered by the FAULT frame itself), and RAW_MOTOR 0x34
 * (B2 fire-and-forget).
 *
 * Interpretation (approved at the E2b gate): §3.4 enumerates *commands*,
 * and MCU->host responses are not commands — HELLO_ACK, CAL_TABLE and
 * CFG_SNAPSHOT classify NEVER, matching the per-id "not acked" comments in
 * gen/arlobot_codec.h. Unassigned ids get UNKNOWN: they take the §3.3
 * NACK(UNKNOWN_MSG) path, where ACK scope does not apply.
 */
arlo_ack_scope_t arlo_session_ack_scope(uint8_t msg_id) {
    switch (msg_id) {
    /* System commands (§3.4: all System except ACK/NACK/PONG). */
    case ARLO_MSG_HELLO:
    case ARLO_MSG_PING:
    case ARLO_MSG_RESET:
    case ARLO_MSG_NVM_ERASE:
    /* Control class (0x1). */
    case ARLO_MSG_CMD_VEL:
    case ARLO_MSG_SET_MODE:
    case ARLO_MSG_ESTOP:
    case ARLO_MSG_ESTOP_CLEAR:
    case ARLO_MSG_ODOM_CLEAR:
    case ARLO_MSG_ENC_CLEAR:
    /* Calibration commands (0x3, except CAL_TABLE and RAW_MOTOR). */
    case ARLO_MSG_CAL_GET_TABLE:
    case ARLO_MSG_CAL_WRITE_TABLE:
    case ARLO_MSG_CAL_CLEAR:
    /* Config commands (0x4, except CFG_SNAPSHOT). */
    case ARLO_MSG_CFG_GET:
    case ARLO_MSG_CFG_SET:
    case ARLO_MSG_CFG_SAVE:
    case ARLO_MSG_CFG_LOAD:
    case ARLO_MSG_CFG_CLEAR:
        return ARLO_ACK_SCOPE_ACKED;
    /* MCU->host responses and echoes: never ACKed (see note above). */
    case ARLO_MSG_HELLO_ACK:
    case ARLO_MSG_PONG:
    case ARLO_MSG_ACK:
    case ARLO_MSG_NACK:
    case ARLO_MSG_CAL_TABLE:
    case ARLO_MSG_CFG_SNAPSHOT:
        return ARLO_ACK_SCOPE_NEVER;
    /* Telemetry class (0x2x): never ACKed. */
    case ARLO_MSG_STATUS:
    case ARLO_MSG_ODOM:
    case ARLO_MSG_ENCODERS:
    case ARLO_MSG_SAMPLE:
        return ARLO_ACK_SCOPE_NEVER;
    /* RAW_MOTOR: fire-and-forget (B2). */
    case ARLO_MSG_RAW_MOTOR:
        return ARLO_ACK_SCOPE_NEVER;
    /* Whole 0x5 FAULT class: never ACKed (v0.2). */
    case ARLO_MSG_FAULT:
    case ARLO_MSG_FAULT_GET:
        return ARLO_ACK_SCOPE_NEVER;
    default:
        return ARLO_ACK_SCOPE_UNKNOWN;
    }
}

arlo_session_result_t arlo_session_handle(arlo_session_t *s, uint8_t msg_id, uint8_t seq,
                                          const uint8_t *body, size_t body_len) {
    if (s == NULL) {
        return ARLO_SESSION_UNHANDLED;
    }
    switch (msg_id) {
    case ARLO_MSG_HELLO: {
        arlo_hello_fields_t h;
        if (arlo_hello_decode(body, body_len, &h) != ARLO_OK) {
            /* Malformed HELLO: reject, state untouched (a failed HELLO
             * changes nothing, §2.2). */
            emit_nack(s, msg_id, seq, ARLO_NACK_BAD_PAYLOAD);
            return ARLO_SESSION_HANDLED;
        }
        if (h.major != s->id.fw_major) {
            /* §2 major gate: NACK(VERSION_MISMATCH), session stays
             * UNSYNC so the pre-HELLO rule keeps applying. */
            emit_nack(s, msg_id, seq, ARLO_NACK_VERSION_MISMATCH);
            return ARLO_SESSION_HANDLED;
        }
        /* §2.1: any host minor is accepted, including minor > fw minor.
         * A repeated successful HELLO re-sends HELLO_ACK here with no
         * other effect; the §2.2 handover side effects land in E2d.
         * §2.2/E2c: HELLO_ACK frees the window-1 slot — the handshake
         * response is emitted right here, so nothing is left in flight. */
        s->host_major = h.major;
        s->host_minor = h.minor;
        s->state = ARLO_SESSION_READY;
        s->pending_valid = 0;
        emit_hello_ack(s);
        return ARLO_SESSION_HANDLED;
    }
    case ARLO_MSG_PING: {
        arlo_ping_fields_t p;
        if (arlo_ping_decode(body, body_len, &p) != ARLO_OK) {
            emit_nack(s, msg_id, seq, ARLO_NACK_BAD_PAYLOAD);
        } else {
            emit_pong(s, p.t_ms);
        }
        return ARLO_SESSION_HANDLED;
    }
    default:
        if (!arlo_msg_id_is_known(msg_id)) {
            /* §3.3 (E2b): unknown ids are NACK'd deliberately loud, in
             * BOTH states; the dispatcher never sees them. */
            emit_nack(s, msg_id, seq, ARLO_NACK_UNKNOWN_MSG);
            return ARLO_SESSION_HANDLED;
        }
        if (s->state == ARLO_SESSION_UNSYNC) {
            /* §2: only HELLO and PING before a successful HELLO. The B2
             * RAW_MOTOR exemption covers ACK scope and the §3.1 window,
             * not the §2 gate: pre-HELLO it is still NACK(NOT_READY) and
             * never feeds the liveness counter. */
            emit_nack(s, msg_id, seq, ARLO_NACK_NOT_READY);
            return ARLO_SESSION_HANDLED;
        }
        if (msg_id == ARLO_MSG_RAW_MOTOR) {
            /* B2: fire-and-forget. No ACK, no window/pending interaction;
             * it only feeds the RAW-watchdog liveness counter (§3.2). The
             * PWM application itself is the motor path's job (later beads
             * read the counter through the getter). */
            s->raw_motor_liveness++;
            return ARLO_SESSION_HANDLED;
        }
        if (arlo_session_ack_scope(msg_id) == ARLO_ACK_SCOPE_ACKED) {
            /* §3.1/§3.4 (E2c): an ACKed-class command handed to the
             * dispatcher occupies the single pending slot — the dispatcher
             * owes exactly one ACK or NACK for it, in arrival order. A
             * second command arriving before the first is answered simply
             * moves the slot to the newest command: nothing is reordered,
             * merged, or dropped (window-1 is host-enforced). */
            s->pending_valid = 1;
            s->pending_msg_id = msg_id;
            s->pending_seq = seq;
        }
        /* Never-ACKed classes (telemetry echoes, the 0x5 FAULT class,
         * MCU->host response ids) leave the slot untouched and emit
         * nothing here: §3.4 says no ACK, and any real reply (e.g. the
         * FAULT frame answering FAULT_GET) is the dispatcher's. */
        return ARLO_SESSION_UNHANDLED;
    }
}

int arlo_session_pending(const arlo_session_t *s, uint8_t *msg_id, uint8_t *seq) {
    if (s == NULL || !s->pending_valid) {
        return 0;
    }
    if (msg_id != NULL) {
        *msg_id = s->pending_msg_id;
    }
    if (seq != NULL) {
        *seq = s->pending_seq;
    }
    return 1;
}

uint32_t arlo_session_raw_motor_liveness(const arlo_session_t *s) {
    if (s == NULL) {
        return 0U;
    }
    return s->raw_motor_liveness;
}
