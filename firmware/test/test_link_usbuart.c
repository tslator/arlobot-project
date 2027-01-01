/* test_link_usbuart.c — Unity suite for the PSoC 5LP USB CDC link adapter
 * (bead arlobot-v1o.2.4.1): adapters/psoc5/adapters/link_usbuart.c compiled
 * on the host against the mocked USBUART CDC surface in test/mocks/psoc5usb/
 * (L2 layer, docs/design/psoc5-adapter-mapping.md §11). Discharges the §11.3
 * design matrix: boot nonblocking with exactly one Start, config-edge
 * UP/DOWN sequencing (rings cleared on UP, TX discarded on DOWN, CDC_Init
 * exactly once per configured edge), RX pump byte-exactness incl.
 * multi-packet, ring-full drop with the endpoint still drained, TX ≤ 64 B
 * chunking and stall behavior, link_write_all tri-state results with
 * drop-oldest telemetry eviction and control-full refusal (bead
 * arlobot-y531.2), link_flush
 * completion vs the 50 ms cap with backlog drop (steppable clock — no
 * wall-clock sleeps; flush-cap discards share the TX drop counter), the empty-ring no-wait rule,
 * and the sticky post-cap fast drop that keeps tick cadence while the core keeps refilling the
 * ring, RX survival across link_down, TX discard across edges, no ZLP, and GetChar never called.
 * This is L2 evidence only: it proves adapter logic against mocks, never silicon behavior (L3/F4
 * not discharged here). Flush also discharges the ADR-0033 §4 endpoint-completion contract (bead
 * arlobot-thlj.10): a flush that started with bytes waits, inside the same
 * bounded cap, for the host to consume the final endpoint packet.
 */
#include <string.h>

#include "link.h"
#include "link_usbuart.h"
#include "mock_usbuart.h"
#include "project.h"
#include "time.h"
#include "unity.h"

/* Steppable clock seam for ports/time.h: time_ms() returns the virtual now
 * and advances it by s_step per call. s_step = 0 freezes the clock (safe
 * only where the adapter provably does not spin); s_step = 1 makes the
 * 50 ms flush cap reachable in bounded iterations with no wall-clock sleep. */
static uint32_t s_now;
static uint32_t s_step;

uint32_t time_ms(void) {
    uint32_t t = s_now;
    s_now += s_step;
    return t;
}

void setUp(void) {
    mock_usbuart_reset();
    s_now = 0u;
    s_step = 0u;
    /* Every test starts from a clean link-UP session with the TX pump
     * stalled (IN not ready), so queued bytes stay in the ring until a
     * test enables consumption. */
    mock_usbuart_config_edge(1);
    TEST_ASSERT_EQUAL_INT(LINK_USBUART_UP, link_usbuart_service());
    mock_usbuart_set_in_ready(0);
    mock_usbuart_clear_log();
}

void tearDown(void) {}

/* Drive a DOWN edge, asserting the adapter reports it. */
static void drive_down(void) {
    mock_usbuart_config_edge(0);
    TEST_ASSERT_EQUAL_INT(LINK_USBUART_DOWN, link_usbuart_service());
}

/* Recognizable byte pattern. */
static void fill_pattern(uint8_t *buf, unsigned len) {
    for (unsigned i = 0; i < len; i++) {
        buf[i] = (uint8_t)(0xA1u + i * 3u);
    }
}

/* Count log events of one kind. */
static unsigned count_event(int event) {
    unsigned n = 0u;
    for (unsigned i = 0; i < mock_usbuart_log_len; i++) {
        if (mock_usbuart_log[i].event == event) {
            n++;
        }
    }
    return n;
}

/* Assert the recorded PutData chunk sizes equal expected[] (in order), that
 * no chunk is 0 (no ZLP, decision (a)), and that every PutData happened
 * while IN-ready (aux == 1: the pump never writes into a NAK'd endpoint). */
static void assert_putdata_chunks(const int *expected, unsigned n) {
    unsigned seen = 0u;
    for (unsigned i = 0; i < mock_usbuart_log_len; i++) {
        if (mock_usbuart_log[i].event != MOCK_USB_PUT_DATA) {
            continue;
        }
        TEST_ASSERT_TRUE_MESSAGE(seen < n, "unexpected extra PutData");
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected[seen], mock_usbuart_log[i].value,
                                      "PutData chunk size");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, mock_usbuart_log[i].aux, "PutData while IN not ready");
        TEST_ASSERT_TRUE_MESSAGE(mock_usbuart_log[i].value > 0, "ZLP sent");
        seen++;
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(n, seen, "PutData count");
}

/* --- boot (§11.3: Start once, never waits for enumeration) ------------------ */

static void test_boot_issues_single_start(void) {
    mock_usbuart_clear_log();
    link_usbuart_boot(); /* returns immediately: the mock never blocks */
    TEST_ASSERT_EQUAL_UINT(1u, mock_usbuart_log_len);
    TEST_ASSERT_EQUAL_INT(MOCK_USB_START, mock_usbuart_log[0].event);
    TEST_ASSERT_EQUAL_INT(0, mock_usbuart_log[0].value); /* device 0 */
    TEST_ASSERT_EQUAL_INT(USBUART_5V_OPERATION, mock_usbuart_log[0].aux);
}

/* --- service with no edge: pumps only, no config traffic -------------------- */

static void test_service_none_without_edge(void) {
    TEST_ASSERT_EQUAL_INT(LINK_USBUART_NONE, link_usbuart_service());
    /* The only traffic is the single clear-on-read config poll: no CDC
     * calls, no pumps (rings empty, IN not ready). */
    TEST_ASSERT_EQUAL_UINT(1u, mock_usbuart_log_len);
    TEST_ASSERT_EQUAL_INT(MOCK_USB_CONFIG_CHANGED, mock_usbuart_log[0].event);
    TEST_ASSERT_EQUAL_INT(0, mock_usbuart_log[0].value); /* flag was clear */
}

/* --- config edges (§11.3 service step 1) ------------------------------------ */

/* UP edge: clears both rings, runs CDC_Init exactly once, returns UP. */
static void test_edge_up_clears_rings_and_inits_cdc(void) {
    uint8_t rx[5], buf[16];
    fill_pattern(rx, sizeof(rx));
    mock_usbuart_inject_out(rx, 5);
    link_usbuart_service(); /* RX pump fills the ring */
    uint8_t tx[10];
    fill_pattern(tx, sizeof(tx));
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));

    mock_usbuart_clear_log();
    mock_usbuart_config_edge(1);
    TEST_ASSERT_EQUAL_INT(LINK_USBUART_UP, link_usbuart_service());
    TEST_ASSERT_EQUAL_UINT(1u, count_event(MOCK_USB_CDC_INIT));
    TEST_ASSERT_EQUAL_INT(1, mock_usbuart_log[0].value); /* changed flag */
    /* RX ring was cleared on the edge. */
    TEST_ASSERT_EQUAL_UINT(0u, link_read(buf, sizeof(buf)));
    /* TX ring was cleared: with IN ready, nothing reaches the wire. */
    mock_usbuart_set_in_ready(1);
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_tx_wire_len);
}

/* DOWN edge: TX discarded, RX ring survives (ports/link.h contract). */
static void test_edge_down_discards_tx_keeps_rx(void) {
    uint8_t rx[5], buf[16];
    fill_pattern(rx, sizeof(rx));
    mock_usbuart_inject_out(rx, 5);
    link_usbuart_service();
    uint8_t tx[10];
    fill_pattern(tx, sizeof(tx));
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));

    drive_down();
    /* Bytes received before the disconnect remain readable. */
    TEST_ASSERT_EQUAL_UINT(5u, link_read(buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_MEMORY(rx, buf, 5);
    /* TX was discarded on the DOWN edge: after re-establishing the link
     * with IN ready, the stale bytes never reach the wire. */
    mock_usbuart_set_in_ready(1);
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_tx_wire_len);
}

/* CDC_Init runs exactly once per configured edge (two UP edges → two). */
static void test_cdc_init_once_per_configured_edge(void) {
    mock_usbuart_clear_log();
    mock_usbuart_config_edge(1);
    TEST_ASSERT_EQUAL_INT(LINK_USBUART_UP, link_usbuart_service());
    TEST_ASSERT_EQUAL_UINT(1u, count_event(MOCK_USB_CDC_INIT));
    mock_usbuart_config_edge(1);
    TEST_ASSERT_EQUAL_INT(LINK_USBUART_UP, link_usbuart_service());
    TEST_ASSERT_EQUAL_UINT(2u, count_event(MOCK_USB_CDC_INIT));
}

/* §11.3 sequences CDC_Init only on the configured edge; the design does not
 * gate s_cdc_ready on the CDC_Init return value, so a failing init still
 * transitions UP (documented behavior, not a silent divergence). */
static void test_cdc_init_result_not_gated(void) {
    mock_usbuart_set_cdc_init_result(0u);
    mock_usbuart_config_edge(1);
    TEST_ASSERT_EQUAL_INT(LINK_USBUART_UP, link_usbuart_service());
    uint8_t d = 0x5Au;
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(&d, 1, ARLO_LINK_TX_CONTROL));
}

/* --- RX pump (§11.3 service step 2) ----------------------------------------- */

/* Multi-packet RX is appended byte-exact and the endpoint is drained. */
static void test_rx_pump_multi_packet_exact(void) {
    uint8_t big[94], buf[128];
    fill_pattern(big, sizeof(big));
    mock_usbuart_inject_out(big, 64);
    mock_usbuart_inject_out(big + 64, 30);
    TEST_ASSERT_EQUAL_INT(LINK_USBUART_NONE, link_usbuart_service());
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_out_packets()); /* endpoint re-armed */
    TEST_ASSERT_EQUAL_UINT(2u, count_event(MOCK_USB_GET_ALL));
    TEST_ASSERT_EQUAL_UINT(94u, link_read(buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_MEMORY(big, buf, sizeof(big));
    TEST_ASSERT_EQUAL_UINT(0u, link_read(buf, sizeof(buf))); /* drained */
}

/* Ring-full: the packet is dropped and counted, but GetAll still drained
 * the endpoint (no byte loss on the endpoint side, §11.3). */
static void test_rx_ring_full_drop_counts_and_drains(void) {
    uint8_t pkt[64], buf[300];
    fill_pattern(pkt, sizeof(pkt));
    for (unsigned i = 0u; i < 4u; i++) {
        mock_usbuart_inject_out(pkt, 64);
    }
    link_usbuart_service(); /* 256 B: RX ring exactly full */
    uint32_t before = link_usbuart_rx_drop_count();

    mock_usbuart_inject_out(pkt, 64);
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(before + 1u, link_usbuart_rx_drop_count());
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_out_packets()); /* re-armed anyway */
    /* The four accepted packets are intact and readable in order. */
    TEST_ASSERT_EQUAL_UINT(256u, link_read(buf, sizeof(buf)));
}

/* Defensive: DataIsReady true with GetAll returning 0 must not spin. */
static void test_rx_getall_empty_race_no_spin(void) {
    uint32_t before = link_usbuart_rx_drop_count();
    mock_usbuart_inject_getall_empty(1);
    TEST_ASSERT_EQUAL_INT(LINK_USBUART_NONE, link_usbuart_service());
    TEST_ASSERT_EQUAL_UINT(before, link_usbuart_rx_drop_count());
}

/* --- TX pump (§11.3 service step 3) ----------------------------------------- */

/* 150 B drains as 64 + 64 + 22, byte-exact on the wire. */
static void test_tx_pump_chunking(void) {
    uint8_t tx[150], wire_check[150];
    fill_pattern(tx, sizeof(tx));
    mock_usbuart_set_in_ready(1);
    mock_usbuart_set_auto_consume(1);
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    mock_usbuart_clear_log();
    link_usbuart_service();
    static const int expected[] = {64, 64, 22};
    assert_putdata_chunks(expected, 3);
    TEST_ASSERT_EQUAL_UINT(150u, mock_usbuart_tx_wire_len);
    memcpy(wire_check, mock_usbuart_tx_wire, 150);
    TEST_ASSERT_EQUAL_MEMORY(tx, wire_check, 150);
}

/* IN not ready: the pump stalls with zero PutData. Recovery is stepwise:
 * each host consumption (consume_in) releases exactly one more chunk, and
 * the pump resumes automatically (§11.4). */
static void test_tx_pump_stalls_until_ready(void) {
    uint8_t tx[150];
    fill_pattern(tx, sizeof(tx));
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    mock_usbuart_clear_log();
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(0u, count_event(MOCK_USB_PUT_DATA));
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_tx_wire_len);
    mock_usbuart_set_in_ready(1);
    link_usbuart_service(); /* one chunk goes out, IN stalls again */
    TEST_ASSERT_EQUAL_UINT(64u, mock_usbuart_tx_wire_len);
    mock_usbuart_consume_in();
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(128u, mock_usbuart_tx_wire_len);
    mock_usbuart_consume_in();
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(150u, mock_usbuart_tx_wire_len);
    TEST_ASSERT_EQUAL_UINT(3u, count_event(MOCK_USB_PUT_DATA));
}

/* --- link_write_all tri-state + drop-oldest telemetry (ports/link.h) -------- */

/* Rejected DEAD when the link is down: nothing queued, no wire activity. */
static void test_write_all_rejects_when_down(void) {
    uint8_t d = 0x5Au;
    drive_down();
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_DEAD, link_write_all(&d, 1, ARLO_LINK_TX_CONTROL));
    mock_usbuart_set_in_ready(1);
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_tx_wire_len);
}

/* A frame larger than one slot is refused whole (DROPPED, counted): the
 * slot ring never enqueues a partial frame. */
static void test_write_all_oversize_dropped(void) {
    uint8_t big[163];
    fill_pattern(big, sizeof(big));
    uint32_t before = link_usbuart_tx_drop_count();
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_DROPPED,
                          link_write_all(big, sizeof(big), ARLO_LINK_TX_TELEMETRY));
    TEST_ASSERT_EQUAL_UINT(before + 1u, link_usbuart_tx_drop_count());
    mock_usbuart_set_in_ready(1);
    mock_usbuart_set_auto_consume(1);
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_tx_wire_len);
}

/* Ring full of telemetry: a control reply evicts the OLDEST telemetry
 * slot (protocol §1 "never block control replies"), is counted as one
 * drop, and the surviving frames reach the wire whole and in order —
 * never a partial enqueue. */
static void test_write_all_control_evicts_oldest_telemetry(void) {
    uint8_t slot[162], wire_check[4 * 162];
    uint32_t before = link_usbuart_tx_drop_count();
    for (unsigned f = 0u; f < 4u; f++) {
        fill_pattern(slot, sizeof(slot));
        slot[0] = (uint8_t)(0x20u + f); /* recognizable per-frame tag */
        TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK,
                              link_write_all(slot, sizeof(slot), ARLO_LINK_TX_TELEMETRY));
    }
    fill_pattern(slot, sizeof(slot));
    slot[0] = 0x02u; /* a control reply (HELLO_ACK-shaped tag) */
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK,
                          link_write_all(slot, sizeof(slot), ARLO_LINK_TX_CONTROL));
    TEST_ASSERT_EQUAL_UINT(before + 1u, link_usbuart_tx_drop_count());
    /* The oldest telemetry frame was evicted before any byte went out:
     * the wire carries frames 2, 3, 4 then the control reply, whole. */
    mock_usbuart_set_in_ready(1);
    mock_usbuart_set_auto_consume(1);
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(4u * 162u, mock_usbuart_tx_wire_len);
    memcpy(wire_check, mock_usbuart_tx_wire, sizeof(wire_check));
    for (unsigned f = 1u; f < 4u; f++) {
        TEST_ASSERT_EQUAL_UINT(0x20u + f, wire_check[(f - 1u) * 162u]);
    }
    TEST_ASSERT_EQUAL_UINT(0x02u, wire_check[3u * 162u]);
}

/* Ring full of CONTROL frames: nothing is evictable, so a new telemetry
 * frame is refused DROPPED (counted) and every queued control frame
 * survives — the adapter never evicts a control reply. */
static void test_write_all_full_of_control_refuses_telemetry(void) {
    uint8_t slot[162], wire_check[4 * 162];
    uint32_t before = link_usbuart_tx_drop_count();
    for (unsigned f = 0u; f < 4u; f++) {
        fill_pattern(slot, sizeof(slot));
        slot[0] = (uint8_t)(0x01u + f);
        TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK,
                              link_write_all(slot, sizeof(slot), ARLO_LINK_TX_CONTROL));
    }
    fill_pattern(slot, sizeof(slot));
    slot[0] = 0x20u; /* telemetry with nothing evictable: lost */
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_DROPPED,
                          link_write_all(slot, sizeof(slot), ARLO_LINK_TX_TELEMETRY));
    TEST_ASSERT_EQUAL_UINT(before + 1u, link_usbuart_tx_drop_count());
    mock_usbuart_set_in_ready(1);
    mock_usbuart_set_auto_consume(1);
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(4u * 162u, mock_usbuart_tx_wire_len);
    memcpy(wire_check, mock_usbuart_tx_wire, sizeof(wire_check));
    for (unsigned f = 0u; f < 4u; f++) {
        TEST_ASSERT_EQUAL_UINT(0x01u + f, wire_check[f * 162u]);
    }
}

/* Zero-length write is trivially accepted and sends nothing. */
static void test_write_all_zero_len_accepted_noop(void) {
    uint8_t d = 0u;
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(&d, 0, ARLO_LINK_TX_CONTROL));
    mock_usbuart_set_in_ready(1);
    mock_usbuart_clear_log();
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(0u, count_event(MOCK_USB_PUT_DATA));
}

/* --- link_flush (safety §3 C21 flush-then-reset primitive) ------------------- */

/* Host consuming (auto-consume): flush completes with a frozen clock —
 * completion, not the cap, ended it. */
static void test_flush_completes_on_consumption(void) {
    uint8_t tx[100], wire_check[100];
    fill_pattern(tx, sizeof(tx));
    mock_usbuart_set_in_ready(1);
    mock_usbuart_set_auto_consume(1);
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    mock_usbuart_clear_log();
    link_flush();
    static const int expected[] = {64, 36};
    assert_putdata_chunks(expected, 2);
    TEST_ASSERT_EQUAL_UINT(100u, mock_usbuart_tx_wire_len);
    memcpy(wire_check, mock_usbuart_tx_wire, 100);
    TEST_ASSERT_EQUAL_MEMORY(tx, wire_check, 100);
    TEST_ASSERT_EQUAL_UINT(0u, s_now); /* clock never advanced past start */
    /* Ring already empty: a second flush is a no-op. */
    mock_usbuart_clear_log();
    link_flush();
    TEST_ASSERT_EQUAL_UINT(0u, count_event(MOCK_USB_PUT_DATA));
}

/* Host never consumes: flush returns at the 50 ms cap (steppable clock,
 * no wall-clock sleep), nothing on the wire, and the cap break DISCARDS
 * the backlog (decision (c): lost, never re-queued) so the next flush is
 * fast instead of spinning the cap again. */
static void test_flush_returns_at_cap_when_host_gone(void) {
    uint8_t tx[100];
    fill_pattern(tx, sizeof(tx));
    uint32_t drops_before = link_usbuart_tx_drop_count();
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    s_step = 1u; /* 1 ms per time_ms() call: the cap is reachable */
    mock_usbuart_clear_log();
    link_flush(); /* must return: bounded by the 50 ms cap */
    TEST_ASSERT_EQUAL_UINT(0u, count_event(MOCK_USB_PUT_DATA));
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_tx_wire_len);
    TEST_ASSERT_TRUE(s_now >= 50u && s_now <= 60u); /* cap honored, not spun out */
    /* The cap discard is counted (gap G4: flush discards share the drop
     * counter with evictions and refusals). */
    TEST_ASSERT_EQUAL_UINT(drops_before + 1u, link_usbuart_tx_drop_count());
    /* Backlog dropped: a second flush (frozen clock, IN still not ready)
     * returns immediately, and when the host returns the stale bytes
     * never reach the wire. */
    s_step = 0u;
    link_flush();
    mock_usbuart_set_in_ready(1);
    mock_usbuart_set_auto_consume(1);
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_tx_wire_len);
}

/* Regression (bench LOOP_OVERRUN, bead arlobot-j8og): host stopped
 * polling IN (serial port closed, config kept) with an EMPTY ring —
 * CDCIsReady() stays low forever. Flush must return immediately without
 * waiting on it: the old loop spun the full 50 ms cap on every superloop
 * iteration, five >20 ms tick gaps later the safety monitor latched
 * loop_overrun. Frozen clock makes any spin hang the test instead. */
static void test_flush_idle_empty_ring_never_waits_on_cdc(void) {
    /* setUp: link UP, IN not ready; ring empty (nothing written). */
    mock_usbuart_clear_log();
    link_flush();
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_log_len); /* no CDC calls at all */
    TEST_ASSERT_EQUAL_UINT(0u, s_now);                /* frozen clock untouched */
}

/* Regression (bench LOOP_OVERRUN after reflash with 9384f25, bead
 * arlobot-j8og): the core refills the TX ring with telemetry every tick,
 * so one cap drop is not enough — the very next flush sees a non-empty
 * ring and (pre-fix) spun the full 50 ms cap again, re-stalling every
 * iteration → five >20 ms tick gaps → loop_overrun latched ~350 ms after
 * every port-close. With the sticky flag the refill is dropped FAST while
 * IN stays not-ready: the clock must not advance by the cap again. */
static void test_flush_refill_after_cap_drops_fast(void) {
    uint8_t tx[100];
    fill_pattern(tx, sizeof tx);
    s_step = 1u; /* 1 ms per time_ms() call: the cap is reachable */
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof tx, ARLO_LINK_TX_CONTROL));
    link_flush(); /* first stall: bounded by the cap */
    TEST_ASSERT_TRUE(s_now >= 50u);
    uint32_t after_first = s_now;
    uint32_t drops_before = link_usbuart_tx_drop_count();
    /* Telemetry refills the ring; the host is still gone (IN not ready). */
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof tx, ARLO_LINK_TX_CONTROL));
    mock_usbuart_clear_log();
    link_flush(); /* must NOT spin the cap again: sticky fast drop */
    TEST_ASSERT_EQUAL_UINT(0u, s_now - after_first); /* zero clock advance */
    TEST_ASSERT_EQUAL_UINT(0u, count_event(MOCK_USB_PUT_DATA));
    /* The fast-drop discard is counted too (gap G4). */
    TEST_ASSERT_EQUAL_UINT(drops_before + 1u, link_usbuart_tx_drop_count());
    /* The refill was dropped, not queued: when the host returns the
     * stale bytes never reach the wire (decision (c)). */
    s_step = 0u;
    mock_usbuart_set_in_ready(1);
    mock_usbuart_set_auto_consume(1);
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_tx_wire_len);
}

/* The sticky drop self-clears once the host resumes polling IN: a fresh
 * flush then delivers normally (bounded drain restored), so C21
 * flush-then-reset and all post-return traffic still work. */
static void test_flush_sticky_clears_when_host_returns(void) {
    uint8_t tx[100];
    fill_pattern(tx, sizeof tx);
    s_step = 1u;
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof tx, ARLO_LINK_TX_CONTROL));
    link_flush(); /* cap expiry: sticky stall */
    s_step = 0u;
    /* Host returns and polls IN: the next flush drains for real. */
    mock_usbuart_set_in_ready(1);
    mock_usbuart_set_auto_consume(1);
    mock_usbuart_clear_log();
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof tx, ARLO_LINK_TX_CONTROL));
    link_flush();
    static const int expected[] = {64, 36};
    assert_putdata_chunks(expected, 2);
    TEST_ASSERT_EQUAL_UINT(100u, mock_usbuart_tx_wire_len);
}

/* The cap must use wrap-safe two's-complement deltas: start the clock 4 ms
 * before the u32 wrap and prove the full 50 ms budget is used (a naive
 * now-vs-then comparison would exit early or spin). */
static void test_flush_cap_wrap_safe(void) {
    uint8_t tx[10];
    fill_pattern(tx, sizeof(tx));
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    s_now = 0xFFFFFFFCu;
    s_step = 1u;
    link_flush();
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_tx_wire_len);
    TEST_ASSERT_TRUE((uint32_t)(s_now - 0xFFFFFFFCu) >= 50u &&
                     (uint32_t)(s_now - 0xFFFFFFFCu) <= 60u);
}

/* ADR-0033 §4 (bead arlobot-thlj.10): PutData only COPIES the packet into
 * the endpoint; the ring reads empty while the final packet still waits
 * there, and CDCIsReady() stays low until the host IN-polls it. Flush must
 * keep waiting for that consume before returning — "ACK, then reboot" is
 * only honest when the ACK reached the host. Auto-consume OFF; the mock
 * re-arms IN-ready on the 3rd CDCIsReady() poll after PutData (host
 * consumes after a bounded delay). Frozen clock: flush may only return via
 * the consume event, never via the cap. */
static void test_flush_waits_for_final_packet_consumption(void) {
    uint8_t tx[10];
    fill_pattern(tx, sizeof(tx));
    mock_usbuart_set_in_ready(1);
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    mock_usbuart_consume_after_polls(3u);
    mock_usbuart_clear_log();
    link_flush();
    static const int expected[] = {10};
    assert_putdata_chunks(expected, 1);
    /* Bytes were handed to the endpoint... */
    TEST_ASSERT_EQUAL_UINT(10u, mock_usbuart_tx_wire_len);
    /* ...and the host took the final packet BEFORE flush returned:
     * IN-ready is back. The pre-fix flush returned at ring-empty with
     * IN-ready still low (packet stranded in the endpoint). */
    TEST_ASSERT_EQUAL_UINT(1u, USBUART_CDCIsReady());
    TEST_ASSERT_EQUAL_UINT(0u, s_now); /* completion, not the cap, ended it */
}

/* Same contract, bounded failure side: the host takes the queued final
 * packet NEVER. Flush must return inside the same 50 ms cap (never hang),
 * the handed-off bytes stay on the wire (the component cannot recall them),
 * and the sticky stall is set per the documented policy (decision (c):
 * host-gone bytes are lost). */
static void test_flush_endpoint_wait_expires_bounded(void) {
    uint8_t tx[10];
    fill_pattern(tx, sizeof(tx));
    mock_usbuart_set_in_ready(1);
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    s_step = 1u; /* 1 ms per time_ms() call: the cap is reachable */
    link_flush();
    TEST_ASSERT_EQUAL_UINT(10u, mock_usbuart_tx_wire_len); /* handed to endpoint */
    TEST_ASSERT_EQUAL_UINT(0u, USBUART_CDCIsReady());      /* host never took it */
    TEST_ASSERT_TRUE(s_now >= 50u && s_now <= 60u);        /* bounded, not spun out */
}

/* Sticky-stall interaction with the endpoint wait: after an endpoint-wait
 * cap expiry, the next flush with a fresh refill must fast-drop while IN
 * stays not-ready (no second cap spin — the loop_overrun rule), then, once
 * the host resumes, drain fully INCLUDING the endpoint wait. */
static void test_flush_endpoint_wait_expiry_sticky_then_recovers(void) {
    uint8_t tx[10];
    fill_pattern(tx, sizeof(tx));
    mock_usbuart_set_in_ready(1);
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    s_step = 1u;
    link_flush(); /* endpoint wait expires: sticky stall */
    TEST_ASSERT_TRUE(s_now >= 50u);
    uint32_t after_first = s_now;
    /* Core refills while the host still is not polling IN: fast drop — the
     * refill backlog is discarded per policy, so nothing of it survives. */
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    link_flush();
    TEST_ASSERT_EQUAL_UINT(0u, s_now - after_first); /* zero clock advance */
    /* Host returns and consumes the endpoint on the 2nd poll: a fresh
     * flush drains fully, endpoint wait included. */
    s_step = 0u;
    mock_usbuart_set_in_ready(1);
    mock_usbuart_consume_after_polls(2u);
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    link_flush();
    TEST_ASSERT_EQUAL_UINT(20u, mock_usbuart_tx_wire_len); /* 10 + 10 */
    TEST_ASSERT_EQUAL_UINT(1u, USBUART_CDCIsReady());      /* final packet consumed */
}

/* Link down: nothing in flight, flush returns immediately without touching
 * the CDC layer (frozen clock: a buggy loop would hang the test). */
static void test_flush_noop_when_down(void) {
    drive_down();
    mock_usbuart_clear_log();
    link_flush();
    TEST_ASSERT_EQUAL_UINT(0u, mock_usbuart_log_len);
}

/* --- mandated decision spot-checks -------------------------------------------- */

/* Exactly-multiple-of-64 payload: two full chunks and NO trailing ZLP. */
static void test_no_zlp_on_exact_multiple(void) {
    uint8_t tx[128];
    fill_pattern(tx, sizeof(tx));
    mock_usbuart_set_in_ready(1);
    mock_usbuart_set_auto_consume(1);
    TEST_ASSERT_EQUAL_INT(ARLO_LINK_TX_OK, link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL));
    mock_usbuart_clear_log();
    link_flush();
    static const int expected[] = {64, 64};
    assert_putdata_chunks(expected, 2);
}

/* GetChar is unsafe for multi-byte packets (§11.2, legacy usbif.c:147-157):
 * across a full lifecycle the adapter must never call it. */
static void test_getchar_never_called(void) {
    uint8_t rx[64], tx[150], buf[300];
    fill_pattern(rx, sizeof(rx));
    fill_pattern(tx, sizeof(tx));
    mock_usbuart_inject_out(rx, sizeof(rx));
    link_usbuart_service();
    mock_usbuart_set_in_ready(1);
    mock_usbuart_set_auto_consume(1);
    (void)link_write_all(tx, sizeof(tx), ARLO_LINK_TX_CONTROL);
    link_flush();
    link_read(buf, sizeof(buf));
    drive_down();
    mock_usbuart_config_edge(1);
    link_usbuart_service();
    TEST_ASSERT_EQUAL_UINT(0u, count_event(MOCK_USB_GET_CHAR));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_boot_issues_single_start);
    RUN_TEST(test_service_none_without_edge);
    RUN_TEST(test_edge_up_clears_rings_and_inits_cdc);
    RUN_TEST(test_edge_down_discards_tx_keeps_rx);
    RUN_TEST(test_cdc_init_once_per_configured_edge);
    RUN_TEST(test_cdc_init_result_not_gated);
    RUN_TEST(test_rx_pump_multi_packet_exact);
    RUN_TEST(test_rx_ring_full_drop_counts_and_drains);
    RUN_TEST(test_rx_getall_empty_race_no_spin);
    RUN_TEST(test_tx_pump_chunking);
    RUN_TEST(test_tx_pump_stalls_until_ready);
    RUN_TEST(test_write_all_rejects_when_down);
    RUN_TEST(test_write_all_oversize_dropped);
    RUN_TEST(test_write_all_control_evicts_oldest_telemetry);
    RUN_TEST(test_write_all_full_of_control_refuses_telemetry);
    RUN_TEST(test_write_all_zero_len_accepted_noop);
    RUN_TEST(test_flush_completes_on_consumption);
    RUN_TEST(test_flush_returns_at_cap_when_host_gone);
    RUN_TEST(test_flush_idle_empty_ring_never_waits_on_cdc);
    RUN_TEST(test_flush_refill_after_cap_drops_fast);
    RUN_TEST(test_flush_sticky_clears_when_host_returns);
    RUN_TEST(test_flush_cap_wrap_safe);
    RUN_TEST(test_flush_waits_for_final_packet_consumption);
    RUN_TEST(test_flush_endpoint_wait_expires_bounded);
    RUN_TEST(test_flush_endpoint_wait_expiry_sticky_then_recovers);
    RUN_TEST(test_flush_noop_when_down);
    RUN_TEST(test_no_zlp_on_exact_multiple);
    RUN_TEST(test_getchar_never_called);
    /* UNITY_END evaluates to the failure count — returning it is what makes
     * a failing suite exit nonzero (and ctest fail); a bare call would
     * always exit 0. */
    return UNITY_END();
}
