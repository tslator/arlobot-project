/* project.h — host-test mock of the PSoC Creator-generated `project.h`,
 * limited to the APIs the motor adapter (adapters/psoc5/adapters/
 * motor_hw.c) calls (bead arlobot-v1o.2.1, L2 host-test layer:
 * docs/design/psoc5-adapter-mapping.md §12). The implementations live in
 * mock_psoc5.c and record the ordered call sequence; this header only
 * mirrors the real generated signatures (uint16 compare, uint8 pin
 * value). Never include this from firmware that targets the device.
 */
#ifndef MOCK_PSOC5_PROJECT_H
#define MOCK_PSOC5_PROJECT_H

#include <stdbool.h>
#include <stdint.h>

/* PSoC Creator system types (real project.h gets these from cytypes.h). */
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef int16_t int16;
typedef int32_t int32;

/* Left/Right_HB25_PWM (PWM_v3_30) — the subset motor_hw.c uses. */
void Left_HB25_PWM_Start(void);
void Left_HB25_PWM_Stop(void);
void Left_HB25_PWM_WriteCompare(uint16 compare);
uint16 Left_HB25_PWM_ReadCounter(void);

void Right_HB25_PWM_Start(void);
void Right_HB25_PWM_Stop(void);
void Right_HB25_PWM_WriteCompare(uint16 compare);
uint16 Right_HB25_PWM_ReadCounter(void);

/* HB-25 enable pins (GPIO output). */
void Left_HB25_Enable_Pin_Write(uint8 value);
void Right_HB25_Enable_Pin_Write(uint8 value);

#endif /* MOCK_PSOC5_PROJECT_H */
