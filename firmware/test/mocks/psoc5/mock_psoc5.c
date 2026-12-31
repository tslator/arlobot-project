/* mock_psoc5.c — recording implementations of the mocked Creator APIs
 * declared in project.h (mock). Each call appends to the ordered log and
 * updates the last-written state; see mock_psoc5.h for the contract.
 */
#include <assert.h>
#include <stddef.h>

#include "mock_psoc5.h"
#include "project.h"

mock_psoc_call_t mock_psoc_log[MOCK_PSOC_LOG_MAX];
unsigned mock_psoc_log_len = 0u;

int mock_psoc_left_compare = 0xFFFF;
int mock_psoc_right_compare = 0xFFFF;
int mock_psoc_left_enable_pin = 0xFFFF;
int mock_psoc_right_enable_pin = 0xFFFF;
int mock_psoc_left_counter = 0;
int mock_psoc_right_counter = 0;
int mock_psoc_left_int_mask = 0xFFFF;
int mock_psoc_right_int_mask = 0xFFFF;

unsigned mock_psoc_wdt_start_count = 0u;
unsigned mock_psoc_wdt_clear_count = 0u;
unsigned mock_psoc_ilo_start_count = 0u;
unsigned mock_psoc_software_reset_count = 0u;
uint8 mock_psoc_vd_reset_arg = 0xFF;
uint8 mock_psoc_vd_threshold_arg = 0xFF;
uint8 mock_psoc_vd_sticky_pending = 0u;

/* Backs the extern CyRamVectors[] that fault_wdt.c installs the
 * HardFault/NMI handler into (real one: generated Cm3Start.c). */
cyisraddress CyRamVectors[16];

/* Optional abort-at-event hook; see mock_psoc5.h. */
void (*mock_psoc_event_hook)(int event) = NULL;

/* RESC latch the Creator startup code would have written before main(). */
uint8 CyResetStatus = 0u;

static void record(int event, int value) {
    assert(mock_psoc_log_len < MOCK_PSOC_LOG_MAX && "mock log overflow");
    mock_psoc_log[mock_psoc_log_len].event = event;
    mock_psoc_log[mock_psoc_log_len].value = value;
    mock_psoc_log_len++;
    if (mock_psoc_event_hook != NULL) {
        mock_psoc_event_hook(event);
    }
}

void mock_psoc_record_event(int event, int value) {
    record(event, value);
}

void mock_psoc_reset(void) {
    mock_psoc_log_len = 0u;
    mock_psoc_left_compare = 0xFFFF;
    mock_psoc_right_compare = 0xFFFF;
    mock_psoc_left_enable_pin = 0xFFFF;
    mock_psoc_right_enable_pin = 0xFFFF;
    mock_psoc_left_counter = 0;
    mock_psoc_right_counter = 0;
    mock_psoc_left_int_mask = 0xFFFF;
    mock_psoc_right_int_mask = 0xFFFF;
    mock_psoc_wdt_start_count = 0u;
    mock_psoc_wdt_clear_count = 0u;
    mock_psoc_ilo_start_count = 0u;
    mock_psoc_software_reset_count = 0u;
    mock_psoc_vd_reset_arg = 0xFF;
    mock_psoc_vd_threshold_arg = 0xFF;
    mock_psoc_vd_sticky_pending = 0u;
    CyResetStatus = 0u;
    mock_psoc_event_hook = NULL;
    for (unsigned i = 0; i < 16u; i++) {
        CyRamVectors[i] = (cyisraddress)0;
    }
}

void Left_HB25_PWM_Start(void) {
    record(MOCK_PSOC_LEFT_PWM_START, -1);
}

void Left_HB25_PWM_Stop(void) { /* present for signature parity; unused */ }

void Left_HB25_PWM_WriteCompare(uint16 compare) {
    mock_psoc_left_compare = (int)compare;
    record(MOCK_PSOC_LEFT_PWM_WRITE_COMPARE, (int)compare);
}

uint16 Left_HB25_PWM_ReadCounter(void) {
    return 0u;
}

void Right_HB25_PWM_Start(void) {
    record(MOCK_PSOC_RIGHT_PWM_START, -1);
}

void Right_HB25_PWM_Stop(void) { /* present for signature parity; unused */ }

void Right_HB25_PWM_WriteCompare(uint16 compare) {
    mock_psoc_right_compare = (int)compare;
    record(MOCK_PSOC_RIGHT_PWM_WRITE_COMPARE, (int)compare);
}

uint16 Right_HB25_PWM_ReadCounter(void) {
    return 0u;
}

void Left_HB25_Enable_Pin_Write(uint8 value) {
    mock_psoc_left_enable_pin = (int)value;
    record(MOCK_PSOC_LEFT_ENABLE_PIN_WRITE, (int)value);
}

void Right_HB25_Enable_Pin_Write(uint8 value) {
    mock_psoc_right_enable_pin = (int)value;
    record(MOCK_PSOC_RIGHT_ENABLE_PIN_WRITE, (int)value);
}

void Encoder_Clock_Start(void) {
    record(MOCK_PSOC_ENCODER_CLOCK_START, -1);
}

void Left_QuadDec_Start(void) {
    mock_psoc_left_counter = 0; /* Start() resets to the logical center */
    record(MOCK_PSOC_LEFT_QUADDEC_START, -1);
}

int32 Left_QuadDec_GetCounter(void) {
    return (int32)mock_psoc_left_counter;
}

void Left_QuadDec_SetCounter(int32 value) {
    mock_psoc_left_counter = (int)value;
    record(MOCK_PSOC_LEFT_QUADDEC_SET_COUNTER, (int)value);
}

void Left_QuadDec_SetInterruptMask(uint8 mask) {
    mock_psoc_left_int_mask = (int)mask;
    record(MOCK_PSOC_LEFT_QUADDEC_SET_INT_MASK, (int)mask);
}

void Right_QuadDec_Start(void) {
    mock_psoc_right_counter = 0; /* Start() resets to the logical center */
    record(MOCK_PSOC_RIGHT_QUADDEC_START, -1);
}

int32 Right_QuadDec_GetCounter(void) {
    return (int32)mock_psoc_right_counter;
}

void Right_QuadDec_SetCounter(int32 value) {
    mock_psoc_right_counter = (int)value;
    record(MOCK_PSOC_RIGHT_QUADDEC_SET_COUNTER, (int)value);
}

void Right_QuadDec_SetInterruptMask(uint8 mask) {
    mock_psoc_right_int_mask = (int)mask;
    record(MOCK_PSOC_RIGHT_QUADDEC_SET_INT_MASK, (int)mask);
}

/* System APIs fault_wdt.c calls (bead arlobot-b8eo). Counts only — the
 * mock has no timing to model; CyVdStickyStatus returns-and-clears the
 * injectable pending byte, mirroring the real read-and-clear latch. */
void CyWdtStart(uint8 ticks, uint8 lpMode) {
    (void)ticks;
    (void)lpMode;
    mock_psoc_wdt_start_count++;
}

void CyWdtClear(void) {
    mock_psoc_wdt_clear_count++;
}

void CyILO_Start1K(void) {
    mock_psoc_ilo_start_count++;
}

/* Software reset (fault_wdt_reboot): records the call — and through it
 * fires the event hook, so a test escapes the caller's never-returning
 * spin with siglongjmp at the exact reset boundary. */
void CySoftwareReset(void) {
    mock_psoc_software_reset_count++;
    record(MOCK_PSOC_SOFTWARE_RESET, -1);
}

void CyVdLvDigitEnable(uint8 reset, uint8 threshold) {
    mock_psoc_vd_reset_arg = reset;
    mock_psoc_vd_threshold_arg = threshold;
    mock_psoc_vd_sticky_pending = 0u; /* enabling clears a stale latch */
}

uint8 CyVdStickyStatus(uint8 mask) {
    const uint8 hit = (uint8)(mock_psoc_vd_sticky_pending & mask);
    mock_psoc_vd_sticky_pending = (uint8)(mock_psoc_vd_sticky_pending & (uint8)~mask);
    return hit;
}

/* Global interrupt mask (dbc_psoc5.c, bead arlobot-5ud7.2): logged only
 * — the host process keeps its interrupts. Reached through the
 * CyGlobalIntDisable macro (real Creator models it the same way). */
void mock_psoc_global_int_disable(void) {
    record(MOCK_PSOC_GLOBAL_INT_DISABLE, -1);
}
