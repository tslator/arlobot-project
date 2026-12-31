/* project.h — host-test mock of the PSoC Creator-generated `project.h`,
 * limited to the APIs the PSoC adapters call: the motor adapter's PWM +
 * HB-25 enable pins (bead arlobot-v1o.2.1) and the encoder adapter's
 * Left/Right_QuadDec components + Encoder_Clock (bead arlobot-v1o.2.2;
 * L2 host-test layer: docs/design/psoc5-adapter-mapping.md §10/§12).
 * The implementations live in mock_psoc5.c and record the ordered call
 * sequence; this header only mirrors the real generated signatures
 * (uint16 compare, int32 counter, uint8 mask/pin value). Never include
 * this from firmware that targets the device.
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

/* Encoder_Clock (user clock feeding both QuadDec components). */
void Encoder_Clock_Start(void);

/* Left/Right_QuadDec (QuadDec_v3_0, 32-bit counter config) — the subset
 * encoder_hw.c uses. INVALID_IN mirrors the generated status-bit
 * position (bit 3, Left_QuadDec.h:143-147); the real header defines the
 * identical constant for both components. */
#define Left_QuadDec_INVALID_IN ((uint8)(0x01u << 0x03u))
#define Right_QuadDec_INVALID_IN ((uint8)(0x01u << 0x03u))

void Left_QuadDec_Start(void);
int32 Left_QuadDec_GetCounter(void);
void Left_QuadDec_SetCounter(int32 value);
void Left_QuadDec_SetInterruptMask(uint8 mask);

void Right_QuadDec_Start(void);
int32 Right_QuadDec_GetCounter(void);
void Right_QuadDec_SetCounter(int32 value);
void Right_QuadDec_SetInterruptMask(uint8 mask);

/* System WDT + voltage detector + reset status — the subset fault_wdt.c
 * calls (bead arlobot-j8og). Implementations live in mock_psoc5.c and
 * record/inject state (L2 layer). CY_NOINIT is empty on the host (no
 * warm-reset semantics to model). Values mirror CyLib.h. */
#define CY_NOINIT

#define CYWDT_128_TICKS (0x2u)
#define CYWDT_LPMODE_NOCHANGE (0x00u)
void CyWdtStart(uint8 ticks, uint8 lpMode);
void CyWdtClear(void);
void CyILO_Start1K(void);

#define CY_VD_LVID (0x01u)
void CyVdLvDigitEnable(uint8 reset, uint8 threshold);
uint8 CyVdStickyStatus(uint8 mask);

extern uint8 CyResetStatus;
#define CY_RESET_LVID (0x01u)
#define CY_RESET_LVIA (0x02u)
#define CY_RESET_HVIA (0x04u)
#define CY_RESET_WD (0x08u)
#define CY_RESET_SW (0x20u)
#define CY_RESET_GPIO0 (0x40u)
#define CY_RESET_GPIO1 (0x80u)

/* Software reset (CyLib.h). The real call never returns; the mock
 * records the call (and fires the event hook, so a test can escape the
 * caller's post-reset spin with siglongjmp). */
void CySoftwareReset(void);

/* Global interrupt mask (real: a macro over __disable_irq/__enable_irq
 * in cyfm3.h, used WITHOUT parens — `CyGlobalIntDisable;`). Modeled as a
 * macro over a recording function so the mock can log its position in
 * the call order (dbc_psoc5.c, bead arlobot-5ud7.2); the mock has no
 * interrupts to mask. */
void mock_psoc_global_int_disable(void);
#define CyGlobalIntDisable mock_psoc_global_int_disable()

/* Exception-vector plumbing fault_wdt.c uses (real definitions in
 * cytypes.h / Cm3Start.c): CY_ISR is a plain function on PSoC 5LP, and
 * the RAM vector table the NVIC points at before main(). */
#define CY_ISR(FuncName) void FuncName(void)
typedef void (*cyisraddress)(void);
extern cyisraddress CyRamVectors[];

#endif /* MOCK_PSOC5_PROJECT_H */
