/* mock_psoc5.h — recording mock of the Creator-generated APIs the PSoC
 * adapters call (motor adapter's PWM + HB-25 enable pins, bead
 * arlobot-v1o.2.1; encoder adapter's QuadDec components + sample clock,
 * bead arlobot-v1o.2.2). The mock records every call in order so tests
 * assert on sequence and values, never on timing (L2 layer,
 * docs/design/psoc5-adapter-mapping.md §10/§12.6). Overflow of the log
 * is a test bug and trips an assertion inside the mock.
 */
#ifndef MOCK_PSOC5_H
#define MOCK_PSOC5_H

#include "project.h" /* mock Creator header: uint8, cyisraddress */

/* Recorded event kinds — one per mocked generated API. */
enum {
    MOCK_PSOC_LEFT_PWM_START = 1,
    MOCK_PSOC_LEFT_PWM_WRITE_COMPARE,
    MOCK_PSOC_RIGHT_PWM_START,
    MOCK_PSOC_RIGHT_PWM_WRITE_COMPARE,
    MOCK_PSOC_LEFT_ENABLE_PIN_WRITE,
    MOCK_PSOC_RIGHT_ENABLE_PIN_WRITE,
    MOCK_PSOC_ENCODER_CLOCK_START,
    MOCK_PSOC_LEFT_QUADDEC_START,
    MOCK_PSOC_LEFT_QUADDEC_SET_COUNTER,
    MOCK_PSOC_LEFT_QUADDEC_SET_INT_MASK,
    MOCK_PSOC_RIGHT_QUADDEC_START,
    MOCK_PSOC_RIGHT_QUADDEC_SET_COUNTER,
    MOCK_PSOC_RIGHT_QUADDEC_SET_INT_MASK,
    /* fault_wdt/dbc_psoc5 surface (bead arlobot-5ud7.2): the global
     * interrupt mask call, and a synthetic event the DbC host test logs
     * around its wrapped fault_marker_set so the marker write lands in
     * the same ordered log as the pin writes. */
    MOCK_PSOC_GLOBAL_INT_DISABLE,
    MOCK_PSOC_MARKER_SET,
    MOCK_PSOC_SOFTWARE_RESET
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

/* Counter values the mocked *_GetCounter() returns (tests write these
 * to inject hardware state; the mocked *_SetCounter() writes through
 * here too). Reset value 0 = the post-Start logical center. */
extern int mock_psoc_left_counter;
extern int mock_psoc_right_counter;

/* Last interrupt mask written via *_SetInterruptMask (0xFFFF = never
 * written after reset). */
extern int mock_psoc_left_int_mask;
extern int mock_psoc_right_int_mask;

/* Optional test hook (bead arlobot-5ud7.2): when non-NULL, called at the
 * end of every record() with the just-logged event kind. Tests use it to
 * abort a call sequence at an exact event boundary (e.g. siglongjmp
 * right after the relay pin writes) to prove what has and has not been
 * done at that point. Reset to NULL by mock_psoc_reset(). */
extern void (*mock_psoc_event_hook)(int event);

/* Append an event to the ordered log from test code (same overflow guard
 * as internal recording) — used when a test wraps a real function and
 * wants the wrapped call visible in the log. */
void mock_psoc_record_event(int event, int value);

/* System-API state for fault_wdt.c (bead arlobot-b8eo): WDT start/clear
 * counts, the DLVI enable args (0xFF = never called), the injectable
 * sticky-status value CyVdStickyStatus returns-and-clears, and the RESC
 * latch to inject before a decode. The RAM vector table is exposed as
 * the real symbol name (extern cyisraddress CyRamVectors[]) — tests
 * assert on the slots fault_wdt_boot() installs. */
extern unsigned mock_psoc_wdt_start_count;
extern unsigned mock_psoc_wdt_clear_count;
extern unsigned mock_psoc_ilo_start_count;
extern unsigned mock_psoc_software_reset_count;
extern uint8 mock_psoc_vd_reset_arg;
extern uint8 mock_psoc_vd_threshold_arg;
extern uint8 mock_psoc_vd_sticky_pending;

/* Clears the log and resets all recorded state. */
void mock_psoc_reset(void);

#endif /* MOCK_PSOC5_H */
