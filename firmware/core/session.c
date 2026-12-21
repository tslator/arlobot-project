/* session.c — session state + HELLO handshake (bead workspace-x85.3.1,
 * protocol §2/§2.1). See session.h for the rule summary and scope.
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
         * other effect; the §2.2 handover side effects land in E2d. */
        s->host_major = h.major;
        s->host_minor = h.minor;
        s->state = ARLO_SESSION_READY;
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
            /* §3.3 NACK(UNKNOWN_MSG) is the dispatcher's job (E2b). */
            return ARLO_SESSION_UNHANDLED;
        }
        if (s->state == ARLO_SESSION_UNSYNC) {
            /* §2: only HELLO and PING before a successful HELLO. */
            emit_nack(s, msg_id, seq, ARLO_NACK_NOT_READY);
            return ARLO_SESSION_HANDLED;
        }
        return ARLO_SESSION_UNHANDLED;
    }
}
