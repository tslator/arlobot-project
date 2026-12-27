/* session.h — session state + HELLO handshake (protocol §2/§2.1,
 * §3.4, §4 0x0 System class).
 *
 * Pure-C11 module: tracks the MCU-side session state UNSYNC -> READY and
 * answers the System-class session messages (HELLO 0x01, PING 0x03), the
 * §2.2 repeated-HELLO control handover, and the §2 C7 controlling-client
 * rule.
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
 * Rules implemented here (§2.2, C7):
 *  - A successful HELLO after the first is a control handover: HELLO_ACK is
 *    emitted FIRST, then the effects are applied (ACK-then-act): the window-1
 *    slot is freed, the decoder-flush callback fires (the integrator wraps
 *    arlo_framing_flush from framing.h — the §1.3 flush primitive), and the
 *    force-IDLE callback fires (the mode/motor path wires it; the RAW
 *    watchdog disarm rides the forced-IDLE path, §3.2). Safety latches and
 *    diagnostic counters are never touched here — the session does not own
 *    them, and §2.2 forbids clearing them.
 *  - Controlling client (C7): the session records the client id of the most
 *    recent successful HELLO (control transfers atomically, one rule, no
 *    client-identity comparison). Commands from a non-controlling client are
 *    NACK(BUSY) (err 7) until they re-HELLO and become controlling; the
 *    pre-HELLO gate (NOT_READY) still precedes this in UNSYNC, and the §3.3
 *    unknown-id loud reject precedes it too. HELLO itself is never BUSY-gated
 *    (it is the path to control) and PING stays answered in both states
 *    (link liveness, §2). A late RAW_MOTOR from a non-controlling client is
 *    rejected silently — consumed, no reply (B2: never ACK/NACK), and it
 *    never feeds the liveness counter (§2.2 late-RAW rejection).
 *  - A failed HELLO (major mismatch, or malformed body) is a complete no-op:
 *    no handover effects, no slot free, no callbacks, nothing recorded.
 *
 * Client-id plumbing (minimal pure-C design):
 * arlo_session_handle_from() carries the per-frame client id; the original
 * arlo_session_handle() is the single-client entry point that attributes the
 * frame to the current controlling client, so the BUSY rule never fires
 * there. Multi-client hosts (the bridge relay) use handle_from.
 *
 * Scope boundaries (integration points):
 *  - The force-IDLE and decoder-flush callbacks are the session's only hooks
 *    into mode state and the framing reader: wiring them (and the protocol B6
 *    telem.status_hz raise) is the integrator's job.
 *  - Unknown msg_ids ARE NACK'd here (§3.3 NACK(UNKNOWN_MSG)), in both
 *    UNSYNC and READY states: the session owns the §2 gate and the §3.3
 *    loud reject; the dispatcher never sees an unknown id.
 *  - Window-1 enforcement is host-side (§3.1); the MCU-side contract is
 *    strict arrival order with exactly one response per ACKed-class
 *    command. The session tracks the in-flight ACKed-class command
 *    in a single pending slot (msg_id + seq) so the dispatcher's ACK/NACK
 *    pairs with it; RAW_MOTOR (0x34) is fire-and-forget (protocol B2): no
 *    ACK, no
 *    window interaction, it only feeds the RAW-watchdog liveness counter.
 *  - Mode gating, ACK-then-act for other classes, telemetry: the dispatcher.
 *
 * Emitted frames use envelope seq 0: §1.2 reserves the free-running seq
 * for host commands (telemetry sends 0); ACK/NACK carry ref_id/ref_seq in
 * the body instead.
 *
 * No libc beyond stdint/stddef/string. No ports/ dependency: identity is
 * an init-time parameter (sim reports board_id 0x51C70001, §2 C1).
 */
/* design: arlobot-protocol-v0 §2–§4 */
#ifndef ARLOBOT_SESSION_H
#define ARLOBOT_SESSION_H

#include <stddef.h>
#include <stdint.h>

#include "arlobot_codec.h"
#include "odom.h"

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

/* ACK scope of a message id (§3.4, amendment v0.9). The dispatcher uses
 * this to decide whether a command must be answered with ACK/NACK;
 * SESSION-classified ids are consumed by the session and never reach the
 * dispatcher. */
typedef enum {
    ARLO_ACK_SCOPE_ACKED = 0,   /* §3.4: dispatcher owes exactly one literal
                                 * ACK/NACK for the command */
    ARLO_ACK_SCOPE_NEVER = 1,   /* §3.4: telemetry 0x2x, PONG, PING (answered
                                 * by PONG, §4), the whole 0x5
                                 * FAULT class, RAW_MOTOR 0x34 (protocol B2) — and the
                                 * MCU->host responses (see session.c). Error
                                 * NACKs (§3.3, e.g. malformed payload) still
                                 * apply to never-ACKed ids. */
    ARLO_ACK_SCOPE_UNKNOWN = 2, /* id not assigned in §4: §3.3 NACK(UNKNOWN_MSG)
                                 * path, ACK scope does not apply */
    ARLO_ACK_SCOPE_SESSION = 3  /* §3.4 (v0.9): spec-ACKed System command
                                 * discharged by its dedicated HELLO_ACK
                                 * response (§2.2); frees the window slot;
                                 * the dispatcher never sees it */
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

/* Client id sentinel: no client has completed a HELLO yet (initial value;
 * every successful HELLO replaces it, C7). */
#define ARLO_SESSION_NO_CLIENT 0xFFFFFFFFu

/* §2.2 handover hooks (fired after HELLO_ACK, in this order):
 *  - decoder_flush: flush any partially received frame from the framing
 *    decoder (the integrator wraps arlo_framing_flush, §1.3/§2.2).
 *  - force_idle: force the mode path to IDLE (zero PWM, relay off; the mode
 *    owner applies it only if the mode is PID or RAW, §2.2). */
typedef void (*arlo_session_decoder_flush_fn)(void *user);
typedef void (*arlo_session_force_idle_fn)(void *user);

/* Session state. Exposed so callers can embed or statically allocate it;
 * treat the identity fields as read-only after init. */
typedef struct arlo_session {
    arlo_session_state_t state;
    arlo_session_init_t id;
    /* Host protocol version echoed by the successful HELLO (§2.1: any
     * minor accepted; meaningful only once READY). */
    uint8_t host_major;
    uint8_t host_minor;
    /* Window-1 pending slot (§3.1). Window enforcement is host-side;
     * the MCU processes commands strictly in arrival order, so the slot
     * simply records the in-flight ACKed-class command (the last one the
     * session handed to the dispatcher) that still owes its ACK/NACK. A
     * second command arriving before the first is answered overwrites the
     * slot: it is still processed and answered in arrival order (§3.1).
     * Session-owned commands (HELLO, PING) are answered inside the same
     * handle call and never leave the slot occupied; a successful HELLO
     * frees it (§2.2: HELLO_ACK frees the window slot). */
    uint8_t pending_valid;
    uint8_t pending_msg_id;
    uint8_t pending_seq;
    /* RAW_MOTOR liveness counter (§3.2 RAW watchdog, protocol B2): incremented
     * once per RAW_MOTOR frame accepted in the READY state. Fire-and-forget:
     * RAW_MOTOR never emits a frame and never touches the pending slot. */
    uint32_t raw_motor_liveness;
    /* Controlling client token (§2 C7): the client id of the most
     * recent successful HELLO. ARLO_SESSION_NO_CLIENT until the first one.
     * Commands from any other client are NACK(BUSY) (err 7) until that
     * client re-HELLOs and becomes controlling. */
    uint32_t controlling_client;
    /* §2.2 handover hooks (see arlo_session_decoder_flush_fn /
     * arlo_session_force_idle_fn); NULL hooks are skipped. */
    arlo_session_decoder_flush_fn decoder_flush;
    void *decoder_flush_user;
    arlo_session_force_idle_fn force_idle;
    void *force_idle_user;
    /* Session-owned odometry integrator (protocol §4.1): the
     * ODOM_CLEAR/ENC_CLEAR dispatch applies the matching clear to this
     * state (see session.c). arlo_session_init zeroes it (a valid idle
     * integrator); the integrator/sim owner installs the kinematic
     * parameters and drives arlo_odom_update from the 20 ms tick. */
    arlo_odom_t odom;
    arlo_session_sink sink;
    void *user;
} arlo_session_t;

/* Initialize (or reset) a session to UNSYNC with the given identity.
 * NULL id leaves the identity fields zeroed (board_id 0, version 0.0.0,
 * no caps). sink may be NULL to run the session as a pure state machine
 * with no frame delivery. Handover hooks start unset (see
 * arlo_session_set_handover_hooks). NULL s is a no-op. */
void arlo_session_init(arlo_session_t *s, const arlo_session_init_t *id, arlo_session_sink sink,
                       void *user);

/* Install the §2.2 handover hooks (decoder flush + force IDLE), fired after
 * HELLO_ACK on every repeated successful HELLO. Either callback may be NULL
 * to skip that effect; users are passed back verbatim. NULL session is a
 * no-op. */
void arlo_session_set_handover_hooks(arlo_session_t *s, arlo_session_decoder_flush_fn decoder_flush,
                                     void *decoder_flush_user,
                                     arlo_session_force_idle_fn force_idle, void *force_idle_user);

/* Handle one decoded inbound frame attributed to client_id (§2 C7):
 * a successful HELLO makes client_id the controlling client; commands from
 * any other client are NACK(BUSY) (err 7) until they re-HELLO. See
 * arlo_session_handle for the full contract. */
arlo_session_result_t arlo_session_handle_from(arlo_session_t *s, uint32_t client_id,
                                               uint8_t msg_id, uint8_t seq, const uint8_t *body,
                                               size_t body_len);

/* Handle one decoded inbound frame — the (msg_id, seq, body) an
 * arlo_framing_t sink delivers. Single-client entry point: the frame is
 * attributed to the current controlling client, so the C7 BUSY rule never
 * fires here; multi-client hosts use arlo_session_handle_from.
 * Returns ARLO_SESSION_HANDLED when the session consumed the message (HELLO,
 * PING, a pre-READY NACK(NOT_READY), a READY-state NACK(BUSY), a §3.3
 * NACK(UNKNOWN_MSG) in either state, or a READY-state RAW_MOTOR —
 * fire-and-forget, it only feeds the liveness counter, protocol B2);
 * ARLO_SESSION_UNHANDLED when the dispatcher owns it (known non-session
 * commands once READY from the controlling client; ACKed-class ones occupy
 * the pending slot first).
 * A NULL session returns ARLO_SESSION_UNHANDLED. A NULL body follows the
 * message-specific path and is not generally a no-op; empty-body commands
 * follow their own validation rules. */
arlo_session_result_t arlo_session_handle(arlo_session_t *s, uint8_t msg_id, uint8_t seq,
                                          const uint8_t *body, size_t body_len);

/* Pure §3.4 ACK-scope classifier for msg_id: ACKED vs NEVER for ids
 * assigned in §4, UNKNOWN for unassigned ids (the §3.3 NACK path). Does
 * not touch session state; usable by the dispatcher before any handling. */
arlo_ack_scope_t arlo_session_ack_scope(uint8_t msg_id);

/* Pending-command slot (§3.1): the in-flight ACKed-class command the
 * dispatcher still owes exactly one ACK or NACK. Returns 1 and fills
 * *msg_id and *seq (either may be NULL) when the slot is occupied; 0 when
 * empty. NULL session returns 0. */
int arlo_session_pending(const arlo_session_t *s, uint8_t *msg_id, uint8_t *seq);

/* RAW_MOTOR liveness counter (§3.2 RAW watchdog, protocol B2): one increment
 * per RAW_MOTOR frame accepted in the READY state. RAW_MOTOR is
 * fire-and-forget — no ACK, no window interaction — so this getter is the
 * observable trace of RAW traffic for the watchdog owner.
 * Returns 0 for a NULL session. */
uint32_t arlo_session_raw_motor_liveness(const arlo_session_t *s);

/* Controlling client token (§2 C7): the client id of the most recent
 * successful HELLO, or ARLO_SESSION_NO_CLIENT before the first one.
 * Returns ARLO_SESSION_NO_CLIENT for a NULL session. */
uint32_t arlo_session_controlling_client(const arlo_session_t *s);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_SESSION_H */
