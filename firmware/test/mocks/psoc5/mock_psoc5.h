/* mock_psoc5.h — recording mock of the Creator-generated APIs the PSoC
 * adapters call (currently the motor adapter's PWM + HB-25 enable pins;
 * bead arlobot-v1o.2.1). The mock records every call in order so tests
 * assert on sequence and values, never on timing (L2 layer,
 * docs/design/psoc5-adapter-mapping.md §12.6). Overflow of the log is a
 * test bug and trips an assertion inside the mock.
 */
#ifndef MOCK_PSOC5_H
#define MOCK_PSOC5_H

/* Recorded event kinds — one per mocked generated API. */
enum {
    MOCK_PSOC_LEFT_PWM_START = 1,
    MOCK_PSOC_LEFT_PWM_WRITE_COMPARE,
    MOCK_PSOC_RIGHT_PWM_START,
    MOCK_PSOC_RIGHT_PWM_WRITE_COMPARE,
    MOCK_PSOC_LEFT_ENABLE_PIN_WRITE,
    MOCK_PSOC_RIGHT_ENABLE_PIN_WRITE
};

#define MOCK_PSOC_LOG_MAX 64

typedef struct {
    int event; /* one of the MOCK_PSOC_* event kinds */
    int value; /* written value, or -1 for valueless calls (Start) */
} mock_psoc_call_t;

/* Ordered call log: append-only since the last mock_psoc_reset(). */
extern mock_psoc_call_t mock_psoc_log[MOCK_PSOC_LOG_MAX];
extern unsigned mock_psoc_log_len;

/* Last-written state of each mocked output (initial value 0xFFFF =
 * never written after reset; pin states use 0/1). */
extern int mock_psoc_left_compare;
extern int mock_psoc_right_compare;
extern int mock_psoc_left_enable_pin;
extern int mock_psoc_right_enable_pin;

/* Clears the log and resets all recorded state. */
void mock_psoc_reset(void);

#endif /* MOCK_PSOC5_H */
