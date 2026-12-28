/* ports/motor.h — motor actuation port interface (repo-plan §3.1: "PWM µs set
 * + relay enable"; mcu-firmware §4.1: "PWM µs set (1500 µs center) + relay
 * enable").
 *
 * Header-only port (ports/nvm.h precedent). The port actuates; it carries no
 * policy. All motor policy is core-owned — mode FSM, settle hold, clamping,
 * estop — and lives in core/modectl.c (protocol §5.2, safety §3); modectl is
 * the sole writer of these outputs in normal operation (mcu-firmware §3).
 * Adapters bind this seam per target:
 *   - Linux sim: first-order-lag plant + quantized encoders (adapters/sim/
 *     plant.c)
 *   - PSoC 5LP: TCPWM PWM + relay GPIO (adapters/psoc5/adapters/motor_hw.c,
 *     F2)
 *
 * Boot/init policy is frozen by safety §3 and is adapter boot-sequence
 * behavior, not this API: on any reset the relay pin is strong-low (relay
 * open, motors unpowered) and PWM compare is programmed to the 1500 µs
 * center *before* the PWM block starts. These calls only change state after
 * that safe init has completed.
 */
#ifndef ARLO_PORTS_MOTOR_H
#define ARLO_PORTS_MOTOR_H

#include <stdbool.h>
#include <stdint.h>

/* PWM center pulse width in µs (protocol §5.2, safety §3): the neutral
 * output that commands no motion. */
#define MOTOR_PWM_CENTER_US 1500

/* Commanded pulse-width band in µs: center ± 500 µs — the ingest clamp
 * of protocol §5.2 v0.7 expressed as absolute widths. The PSoC adapter
 * saturates defensively to this band (motor_hw.c) and the host tests
 * assert against these same constants, so clamp behavior and band edges
 * cannot drift between adapter and tests. */
#define MOTOR_PWM_MIN_US 1000
#define MOTOR_PWM_MAX_US 2000

/* Wheel selector: left/right as seen from above the robot (same convention
 * as the protocol §4.1 encoder/odom frame). */
typedef enum {
    MOTOR_LEFT = 0,
    MOTOR_RIGHT = 1
} motor_t;

/* Set wheel `wheel`'s commanded servo-style pulse width to pwm_us (center
 * MOTOR_PWM_CENTER_US = 1500 µs; protocol §5.2). The value arrives already
 * validated by the core: RAW offsets are clamped to the ±500 µs band at
 * ingest (protocol §5.2 v0.7) and PID output saturates within its band, so
 * an out-of-band value here is a core defect — an adapter may saturate
 * defensively but must never reinterpret the command. The update must be
 * glitch-free: the adapter writes the PWM compare register so the running
 * pulse period is never truncated or stretched mid-cycle. Nonblocking.
 * The core additionally guarantees no off-center value is ever sent before
 * the 500 ms settle hold after relay energization (safety §3). */
void motor_set_pwm(motor_t wheel, int16_t pwm_us);

/* Drive the motor power relay: true closes (energizes, motors powered),
 * false opens (unpowered). Nonblocking (GPIO write). Policy is core-owned:
 * the relay closes only on PID/RAW mode entry — never during init — and only
 * while not estop_latched, nvm_error, or latched fw_fault, and it opens on
 * ESTOP, forced IDLE, and every reset path (safety §3 boot table, §5).
 * Hardware default on POR/any reset is open (safety §3): the sim models this
 * in its boot-state table (safety §2 sim twin). */
void motor_set_relay(bool enable);

#endif /* ARLO_PORTS_MOTOR_H */
