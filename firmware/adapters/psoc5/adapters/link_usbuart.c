/* link_usbuart.c — PSoC 5LP USB CDC link adapter: binds the frozen
 * ports/link.h globals (link_read / link_write_all / link_flush) to the
 * USBUART component (USBFS v3.20, CDC class, Manual buffer management)
 * (bead arlobot-v1o.2.4.1; normative design:
 * docs/design/psoc5-adapter-mapping.md §11.3–§11.5).
 *
 * MANDATED DESIGN DECISIONS (§11.3):
 *
 * (a) NO ZLP. The CDC "end a full-size packet with a zero-length packet"
 *     rule exists for message-packet readers; our protocol is a
 *     delimiter-framed byte stream (COBS + 0x00 delimiter + 50 ms byte-gap
 *     flush, protocol §1) and the host side (cdc-acm/pyserial) reads it as
 *     a stream, so 64 B chunk boundaries are invisible to the framing
 *     layer. The TX pump therefore never calls PutData with length 0.
 *
 * (b) NO EP ISR USER CODE, NO cyapicallbacks.h HOOKS. Nothing of ours runs
 *     in ISR context at all — the stronger form of the §5.2 rule ("move
 *     ISR-received bytes into a ring buffer — no protocol work in interrupt
 *     context"). Bulk OUT NAK flow control (§11.2) keeps the OUT endpoint
 *     NAK'd until GetAll reads it, so the polling loop cannot lose bytes:
 *     a slow poll delays the host instead. Worst-case RX latency is one
 *     superloop iteration, far below 20 ms. Consequence: this adapter has
 *     ZERO critical sections — see the concurrency rules below.
 *
 * (c) DROP-OLDEST TELEMETRY TX POLICY (§11.4, protocol §1 "drop-oldest
 *     telemetry, never block control replies"). The TX buffer is a ring of
 *     frame SLOTS (one encoded frame per slot, each tagged TELEMETRY or
 *     CONTROL by the class argument of link_write_all). With the host gone
 *     but VBUS present, CDCIsReady() stays false, the pump stalls, the ring
 *     fills, and a new frame evicts the OLDEST queued TELEMETRY slot (a
 *     control reply is never evicted); if nothing is evictable the new
 *     frame is refused. Either way the frame is lost, the link is alive,
 *     and the core sees DROPPED — the session survives (recovery is
 *     automatic: when the host returns, CDCIsReady() goes true and the
 *     pump resumes). Only "no link" reports DEAD. Evicting a partially
 *     sent slot truncates that frame on the wire — sanctioned by the same
 *     precedent as the flush-cap discard below (the host framer resyncs,
 *     protocol §1.3). The RX ring SURVIVES link_down (ports/link.h: "bytes
 *     already received remain readable after the peer disconnects"); the
 *     TX ring is DISCARDED on both config edges — undelivered bytes are
 *     lost, never re-queued (flush contract), and a fresh configuration is
 *     a fresh session (HELLO required, protocol §2).
 *
 * CONCURRENCY RULES (§11.5, all enforced by construction here):
 *   1. The rings and s_cdc_ready are superloop-only state. The generated EP
 *      ISRs touch only CDC-layer internals, never adapter memory → zero
 *      critical sections anywhere in this file.
 *   2. All USBUART_* CDC calls happen in superloop context only
 *      (link_usbuart_service / link_*). Never call them from an ISR or the
 *      SysTick callback.
 *   3. IsConfigurationChanged() is clear-on-read → exactly one poller:
 *      link_usbuart_service().
 */
#include "project.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "arlobot_codec.h" /* ARLO_FRAME_MAX_PAYLOAD_BYTES */
#include "link.h"
#include "link_usbuart.h"
#include "time.h"

/* Ring sizing (§11.3): the largest encoded frame is 162 B
 * (ARLO_FRAME_MAX_PAYLOAD_BYTES = 160 + COBS code + delimiter); commands
 * are window-1 so 256 B RX is a full frame plus slack. TX is a FRAME-SLOT
 * ring (decision (c)): 4 slots of one max frame each (648 B, ≈ the old
 * 512 B byte ring) so eviction can drop a whole telemetry frame without
 * touching bytes of others. Both ring counts are powers of two so the
 * free-running indices mask directly. */
#define LINK_RX_RING_SIZE 256u
#define LINK_TX_MAX_FRAME (ARLO_FRAME_MAX_PAYLOAD_BYTES + 2u)
#define LINK_TX_SLOTS 4u
#define LINK_EP_MAX_PACKET 64u /* bulk EP packet size (config descriptor) */
#define LINK_FLUSH_CAP_MS 50u  /* §11.3 flush bound ≪ 200 ms WDT window */

/* All state is file-static and superloop-only (§11.5 rule 1). */
static uint8_t s_rx_ring[LINK_RX_RING_SIZE];
static uint16_t s_rx_head; /* free-running; index = n & (SIZE-1) */
static uint16_t s_rx_tail;
static uint8_t s_tx_mem[LINK_TX_SLOTS * LINK_TX_MAX_FRAME];
static uint16_t s_tx_len[LINK_TX_SLOTS];  /* frame bytes in slot (0 = empty) */
static uint16_t s_tx_sent[LINK_TX_SLOTS]; /* bytes already handed to the EP */
static uint8_t s_tx_cls[LINK_TX_SLOTS];   /* arlo_link_tx_class_t per slot */
static uint8_t s_tx_head;                 /* free-running slot index */
static uint8_t s_tx_tail;
static volatile uint32_t s_rx_drops; /* RX ring-full packet drops */
static volatile uint32_t s_tx_drops; /* TX evictions, refusals, flush discards */
static bool s_cdc_ready;             /* CDC_Init has run for this config */
static bool s_tx_stalled;            /* last flush hit the cap: host not consuming IN */

uint32_t link_usbuart_rx_drop_count(void) {
    return s_rx_drops;
}

uint32_t link_usbuart_tx_drop_count(void) {
    return s_tx_drops;
}

/* --- ring helpers (superloop-only, §11.5 rule 1) --------------------------- */

static uint16_t rx_count(void) {
    return (uint16_t)(s_rx_tail - s_rx_head);
}

static uint16_t rx_free(void) {
    return (uint16_t)(LINK_RX_RING_SIZE - rx_count());
}

static void rx_reset(void) {
    s_rx_head = 0u;
    s_rx_tail = 0u;
}

static void rx_append(const uint8_t *src, uint16_t n) {
    for (uint16_t i = 0u; i < n; i++) {
        s_rx_ring[s_rx_tail & (LINK_RX_RING_SIZE - 1u)] = src[i];
        s_rx_tail++;
    }
}

static uint16_t tx_count(void) {
    return (uint16_t)(s_tx_tail - s_tx_head); /* slots; ≤ LINK_TX_SLOTS */
}

static uint16_t tx_free(void) {
    return (uint16_t)(LINK_TX_SLOTS - tx_count());
}

static void tx_reset(void) {
    s_tx_head = 0u;
    s_tx_tail = 0u;
    (void)memset(s_tx_len, 0, sizeof s_tx_len);
    (void)memset(s_tx_sent, 0, sizeof s_tx_sent);
}

static void tx_append(const uint8_t *src, uint16_t n, arlo_link_tx_class_t cls) {
    uint8_t t = (uint8_t)(s_tx_tail & (LINK_TX_SLOTS - 1u));
    (void)memcpy(&s_tx_mem[t * LINK_TX_MAX_FRAME], src, n);
    s_tx_len[t] = n;
    s_tx_sent[t] = 0u;
    s_tx_cls[t] = (uint8_t)cls;
    s_tx_tail++;
}

/* Drop-oldest telemetry eviction (decision (c)): free the OLDEST queued
 * TELEMETRY slot, keeping frame order for everything else. A partially
 * sent slot truncates that frame on the wire — sanctioned by the flush-
 * discard precedent (host framer resyncs, protocol §1.3). CONTROL slots
 * are never evicted: "never block control replies" (§1). Counts the
 * eviction in s_tx_drops. Returns false when nothing is evictable. */
static bool tx_evict_oldest_telemetry(void) {
    for (uint8_t i = s_tx_head; i != s_tx_tail; i++) {
        uint8_t k = (uint8_t)(i & (LINK_TX_SLOTS - 1u));
        if (s_tx_cls[k] != (uint8_t)ARLO_LINK_TX_TELEMETRY) {
            continue;
        }
        /* Shift every later slot down one, then retire the tail slot. */
        for (uint8_t j = i; (uint8_t)(j + 1u) != s_tx_tail; j++) {
            uint8_t a = (uint8_t)(j & (LINK_TX_SLOTS - 1u));
            uint8_t b = (uint8_t)((j + 1u) & (LINK_TX_SLOTS - 1u));
            (void)memcpy(&s_tx_mem[a * LINK_TX_MAX_FRAME], &s_tx_mem[b * LINK_TX_MAX_FRAME],
                         LINK_TX_MAX_FRAME);
            s_tx_len[a] = s_tx_len[b];
            s_tx_sent[a] = s_tx_sent[b];
            s_tx_cls[a] = s_tx_cls[b];
        }
        s_tx_tail--;
        k = (uint8_t)(s_tx_tail & (LINK_TX_SLOTS - 1u));
        s_tx_len[k] = 0u;
        s_tx_sent[k] = 0u;
        s_tx_drops++;
        return true;
    }
    return false;
}

/* Discard the whole backlog and count it (flush contract: undelivered
 * frames are lost, decision (c) + gap G4: flush-cap discards share the
 * drop counter with evictions and refusals). */
static void tx_discard_counted(void) {
    s_tx_drops += tx_count();
    tx_reset();
}

/* Pop ≤ 64 B from the head slot into dst for one PutData; returns the
 * count (≥ 1 when the caller checked the ring nonempty — never 0, so no
 * ZLP, decision (a)). A fully sent slot retires. */
static uint16_t tx_pop(uint8_t *dst) {
    uint8_t h = (uint8_t)(s_tx_head & (LINK_TX_SLOTS - 1u));
    uint16_t remain = (uint16_t)(s_tx_len[h] - s_tx_sent[h]);
    uint16_t n = (remain > LINK_EP_MAX_PACKET) ? LINK_EP_MAX_PACKET : remain;
    (void)memcpy(dst, &s_tx_mem[h * LINK_TX_MAX_FRAME + s_tx_sent[h]], n);
    s_tx_sent[h] = (uint16_t)(s_tx_sent[h] + n);
    if (s_tx_sent[h] == s_tx_len[h]) {
        s_tx_len[h] = 0u;
        s_tx_sent[h] = 0u;
        s_tx_head++;
    }
    return n;
}

/* --- pumps (§11.3 service steps 2 and 3) ----------------------------------- */

/* RX pump: endpoint → ring. GetAll re-arms the OUT endpoint whether or not
 * the packet fits, so a ring-full drop loses the packet but never wedges
 * the endpoint (§11.3 RX pump rule). */
static void rx_pump(void) {
    uint8_t tmp[LINK_EP_MAX_PACKET];
    while (s_cdc_ready && USBUART_DataIsReady() != 0u) {
        uint16_t n = USBUART_GetAll(tmp);
        if (n == 0u) {
            break; /* defensive: never spin if ready-without-data */
        }
        if (rx_free() < n) {
            s_rx_drops++; /* whole packet dropped; endpoint already re-armed */
            continue;
        }
        rx_append(tmp, n);
    }
}

/* TX pump: ring → endpoint. CDCIsReady gates every PutData (§11.2); the
 * pump stalls harmlessly when the host is not consuming (decision (c)). */
static void tx_pump(void) {
    uint8_t tmp[LINK_EP_MAX_PACKET];
    while (s_cdc_ready && USBUART_CDCIsReady() != 0u && tx_count() > 0u) {
        uint16_t n = tx_pop(tmp);
        USBUART_PutData(tmp, n);
    }
}

/* --- adapter entry points --------------------------------------------------- */

/* Boot-table entry (safety §3, position: last, after NVRAM load): start the
 * USB block and return immediately — never wait for enumeration, the
 * superloop and WDT must keep running (mapping §11.2 lifecycle). The 5-V
 * mode copies legacy usbif.c:88 (F3 confirms against the board rail). */
void link_usbuart_boot(void) {
    USBUART_Start(0u, USBUART_5V_OPERATION);
}

/* One superloop pass: config edge first (an edge returns immediately — the
 * rings were just reset, pumping on the same iteration is pointless), then
 * the RX and TX pumps. The ONLY poller of IsConfigurationChanged()
 * (clear-on-read, §11.5 rule 3). */
link_usbuart_event_t link_usbuart_service(void) {
    if (USBUART_IsConfigurationChanged() != 0u) {
        if (USBUART_GetConfiguration() != 0u) {
            /* Configured: fresh session (decision (c)) — clear both rings,
             * init the CDC layer, go ready. */
            rx_reset();
            tx_reset();
            s_tx_stalled = false; /* fresh session: host is present */
            (void)USBUART_CDC_Init();
            s_cdc_ready = true;
            return LINK_USBUART_UP;
        }
        /* Unconfigured: discard TX (never re-queued), keep RX readable
         * (ports/link.h survives-disconnect rule), go down. */
        tx_reset();
        s_cdc_ready = false;
        return LINK_USBUART_DOWN;
    }
    rx_pump();
    tx_pump();
    return LINK_USBUART_NONE;
}

/* --- ports/link.h bindings --------------------------------------------------- */

/* Drain the RX ring; never blocks; 0 when empty — including while the link
 * is down, since bytes received before a disconnect stay readable
 * (decision (c)). */
uint16_t link_read(uint8_t *buf, uint16_t cap) {
    uint16_t n = 0u;
    while (n < cap && rx_count() > 0u) {
        buf[n] = s_rx_ring[s_rx_head & (LINK_RX_RING_SIZE - 1u)];
        s_rx_head++;
        n++;
    }
    return n;
}

/* Never blocks (the fix for the legacy PutString stuck-loop, usbif.c:113-
 * 118), all-or-nothing per frame (ports/link.h): DEAD when the link is
 * down; DROPPED when the frame cannot fit and nothing is evictable (or the
 * length is not a valid frame); otherwise the frame is queued whole and
 * the oldest queued TELEMETRY slot is evicted if needed to make room —
 * decision (c), protocol §1 drop-oldest telemetry. */
arlo_link_tx_t link_write_all(const uint8_t *data, uint16_t len, arlo_link_tx_class_t cls) {
    if (!s_cdc_ready) {
        return ARLO_LINK_TX_DEAD;
    }
    if (len == 0u) {
        return ARLO_LINK_TX_OK;
    }
    if (len > LINK_TX_MAX_FRAME) {
        s_tx_drops++; /* not a frame this link can carry: lost, link alive */
        return ARLO_LINK_TX_DROPPED;
    }
    if (tx_free() == 0u && !tx_evict_oldest_telemetry()) {
        s_tx_drops++; /* ring full of control frames: nothing to evict */
        return ARLO_LINK_TX_DROPPED;
    }
    tx_append(data, len, cls);
    return ARLO_LINK_TX_OK;
}

/* Flush: run the TX pump until the ring is empty, then wait for the host to
 * consume the final endpoint packet, all bounded by ONE 50 ms wall-clock
 * cap; on cap expiry the backlog is DISCARDED (decision (c): undelivered
 * bytes are lost, never re-queued). Four rules keep the superloop's tick
 * cadence intact (safety §4 loop_overrun):
 *  - An EMPTY ring returns immediately — never wait on CDCIsReady() with
 *    nothing to send. A host that stopped polling IN (serial port closed
 *    while VBUS/config stay up) holds CDCIsReady() low forever, and
 *    waiting on it here stalled every iteration ~50 ms → five >20 ms tick
 *    gaps → spurious loop_overrun latch (bench: latched within ~250 ms of
 *    every probe port-close).
 *  - The cap break must DROP the ring, not just exit: leaving the bytes
 *    made every following flush spin the full cap again (permanent 50 ms
 *    iterations). One bounded stall, one drop, then fast iterations.
 *  - The drop is STICKY (s_tx_stalled). The core refills the TX ring with
 *    telemetry every tick, so a single drop is not enough: the very next
 *    flush sees a non-empty ring and would spin the full 50 ms cap again,
 *    re-stalling every iteration → loop_overrun (bench: LOOP_OVERRUN still
 *    latched ~350 ms after port-close even with the drop fix). Once the cap
 *    is hit, later flushes drop the incoming backlog FAST (no cap spin)
 *    until CDCIsReady() shows the host has resumed polling IN, which clears
 *    the flag and restores the bounded drain. A host that just sent a
 *    command is by definition polling IN, so the C21 flush-then-reset ACK
 *    still gets its full bounded drain.
 *  - After the ring drains, a flush that STARTED with bytes additionally
 *    waits for CDCIsReady() to go true: PutData only COPIES bytes into the
 *    component's endpoint buffer, so the ring reads empty while the final
 *    packet still sits in the endpoint, and CDCIsReady() stays low until
 *    the host IN-polls (consumes) it. ADR-0033 §4 makes "ACK, then reboot"
 *    binding on PSoC: the ACK must be fully transmitted — delivered to the
 *    host — before a RESET acts, so returning at ring-empty would let a
 *    RESET reboot before the host ever read the ACK. The wait shares the
 *    SAME start deadline (no second or additive timeout). On expiry here
 *    the bytes are already handed to the component and cannot be recalled:
 *    return with the sticky flag set so later flushes fast-drop the refill
 *    backlog (decision (c): host-gone bytes are lost).
 * 50 ms ≪ the 200 ms WDT window, so no feed is needed inside (safety §3
 * C21 flush-then-reset primitive). Wrap-safe two's-complement delta per
 * ports/time.h. */
void link_flush(void) {
    if (!s_cdc_ready || tx_count() == 0u) {
        return; /* nothing in flight: down, or empty ring — never wait */
    }
    if (s_tx_stalled) {
        if (USBUART_CDCIsReady() == 0u) {
            tx_discard_counted(); /* host still gone: drop the refill fast, no cap spin */
            return;
        }
        s_tx_stalled = false; /* host resumed polling IN: bounded drain again */
    }
    uint32_t start = time_ms();
    while (tx_count() > 0u) {
        tx_pump();
        if (tx_count() == 0u) {
            break; /* ring drained: fall through to the endpoint wait below */
        }
        if ((uint32_t)(time_ms() - start) >= LINK_FLUSH_CAP_MS) {
            tx_discard_counted(); /* host gone mid-drain: backlog lost (decision (c)) */
            s_tx_stalled = true;  /* sticky: later flushes drop the refill fast */
            return;
        }
    }
    /* Endpoint-completion wait (ADR-0033 §4): the ring is empty but the
     * final PutData packet may still sit in the endpoint. CDCIsReady()
     * going true is the "host consumed it" signal. Same deadline as the
     * drain — the total flush stays bounded by LINK_FLUSH_CAP_MS. */
    while (USBUART_CDCIsReady() == 0u) {
        if ((uint32_t)(time_ms() - start) >= LINK_FLUSH_CAP_MS) {
            s_tx_stalled = true; /* host never took the packet: sticky drop */
            return;
        }
    }
}
