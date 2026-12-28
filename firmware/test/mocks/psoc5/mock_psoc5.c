/* mock_psoc5.c — recording implementations of the mocked Creator APIs
 * declared in project.h (mock). Each call appends to the ordered log and
 * updates the last-written state; see mock_psoc5.h for the contract.
 */
#include <assert.h>

#include "mock_psoc5.h"
#include "project.h"

mock_psoc_call_t mock_psoc_log[MOCK_PSOC_LOG_MAX];
unsigned mock_psoc_log_len = 0u;

int mock_psoc_left_compare = 0xFFFF;
int mock_psoc_right_compare = 0xFFFF;
int mock_psoc_left_enable_pin = 0xFFFF;
int mock_psoc_right_enable_pin = 0xFFFF;

static void record(int event, int value) {
    assert(mock_psoc_log_len < MOCK_PSOC_LOG_MAX && "mock log overflow");
    mock_psoc_log[mock_psoc_log_len].event = event;
    mock_psoc_log[mock_psoc_log_len].value = value;
    mock_psoc_log_len++;
}

void mock_psoc_reset(void) {
    mock_psoc_log_len = 0u;
    mock_psoc_left_compare = 0xFFFF;
    mock_psoc_right_compare = 0xFFFF;
    mock_psoc_left_enable_pin = 0xFFFF;
    mock_psoc_right_enable_pin = 0xFFFF;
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
