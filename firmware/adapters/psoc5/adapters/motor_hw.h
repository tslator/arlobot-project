/* motor_hw.h — PSoC 5LP motor adapter entry point (bead arlobot-v1o.2.1).
 *
 * The adapter binds the frozen ports/motor.h seam (motor_set_pwm /
 * motor_set_relay) to the Creator-generated Left/Right_HB25_PWM TCPWM
 * components and the HB-25 enable pins; the port calls are declared in
 * ports/motor.h and defined in motor_hw.c. This header only carries the
 * boot-table entry so psoc_main.c (the composition root) can sequence it
 * without pulling in the generated PWM/pin APIs itself.
 */
#ifndef ARLO_PSOC5_MOTOR_HW_H
#define ARLO_PSOC5_MOTOR_HW_H

/* Safe-state init for both wheels (safety §3 boot table, position: after
 * clock/pin init with the relay verified strong-low, before the encoder
 * adapters, the 1 kHz tick, and WDT enable). Per wheel:
 * *_HB25_PWM_Start() then an explicit *_HB25_PWM_WriteCompare(
 * MOTOR_PWM_CENTER_US) so the PWM runs at the no-motion center before the
 * relay can ever close. Relay pins are left untouched here — they stay at
 * their strong-low POR state; closing the relay is core modectl policy via
 * motor_set_relay(). Call exactly once, from the boot table only. */
void motor_hw_boot(void);

#endif /* ARLO_PSOC5_MOTOR_HW_H */
