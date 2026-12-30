/* mock_usbuart.h — host-test control API for the mocked USBUART CDC layer
 * (bead arlobot-v1o.2.4.1; L2 layer, docs/design/psoc5-adapter-mapping.md
 * §11). The mocked APIs themselves are Creator-shaped declarations in the
 * sibling project.h; this header carries the test-facing instrumentation:
 *
 * - Ordered call log: Start, IsConfigurationChanged (with the returned
 *   clear-on-read flag), GetConfiguration, CDC_Init, GetAll (bytes handed
 *   to the adapter), PutData (chunk length + IN-ready state at call time),
 *   and GetChar append here in call order. High-frequency state polls
 *   (DataIsReady/CDCIsReady) are NOT logged so exact-sequence assertions
 *   stay readable; their state is observable through the other events.
 *   Log overflow is a test bug and trips an assert inside the mock.
 * - Test-settable link state: config edges (configured/unconfigured, with
 *   IsConfigurationChanged clear-on-read semantics) and IN-ready gating
 *   that simulates host consumption — PutData clears IN-ready unless
 *   auto-consume mode is on, mock_usbuart_consume_in() re-arms it, and
 *   mock_usbuart_consume_after_polls() arms a host that consumes the
 *   queued packet on the N-th subsequent CDCIsReady() poll.
 * - OUT-buffer injection: inject_out() queues one endpoint packet (≤ 64 B);
 *   DataIsReady reports queue nonempty and GetAll pops the head packet
 *   (the re-arm), so losslessness assertions are checkable: after a pump,
 *   the queue must be empty and the adapter's ring must hold every byte.
 * - Per-call error/stall injection: CDC_Init return value, and a
 *   ready-without-data race (DataIsReady true while GetAll returns 0).
 * - TX wire: every PutData byte accepted while IN-ready is appended to a
 *   flat wire buffer in order, so chunking and byte-exactness are asserted
 *   on the wire, not on internal state. PutData while IN-not-ready models
 *   the real drop (recorded in the log, nothing hits the wire).
 */
#ifndef MOCK_USBUART_H
#define MOCK_USBUART_H

#include <stdint.h>

/* Recorded event kinds — one per mocked USBUART entry point. */
enum {
    MOCK_USB_START = 1,      /* USBUART_Start(): value = device, aux = mode */
    MOCK_USB_CONFIG_CHANGED, /* IsConfigurationChanged(): value = flag returned */
    MOCK_USB_GET_CONFIG,     /* GetConfiguration(): value = config value */
    MOCK_USB_CDC_INIT,       /* CDC_Init(): value = return value */
    MOCK_USB_GET_ALL,        /* GetAll(): value = bytes returned (0 = race) */
    MOCK_USB_PUT_DATA,       /* PutData(): value = len, aux = IN-ready at call */
    MOCK_USB_GET_CHAR        /* GetChar(): the adapter must never call it */
};

#define MOCK_USB_LOG_MAX 512
#define MOCK_USB_TX_WIRE_MAX 4096
#define MOCK_USB_OUT_PACKETS 32u

typedef struct {
    int event; /* one of the MOCK_USB_* event kinds */
    int value; /* per-event payload (see the enum comments); -1 if none */
    int aux;   /* secondary payload; -1 if none */
} mock_usbuart_call_t;

/* Ordered call log: append-only since the last mock_usbuart_reset() or
 * mock_usbuart_clear_log(). */
extern mock_usbuart_call_t mock_usbuart_log[MOCK_USB_LOG_MAX];
extern unsigned mock_usbuart_log_len;

/* Every PutData byte accepted while IN-ready, in wire order. */
extern uint8_t mock_usbuart_tx_wire[MOCK_USB_TX_WIRE_MAX];
extern unsigned mock_usbuart_tx_wire_len;

/* Full reset: unconfigured link, empty queues/wire/log, injections off,
 * auto-consume off, CDC_Init success. */
void mock_usbuart_reset(void);

/* Clears only the call log (keeps link state and queues). */
void mock_usbuart_clear_log(void);

/* Simulates a host configuration change: sets the configured state and
 * arms the clear-on-read IsConfigurationChanged flag. */
void mock_usbuart_config_edge(int configured);

/* Directly gates USBUART_CDCIsReady() (IN-endpoint availability). */
void mock_usbuart_set_in_ready(int ready);

/* Auto-consume mode: when on, PutData leaves IN-ready set (host polls the
 * endpoint out immediately); when off (default), PutData clears IN-ready
 * until mock_usbuart_consume_in() is called. */
void mock_usbuart_set_auto_consume(int on);
void mock_usbuart_consume_in(void);

/* Delayed-consume mode: arms a host that takes the queued IN packet after a
 * bounded delay — the polls-th CDCIsReady() call (counted only while IN is
 * not ready, i.e. only after a PutData cleared it) reports the consumption
 * and re-arms IN-ready, disarming the mode. polls = 0 (default) disables
 * it. Models "endpoint packet delivered to the host after N polls". */
void mock_usbuart_consume_after_polls(unsigned polls);

/* Queue one OUT-endpoint packet (len ≤ 64) for DataIsReady/GetAll. */
void mock_usbuart_inject_out(const uint8_t *data, uint16_t len);

/* Packets still waiting on the OUT endpoint (0 after a complete pump =
 * the endpoint was re-armed; bytes "in the wire" are the adapter's loss). */
unsigned mock_usbuart_out_packets(void);

/* Race injection: DataIsReady reports ready while GetAll returns 0. */
void mock_usbuart_inject_getall_empty(int on);

/* CDC_Init return-value injection (default 1 = success). */
void mock_usbuart_set_cdc_init_result(uint8_t result);

#endif /* MOCK_USBUART_H */
