/* mock_usbuart.c — recording implementations of the mocked USBUART CDC
 * APIs declared in the mock project.h. Semantics (config edges, IN-ready
 * gating, OUT queue, injections) are documented in mock_usbuart.h.
 */
#include <assert.h>
#include <string.h>

#include "mock_usbuart.h"
#include "project.h"

mock_usbuart_call_t mock_usbuart_log[MOCK_USB_LOG_MAX];
unsigned mock_usbuart_log_len = 0u;

uint8_t mock_usbuart_tx_wire[MOCK_USB_TX_WIRE_MAX];
unsigned mock_usbuart_tx_wire_len = 0u;

/* Mock link state (all reset by mock_usbuart_reset). */
static int s_configured;               /* GetConfiguration() != 0 */
static int s_config_changed;           /* armed by config_edge, cleared on read */
static int s_in_ready;                 /* CDCIsReady() backing store */
static int s_auto_consume;             /* PutData leaves IN-ready */
static unsigned s_consume_after_polls; /* delayed-consume countdown, 0 = off */
static uint8_t s_cdc_init_result = 1u;
static int s_getall_empty; /* ready-without-data race injection */

/* OUT endpoint queue: fixed slots of packets, FIFO. */
typedef struct {
    uint8_t data[64];
    uint16_t len;
} out_packet_t;
static out_packet_t s_out_queue[MOCK_USB_OUT_PACKETS];
static unsigned s_out_head;
static unsigned s_out_tail;

static void record(int event, int value, int aux) {
    assert(mock_usbuart_log_len < MOCK_USB_LOG_MAX && "mock log overflow");
    mock_usbuart_log[mock_usbuart_log_len].event = event;
    mock_usbuart_log[mock_usbuart_log_len].value = value;
    mock_usbuart_log[mock_usbuart_log_len].aux = aux;
    mock_usbuart_log_len++;
}

void mock_usbuart_reset(void) {
    mock_usbuart_log_len = 0u;
    mock_usbuart_tx_wire_len = 0u;
    s_configured = 0;
    s_config_changed = 0;
    s_in_ready = 0;
    s_auto_consume = 0;
    s_consume_after_polls = 0u;
    s_cdc_init_result = 1u;
    s_getall_empty = 0;
    s_out_head = 0u;
    s_out_tail = 0u;
}

void mock_usbuart_clear_log(void) {
    mock_usbuart_log_len = 0u;
}

void mock_usbuart_config_edge(int configured) {
    s_configured = configured ? 1 : 0;
    s_config_changed = 1;
}

void mock_usbuart_set_in_ready(int ready) {
    s_in_ready = ready ? 1 : 0;
}

void mock_usbuart_set_auto_consume(int on) {
    s_auto_consume = on ? 1 : 0;
}

void mock_usbuart_consume_in(void) {
    s_in_ready = 1;
}

void mock_usbuart_consume_after_polls(unsigned polls) {
    s_consume_after_polls = polls;
}

void mock_usbuart_inject_out(const uint8_t *data, uint16_t len) {
    assert(len > 0u && len <= 64u && "OUT packet must be 1..64 bytes");
    assert((s_out_tail - s_out_head) < MOCK_USB_OUT_PACKETS && "mock OUT queue overflow");
    memcpy(s_out_queue[s_out_tail % MOCK_USB_OUT_PACKETS].data, data, len);
    s_out_queue[s_out_tail % MOCK_USB_OUT_PACKETS].len = len;
    s_out_tail++;
}

unsigned mock_usbuart_out_packets(void) {
    return s_out_tail - s_out_head;
}

void mock_usbuart_inject_getall_empty(int on) {
    s_getall_empty = on ? 1 : 0;
}

void mock_usbuart_set_cdc_init_result(uint8_t result) {
    s_cdc_init_result = result;
}

/* --- mocked USBUART surface -------------------------------------------------- */

void USBUART_Start(uint8 device, uint8 mode) {
    record(MOCK_USB_START, (int)device, (int)mode);
}

uint8 USBUART_GetConfiguration(void) {
    record(MOCK_USB_GET_CONFIG, s_configured, -1);
    return (uint8)s_configured;
}

uint8 USBUART_IsConfigurationChanged(void) {
    /* Clear-on-read, exactly like the generated component (§11.2). */
    uint8 changed = (uint8)s_config_changed;
    s_config_changed = 0;
    record(MOCK_USB_CONFIG_CHANGED, (int)changed, -1);
    return changed;
}

uint8 USBUART_CDC_Init(void) {
    /* A fresh configuration starts with an empty IN endpoint: ready. */
    s_in_ready = 1;
    record(MOCK_USB_CDC_INIT, (int)s_cdc_init_result, -1);
    return s_cdc_init_result;
}

uint8 USBUART_DataIsReady(void) {
    if (s_getall_empty) {
        return 1u; /* race injection: ready but GetAll yields 0 */
    }
    return (s_out_tail != s_out_head) ? 1u : 0u;
}

uint16 USBUART_GetAll(uint8 *pData) {
    if (s_getall_empty) {
        record(MOCK_USB_GET_ALL, 0, -1);
        return 0u;
    }
    if (s_out_tail == s_out_head) {
        record(MOCK_USB_GET_ALL, 0, -1);
        return 0u;
    }
    out_packet_t *pkt = &s_out_queue[s_out_head % MOCK_USB_OUT_PACKETS];
    memcpy(pData, pkt->data, pkt->len);
    uint16 n = pkt->len;
    s_out_head++; /* the read re-arms the OUT endpoint */
    record(MOCK_USB_GET_ALL, (int)n, -1);
    return n;
}

uint8 USBUART_CDCIsReady(void) {
    /* Delayed-consume mode: while a packet is queued (IN not ready), each
     * poll counts down one host IN-poll; the N-th poll reports the packet
     * consumed (IN re-armed) and disarms the mode. */
    if (!s_in_ready && s_consume_after_polls > 0u) {
        s_consume_after_polls--;
        if (s_consume_after_polls == 0u) {
            s_in_ready = 1;
        }
    }
    return (uint8)s_in_ready;
}

void USBUART_PutData(const uint8 *pData, uint16 length) {
    int ready_at_call = s_in_ready;
    record(MOCK_USB_PUT_DATA, (int)length, ready_at_call);
    if (!ready_at_call) {
        return; /* real hardware drops data written while not ready */
    }
    assert(mock_usbuart_tx_wire_len + length <= MOCK_USB_TX_WIRE_MAX && "mock TX wire overflow");
    memcpy(&mock_usbuart_tx_wire[mock_usbuart_tx_wire_len], pData, length);
    mock_usbuart_tx_wire_len += length;
    if (!s_auto_consume) {
        s_in_ready = 0; /* IN endpoint holds the packet until the host takes it */
    }
}

uint8 USBUART_GetChar(void) {
    /* Present so the suite can prove the adapter never calls it (§11.2:
     * unsafe when more than one byte arrived). */
    record(MOCK_USB_GET_CHAR, -1, -1);
    return 0u;
}
