/* session.h — session state + HELLO handshake (bead workspace-x85.3.1,
 * protocol §2/§2.1, §3.4, §4 0x0 System class).
 *
 * Pure-C11 module: tracks the MCU-side session state UNSYNC -> READY and
 * answers the System-class session messages (HELLO 0x01, PING 0x03).
 * Frames arrive already decoded (the framing reader, framing.h, validates
 * COBS + CRC and emits arlo_frame_t); replies leave as fully encoded wire
 * frames through the output sink, ready for the transport to write.
 *
 * Rules implemented here (§2, §2.1):
 *  - A HELLO whose major != firmware major -> NACK(VERSION_MISMATCH) (err 9);
 *    the session stays UNSYNC, so the pre-HELLO rule keeps applying.
 *  - Any host minor is accepted — including minor > fw minor (§2.1).
 *  - A successful HELLO -> HELLO_ACK echoing the host proto major/minor and
 *    carrying the init-time board_id and firmware version; session -> READY.
 *  - Pre-HELLO, only HELLO and PING are accepted; other known commands ->
 *    NACK(NOT_READY) (err 10). PING is answered with PONG (t_ms echo) in
 *    both states (§2, §3.4: PONG is never ACKed).
 *
 * Scope boundaries (later beads extend this module cleanly):
 *  - First-HELLO only. The §2.2 repeated-HELLO handover side effects
 *    (forced IDLE, watchdog disarm, slot free, decoder flush) are E2d; a
 *    repeated successful HELLO here re-sends HELLO_ACK and changes nothing
 *    else — a failed HELLO changes nothing (§2.2), in every bead.
 *  - Unknown msg_ids ARE NACK'd here (§3.3 NACK(UNKNOWN_MSG), E2b), in both
 *    UNSYNC and READY states: the session owns the §2 gate and the §3.3
 *    loud reject; the dispatcher never sees an unknown id.
 *  - Mode gating, ACK-then-act for other classes, telemetry: E2c+.
 *
 * Emitted frames use envelope seq 0: §1.2 reserves the free-running seq
 * for host commands (telemetry sends 0); ACK/NACK carry ref_id/ref_seq in
 * the body instead.
 *
 * No libc beyond stdint/stddef/string. No ports/ dependency: identity is
 * an init-time parameter (sim reports board_id 0x51C70001, §2 C1).
 */
#ifndef ARLOBOT_SESSION_H
#define ARLOBOT_SESSION_H

#include <stddef.h>
#include <stdint.h>

#include "arlobot_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Session states (§2). UNSYNC: no successful HELLO yet — only HELLO and
 * PING are accepted, every other known command is NACK(NOT_READY).
 * READY: a HELLO with matching major completed; the command surface is
 * open (mode gating is the dispatcher's job). */
typedef enum {
    ARLO_SESSION_UNSYNC = 0,
    ARLO_SESSION_READY = 1
} arlo_session_state_t;

/* Result of arlo_session_handle(). */
typedef enum {
    ARLO_SESSION_HANDLED = 0,  /* consumed; any reply was already emitted */
    ARLO_SESSION_UNHANDLED = 1 /* known non-session command while READY: the
                                * dispatcher owns it */
} arlo_session_result_t;

/* ACK scope of a message id (§3.4, E2b). The dispatcher (E2c+) uses this
 * to decide whether a command must be answered with ACK/NACK. */
typedef enum {
    ARLO_ACK_SCOPE_ACKED = 0,  /* §3.4: dispatcher must ACK/NACK the command */
    ARLO_ACK_SCOPE_NEVER = 1,  /* §3.4: telemetry 0x2x, PONG, the whole 0x5
                                * FAULT class, RAW_MOTOR 0x34 (B2) — and the
                                * MCU->host responses (see session.c) */
    ARLO_ACK_SCOPE_UNKNOWN = 2 /* id not assigned in §4: §3.3 NACK(UNKNOWN_MSG)
                                * path, ACK scope does not apply */
} arlo_ack_scope_t;

/* Init-time identity parameters: board_id and the firmware version are
 * fixed at init (§2 board_id rule; §4 HELLO_ACK fields). caps uses the
 * §4 arlo_cap_bit masks; the rest fill the remaining HELLO_ACK fields. */
typedef struct arlo_session_init {
    uint32_t board_id;
    uint8_t fw_major;
    uint8_t fw_minor;
    uint8_t fw_patch;
    uint16_t caps;
    uint8_t max_sample_hz;
    char git_hash[8];
    uint32_t build_date;
} arlo_session_init_t;

/* Output sink: called once per emitted frame with the fully encoded wire
 * frame (arlo_frame_encode output: COBS body + trailing 0x00 delimiter).
 * The buffer is valid only for the duration of the call; copy it if it
 * must outlive it. */
typedef void (*arlo_session_sink)(void *user, const uint8_t *frame, size_t frame_len);

/* Session state. Exposed so callers can embed or statically allocate it;
 * treat the identity fields as read-only after init. */
typedef struct arlo_session {
    arlo_session_state_t state;
    arlo_session_init_t id;
    /* Host protocol version echoed by the successful HELLO (§2.1: any
     * minor accepted; meaningful only once READY). */
    uint8_t host_major;
    uint8_t host_minor;
    arlo_session_sink sink;
    void *user;
} arlo_session_t;

/* Initialize (or reset) a session to UNSYNC with the given identity.
 * sink may be NULL to run the session as a pure state machine with no
 * frame delivery. */
void arlo_session_init(arlo_session_t *s, const arlo_session_init_t *id, arlo_session_sink sink,
                       void *user);

/* Handle one decoded inbound frame — the (msg_id, seq, body) an
 * arlo_framing_t sink delivers. Returns ARLO_SESSION_HANDLED when the
 * session consumed the message (HELLO, PING, a pre-READY NACK(NOT_READY),
 * or a §3.3 NACK(UNKNOWN_MSG) in either state); ARLO_SESSION_UNHANDLED
 * when the dispatcher owns it (known non-session commands once READY).
 * Null session/body arguments are UNHANDLED no-ops (body_len 0 is a
 * legitimate empty body). */
arlo_session_result_t arlo_session_handle(arlo_session_t *s, uint8_t msg_id, uint8_t seq,
                                          const uint8_t *body, size_t body_len);

/* Pure §3.4 ACK-scope classifier for msg_id (E2b): ACKED vs NEVER for ids
 * assigned in §4, UNKNOWN for unassigned ids (the §3.3 NACK path). Does
 * not touch session state; usable by the dispatcher before any handling. */
arlo_ack_scope_t arlo_session_ack_scope(uint8_t msg_id);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_SESSION_H */
