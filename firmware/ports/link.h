/* ports/link.h — byte-stream link port interface (repo-plan §3.1: "byte-stream
 * TX/RX"; mcu-firmware §4.1: "byte-stream TX/RX, nonblocking read into core
 * buffer").
 *
 * Header-only port (repo-plan §2: ports/ holds headers, adapters hold the
 * implementations, following the ports/nvm.h precedent). The core treats the
 * link as an opaque bidirectional byte stream: framing (COBS + CRC16,
 * delimiter resync, the 50 ms byte-gap flush) is core policy in core/framing.c
 * (protocol §1, §1.3), and session/HELLO/ACK rules live in core/session.c
 * (protocol §2–§3). Adapters bind this seam per target:
 *   - Linux sim: single-client TCP socket, TCP_NODELAY on every link socket
 *     (adapters/sim/link_tcp.c; protocol §1.3 B7)
 *   - PSoC 5LP: USB CDC (protocol §2; adapter moves ISR-received bytes into
 *     a ring buffer — no protocol work in interrupt context,
 *     psoc5-adapter-mapping §5.2)
 *
 * The port carries no policy: no framing, no liveness timers, no retry logic.
 * Link liveness is decided above the seam — the host by telemetry silence
 * (protocol §3.2), the MCU by the session/RAW-watchdog rules.
 */
#ifndef ARLO_PORTS_LINK_H
#define ARLO_PORTS_LINK_H

#include <stdint.h>

/* Outcome of a link_write_all call (protocol §1 TX policy). The bool
 * predecessor could not separate "the host is slow" from "the host is gone",
 * and the core resolved every failure as session death — a spec violation
 * (frozen §1: drop-oldest telemetry, never block control replies). */
typedef enum {
    ARLO_LINK_TX_OK = 0,      /* every byte accepted for transmission */
    ARLO_LINK_TX_DROPPED = 1, /* backpressure: buffer full / EAGAIN. The frame
                               * is lost but the link is alive — the session
                               * MUST survive (spec §1 drop policy). */
    ARLO_LINK_TX_DEAD = 2     /* no link / peer EOF / hard error (EPIPE,
                               * ECONNRESET, ENOTCONN, device gone). The
                               * adapter tears the session down. */
} arlo_link_tx_t;

/* Frame class for the §1 TX policy: telemetry (msg ids 0x2x: STATUS, ODOM,
 * ENCODERS, SAMPLE) is evictable under backpressure; everything else
 * (ACK/NACK/HELLO_ACK/replies/FAULT) is a control frame the adapter must
 * never evict — command reliability is the host's retry budget (§3.2). */
typedef enum {
    ARLO_LINK_TX_TELEMETRY = 0,
    ARLO_LINK_TX_CONTROL = 1
} arlo_link_tx_class_t;

/* Copy up to cap received bytes of the inbound stream into buf (buf non-NULL,
 * cap > 0). Never blocks: returns the number of bytes copied, 0 when nothing
 * is available right now — including when the link is down, since the port
 * does not distinguish idle from disconnected (liveness is decided above the
 * seam, see header comment). Bytes already received remain readable after the
 * peer disconnects. The adapter must not lose bytes between polls: an
 * ISR-fed ring buffer is adapter-internal state (psoc5-adapter-mapping §5.2).
 * The core applies the protocol §1.3 byte-gap flush using the time.h port
 * clock; the adapter needs no timing of its own here. */
uint16_t link_read(uint8_t *buf, uint16_t cap);

/* Accept one complete frame (len bytes at data, data non-NULL, len = one
 * encoded frame) for transmission in order. All-or-nothing per frame: the
 * return is ARLO_LINK_TX_OK only when every byte was accepted, otherwise
 * nothing further of this frame is transmitted and the reason is reported:
 *   - ARLO_LINK_TX_DROPPED — backpressure (TX ring / socket buffer full,
 *     EAGAIN): the frame is lost, the link is alive, the session survives.
 *     This is the sanctioned TX behavior (protocol §1 "drop-oldest
 *     telemetry, never block control replies"; psoc5-adapter-mapping Q5
 *     NACK-free drop policy): telemetry is simply lost, and command
 *     reliability is the host's retry budget (protocol §3.2), not the
 *     port's. cls tells the adapter whether the frame may be evicted later
 *     (TELEMETRY) or must never be (CONTROL).
 *   - ARLO_LINK_TX_DEAD — no link, peer EOF, or hard error (EPIPE,
 *     ECONNRESET, ENOTCONN): the adapter tears the session down.
 * A DROPPED frame may leave a partial frame on the wire when the transport
 * accepted some bytes before refusing the rest (e.g. a nonblocking socket
 * filling mid-frame): the byte stream stays deliverable, and the host-side
 * framer resyncs per protocol §1.3. Adapters should minimize this (e.g.
 * gate on writability) but must not treat it as an error.
 * Must not block indefinitely: adapters bound any blocking to their own
 * buffer/backpressure behavior. */
arlo_link_tx_t link_write_all(const uint8_t *data, uint16_t len, arlo_link_tx_class_t cls);

/* Block until every byte accepted by link_write_all has been physically
 * transmitted (for CDC: the TX FIFO is drained). Bounded by the link data
 * rate; a link that dies mid-drain returns anyway — undelivered bytes are
 * lost, never re-queued. This is the primitive behind the frozen "ACK, then
 * reboot" rule: safety §3 (C21) requires the ACK to be fully transmitted
 * before a RESET acts, i.e. flush, then reset. */
void link_flush(void);

#endif /* ARLO_PORTS_LINK_H */
