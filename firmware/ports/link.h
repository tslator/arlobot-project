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

#include <stdbool.h>
#include <stdint.h>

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

/* Accept the len bytes at data (data non-NULL) for transmission in order.
 * All-or-nothing: either every byte is accepted (returns true) or nothing is
 * transmitted (returns false) — a false return means the bytes were dropped,
 * e.g. no link or a full TX buffer. Dropping is the sanctioned TX behavior
 * when the host is gone (psoc5-adapter-mapping Q5 NACK-free drop policy):
 * telemetry is simply lost, and command reliability is the host's retry
 * budget (protocol §3.2), not the port's. Must not block indefinitely:
 * adapters bound any blocking to their own buffer/backpressure behavior. */
bool link_write_all(const uint8_t *data, uint16_t len);

/* Block until every byte accepted by link_write_all has been physically
 * transmitted (for CDC: the TX FIFO is drained). Bounded by the link data
 * rate; a link that dies mid-drain returns anyway — undelivered bytes are
 * lost, never re-queued. This is the primitive behind the frozen "ACK, then
 * reboot" rule: safety §3 (C21) requires the ACK to be fully transmitted
 * before a RESET acts, i.e. flush, then reset. */
void link_flush(void);

#endif /* ARLO_PORTS_LINK_H */
