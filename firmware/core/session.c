/* session.c — session state + HELLO handshake (protocol §2/§2.1), the
 * pre-HELLO gate + §3.3 unknown-ID NACK and the
 * §3.4 ACK-scope classifier, the window-1
 * pending slot + RAW_MOTOR fire-and-forget
 * (§3.1/§3.2/§3.4 + protocol B2), and the §2.2 repeated-HELLO handover +
 * §2 C7 controlling-client rule.
 * See session.h for the rule summary and scope.
 *
 * Pure C11: codec calls (arlo_* from gen/arlobot_codec.h) plus the
 * caltab validator and the odom clears, no libc
 * beyond string, no ports/ dependency. The §2.2 decoder flush is a callback
 * (the integrator wraps arlo_framing_flush from framing.h), so the session
 * stays independent of the framing reader. The session additionally owns
 * the odometry integrator state: the
 * ODOM_CLEAR/ENC_CLEAR dispatch applies the matching arlo_odom clear
 * (protocol §4.1(1)) before handing the command to the dispatcher.
 */
#include "session.h"

#include <string.h>

#include "caltab.h"
#include "odom.h"

/* Reply buffer size: exact worst-case wire frame for the frozen §1 bound —
 * COBS(n) ≤ n + ceil(n/254) = 161 for n ≤ 160, plus the 0x00 delimiter
 * = 162. arlo_frame_encode bounds every write (NO_SPACE, never overflow),
 * so the worst case fits exactly. Re-derive if the §1 payload bound moves
 * past 508 B (where COBS overhead reaches +2). */
#define SESSION_WIRE_MAX (ARLO_FRAME_MAX_PAYLOAD_BYTES + 2U)

void arlo_session_init(arlo_session_t *s, const arlo_session_init_t *id, arlo_session_sink sink,
                       void *user) {
    if (s == NULL) {
        return;
    }
    memset(s, 0, sizeof *s);
    s->state = ARLO_SESSION_UNSYNC;
    s->controlling_client = ARLO_SESSION_NO_CLIENT;
    if (id != NULL) {
        s->id = *id;
    }
    s->sink = sink;
    s->user = user;
}

void arlo_session_set_handover_hooks(arlo_session_t *s, arlo_session_decoder_flush_fn decoder_flush,
                                     void *decoder_flush_user,
                                     arlo_session_force_idle_fn force_idle, void *force_idle_user) {
    if (s == NULL) {
        return;
    }
    s->decoder_flush = decoder_flush;
    s->decoder_flush_user = decoder_flush_user;
    s->force_idle = force_idle;
    s->force_idle_user = force_idle_user;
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

/* §3.4 ACK-scope classifier (amendment v0.9).
 *
 * ACKed: the System commands RESET/NVM_ERASE, all Control commands, the
 * Calibration commands, and the Config commands — the dispatcher owes
 * exactly one literal ACK/NACK for each.
 * SESSION: HELLO — a spec-ACKed System command discharged by its dedicated
 * HELLO_ACK response (§2.2); frees the window slot; the dispatcher never
 * sees it.
 * Never ACKed: telemetry (0x2x), PONG, PING (answered by PONG, §4), the
 * whole 0x5 FAULT class (v0.2: FAULT_GET is answered by the FAULT frame
 * itself), and RAW_MOTOR 0x34 (B2 fire-and-forget). Error NACKs (§3.3,
 * e.g. NACK(BAD_PAYLOAD) for a malformed body) still apply to never-ACKed
 * ids — they are error rejections, not command ACKs.
 *
 * Interpretation: §3.4 enumerates *commands*,
 * and MCU->host responses are not commands — HELLO_ACK, CAL_TABLE and
 * CFG_SNAPSHOT classify NEVER, matching the per-id "not acked" comments in
 * gen/arlobot_codec.h. Unassigned ids get UNKNOWN: they take the §3.3
 * NACK(UNKNOWN_MSG) path, where ACK scope does not apply.
 */
arlo_ack_scope_t arlo_session_ack_scope(uint8_t msg_id) {
    switch (msg_id) {
    /* HELLO (§3.4 v0.9): reliably answered by the dedicated HELLO_ACK
     * response (§2.2), never by an ACK frame; the session consumes it
     * before the pending-slot logic below. */
    case ARLO_MSG_HELLO:
        return ARLO_ACK_SCOPE_SESSION;
    /* System commands (§3.4: all System except ACK/NACK/PONG/PING, and
     * HELLO above). */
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
    /* PING (§3.4 v0.9): answered by PONG (§4), never by ACK; the
     * malformed-body NACK(BAD_PAYLOAD) is a §3.3 error rejection. */
    case ARLO_MSG_PING:
        return ARLO_ACK_SCOPE_NEVER;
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
    /* RAW_MOTOR: fire-and-forget (protocol B2). */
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

arlo_session_result_t arlo_session_handle_from(arlo_session_t *s, uint32_t client_id,
                                               uint8_t msg_id, uint8_t seq, const uint8_t *body,
                                               size_t body_len) {
    if (s == NULL) {
        return ARLO_SESSION_UNHANDLED;
    }
    switch (msg_id) {
    case ARLO_MSG_HELLO: {
        arlo_hello_fields_t h;
        int repeated;
        if (arlo_hello_decode(body, body_len, &h) != ARLO_OK) {
            /* Malformed HELLO: reject, state untouched (a failed HELLO
             * changes nothing, §2.2). */
            emit_nack(s, msg_id, seq, ARLO_NACK_BAD_PAYLOAD);
            return ARLO_SESSION_HANDLED;
        }
        if (h.major != s->id.fw_major) {
            /* §2 major gate: NACK(VERSION_MISMATCH), session stays
             * UNSYNC so the pre-HELLO rule keeps applying. A failed
             * HELLO is a complete no-op (§2.2): no slot free, no hooks,
             * no controlling-client change. */
            emit_nack(s, msg_id, seq, ARLO_NACK_VERSION_MISMATCH);
            return ARLO_SESSION_HANDLED;
        }
        /* §2.1: any host minor is accepted, including minor > fw minor. */
        repeated = (s->state == ARLO_SESSION_READY);
        s->host_major = h.major;
        s->host_minor = h.minor;
        s->state = ARLO_SESSION_READY;
        /* C7: control transfers atomically to the client that most recently
         * completed HELLO — one rule, no client-identity comparison (§2.2). */
        s->controlling_client = client_id;
        /* §2.2 ACK-then-act: HELLO_ACK is emitted FIRST, then the handover
         * effects are applied before any later command executes. */
        emit_hello_ack(s);
        /* §2.2: HELLO_ACK frees the window-1 slot (no command is pending
         * after the handshake). A first HELLO cannot have a command in
         * flight — the §2 gate rejected everything else pre-HELLO — so this
         * is a no-op there. */
        s->pending_valid = 0;
        if (repeated) {
            /* §2.2 handover effects (a successful HELLO after the first):
             * flush any partially received frame from the decoder (the §1.3
             * flush; the integrator wraps arlo_framing_flush) and force the
             * mode path to IDLE (the mode owner applies it only from PID or
             * RAW; the RAW watchdog disarm rides that path, §3.2). Safety
             * latches and diagnostic counters are deliberately untouched —
             * §2.2 forbids clearing them, and the session never owned them. */
            if (s->decoder_flush != NULL) {
                s->decoder_flush(s->decoder_flush_user);
            }
            if (s->force_idle != NULL) {
                s->force_idle(s->force_idle_user);
            }
        }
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
            /* §3.3: unknown ids are NACK'd deliberately loud, in
             * BOTH states; the dispatcher never sees them. */
            emit_nack(s, msg_id, seq, ARLO_NACK_UNKNOWN_MSG);
            return ARLO_SESSION_HANDLED;
        }
        if (s->state == ARLO_SESSION_UNSYNC) {
            /* §2: only HELLO and PING before a successful HELLO. The protocol B2
             * RAW_MOTOR exemption covers ACK scope and the §3.1 window,
             * not the §2 gate: pre-HELLO it is still NACK(NOT_READY) and
             * never feeds the liveness counter. The pre-HELLO gate
             * precedes the C7 BUSY rule in UNSYNC. */
            emit_nack(s, msg_id, seq, ARLO_NACK_NOT_READY);
            return ARLO_SESSION_HANDLED;
        }
        if (client_id != s->controlling_client) {
            /* C7: commands from non-controlling clients are
             * NACK(BUSY) (err 7) until they re-HELLO and become
             * controlling. HELLO is never gated here (it is the path to
             * control) and PING stays answered (§2 link liveness). */
            if (msg_id == ARLO_MSG_RAW_MOTOR) {
                /* §2.2: a late RAW_MOTOR from the previous controller is
                 * rejected — consumed silently (B2: RAW_MOTOR never gets
                 * an ACK/NACK) and it never feeds the liveness counter. */
                return ARLO_SESSION_HANDLED;
            }
            emit_nack(s, msg_id, seq, ARLO_NACK_BUSY);
            return ARLO_SESSION_HANDLED;
        }
        if (msg_id == ARLO_MSG_RAW_MOTOR) {
            /* protocol B2: fire-and-forget. No ACK, no window/pending interaction;
             * it only feeds the RAW-watchdog liveness counter (§3.2). The
             * PWM application itself is the motor path's job (the watchdog
             * owner reads the counter through the getter).
             *
             * Liveness contract (mirrors the modectl RAW watchdog, which
             * refreshes only after a successful arlo_raw_motor_decode):
             * only a successfully decoded RAW_MOTOR frame feeds the
             * counter. A malformed (undecodable) body is consumed silently
             * — B2 forbids any reply — and does NOT feed it, so the counter
             * never reports liveness for traffic the motor path would
             * drop. Out-of-range payloads are the motor path's clamp
             * problem, not the session's: any body that decodes counts as
             * a valid frame and feeds the counter. */
            arlo_raw_motor_fields_t raw;
            if (arlo_raw_motor_decode(body, body_len, &raw) == ARLO_OK) {
                s->raw_motor_liveness++;
            }
            return ARLO_SESSION_HANDLED;
        }
        if (msg_id == ARLO_MSG_CAL_WRITE_TABLE) {
            /* §6 / protocol B4: single-shot validate-apply-persist gate. A
             * well-formed payload that fails the §6 validator (pwm point
             * outside the [1500, 2000] protocol B4 domain, non-monotonic pwm
             * or cps, cps out of [0, 8000], or table_crc mismatch) is NACK'd
             * here with NACK(BAD_PAYLOAD) (err 2) and never reaches the
             * apply/persist
             * path — the old table stays active. A body that does not even
             * decode (wrong length) is left to the dispatcher, matching the
             * contract that the session never inspects dispatcher
             * payloads it cannot parse. A valid payload falls through: the
             * dispatcher applies, persists, and ACKs. */
            arlo_cal_write_table_fields_t cal;
            if (arlo_cal_write_table_decode(body, body_len, &cal) == ARLO_OK &&
                !arlo_caltab_validate_write_table(&cal)) {
                emit_nack(s, msg_id, seq, ARLO_NACK_BAD_PAYLOAD);
                return ARLO_SESSION_HANDLED;
            }
        }
        if (msg_id == ARLO_MSG_ODOM_CLEAR || msg_id == ARLO_MSG_ENC_CLEAR) {
            /* §4.1(1): the session owns the odom integrator state
             * and applies the clear effect here — ODOM_CLEAR zeroes the
             * pose (x, y, theta, v, w) and leaves the counters, ENC_CLEAR
             * zeroes the counters and leaves the pose; the two are
             * independent. Reached only for the controlling client in READY
             * (the §2/C7/NACK gates above already rejected everything
             * else); the command still falls through to the pending slot
             * and the dispatcher's ACK + §5.2 mode gate unchanged. */
            if (msg_id == ARLO_MSG_ODOM_CLEAR) {
                arlo_odom_clear_pose(&s->odom);
            } else {
                arlo_odom_clear_counters(&s->odom);
            }
        }
        if (arlo_session_ack_scope(msg_id) == ARLO_ACK_SCOPE_ACKED) {
            /* §3.1/§3.4: an ACKed-class command handed to the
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

/* RAW_MOTOR liveness counter (§3.2 RAW watchdog, protocol B2).
 * Contract (mirrors the modectl watchdog semantics): one increment per
 * successfully decoded RAW_MOTOR frame accepted in the READY state from
 * the controlling client. Frames rejected before this point (pre-HELLO
 * NACK(NOT_READY), silent late-RAW drop from a non-controlling client)
 * and malformed frames that fail arlo_raw_motor_decode (consumed silently,
 * no reply per B2) never feed it. Out-of-range payloads clamp in the
 * motor path, not here: a clamped frame is a valid decode and does feed
 * the counter. */
uint32_t arlo_session_raw_motor_liveness(const arlo_session_t *s) {
    if (s == NULL) {
        return 0U;
    }
    return s->raw_motor_liveness;
}

uint32_t arlo_session_controlling_client(const arlo_session_t *s) {
    if (s == NULL) {
        return ARLO_SESSION_NO_CLIENT;
    }
    return s->controlling_client;
}

arlo_session_result_t arlo_session_handle(arlo_session_t *s, uint8_t msg_id, uint8_t seq,
                                          const uint8_t *body, size_t body_len) {
    if (s == NULL) {
        return ARLO_SESSION_UNHANDLED;
    }
    /* Single-client entry point: the frame carries no client identity, so it
     * is attributed to the current controlling client — the C7 BUSY rule
     * never fires on this path. Multi-client hosts (the bridge relay, §2 C7)
     * use arlo_session_handle_from with a per-frame client id. */
    return arlo_session_handle_from(s, s->controlling_client, msg_id, seq, body, body_len);
}
