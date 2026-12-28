/* motor_hw.c — PSoC 5LP motor adapter: binds ports/motor.h to the
 * Creator-generated Left/Right_HB25_PWM TCPWM components (PWM_v3_30, UDB,
 * 16-bit, One Output, CMP Type 1 = Less or Equal) and the HB-25 enable
 * pins (bead arlobot-v1o.2.1; verified hardware facts, glitch policy, and
 * datasheet evidence in docs/design/psoc5-adapter-mapping.md §12).
 *
 * Clock mapping: PWM_Clock = 1 MHz and Period = 20000, so one TCPWM tick
 * is exactly 1 µs — the port's µs value maps 1:1 to
 * *_HB25_PWM_WriteCompare(uint16). No scaling happens anywhere in this
 * file.
 *
 * Quantization (datasheet 001-97110 Rev. D p.31): the actual period is
 * period + 1 counts = 20001 µs, and with CMP Type "Less or Equal" the
 * output pulse is compare + 1 µs (1501 µs at compare 1500). These are
 * constant 1-count offsets present on every pulse, and the HB-25 learns
 * its endpoint pulse widths at power-up — so do NOT compensate them in
 * software; the endpoints it learns already include the offset.
 *
 * HB-25 bring-up note (legacy motor.c:152-157 rationale): the HB-25 runs
 * its own endpoint-learning routine at power-up and ignores the PWM input
 * until that finishes. The boot order below — PWM already running at the
 * 1500 µs center before the relay can ever close — is exactly what that
 * hardware wants: the driver sees a stable centered signal while it
 * learns, and the first width it can act on is a commanded one.
 */
#include "project.h"

#include "motor.h"
#include "motor_hw.h"

/* SAFETY-CRITICAL: Stop() is a hardware no-op in this configuration —
 * estop is relay-only. Enable Mode = Hardware Only with the TCPWM enable
 * input tied to Constant 1, and UseControl == 0 in the generated code, so
 * the software enable bit does not exist: *_HB25_PWM_Stop() (and
 * *_HB25_PWM_Enable()) compile to no-ops on the output path and CANNOT
 * gate the PWM (datasheet p.16-17: under Hardware Only enable, Start and
 * Stop "have no effect on the PWM"). The ONLY way to cut motion is to
 * open the HB-25 power relay: estop = motor_set_relay(false). Do NOT
 * "fix" the estop path by adding a *_HB25_PWM_Stop() call here later —
 * it would be dead code that only looks like a safety measure. Conversely
 * *_HB25_PWM_Start() must stay in the boot table: datasheet p.10 requires
 * PWM_Start() to be called for proper initialization under Hardware Only
 * enable. */
void motor_hw_boot(void) {
    /* Per wheel: Start() runs Init (which writes counter = period, then
     * period, then the customizer default compare — in that internal
     * order, so no spurious off-center pulse is emitted while init runs)
     * and then Enable. The explicit WriteCompare(center) after Start makes
     * the safety §3 "center before active" guarantee auditable in our code
     * instead of riding on the customizer default. Relay pins stay
     * strong-low at boot (safety §3 boot table verifies); relay close is
     * core modectl policy only. */
    Left_HB25_PWM_Start();
    Left_HB25_PWM_WriteCompare(MOTOR_PWM_CENTER_US);
    Right_HB25_PWM_Start();
    Right_HB25_PWM_WriteCompare(MOTOR_PWM_CENTER_US);
}

/* Compare-update behavior (datasheet p.23 WriteCompare side-effect): a
 * compare write while the PWM runs takes effect IMMEDIATELY (next clock),
 * it is not zero-synchronized. The page-1 claim that "PWM outputs are
 * double buffered to avoid glitches" refers to the registered output
 * stage (v2.0 changelog), NOT a compare latch — the WriteCompare
 * side-effect note is authoritative. Consequence: a mid-cycle write can
 * transiently truncate (narrowing during the high phase) or early-start
 * (widening) ONE pulse per update; the period register reloads at zero so
 * the period is never disturbed, every transient width stays <= the new
 * commanded width and within the commanded band, and sub-window
 * truncated pulses are rejected by the HB-25 servo input. Probability
 * per update <= ~10 % (high phase <= 2 ms of the 20 ms cycle) and only
 * when narrowing. Decided (bead arlobot-v1o.2.1): accept and document —
 * no component config change and no software zero-latch. Fallback if a
 * future review demands strict glitch-free updates: gate writes on
 * ReadCounter() > 2000 (safe window is 18 ms of 20 ms) — technically
 * possible (the UDB exposes ReadCounter) but rejected because it adds
 * pending state with no flush point between 20 ms control ticks. */
void motor_set_pwm(motor_t wheel, int16_t pwm_us) {
    /* Defensive saturating clamp to the commanded band (protocol §5.2
     * v0.7 clamps offsets to ±500 µs at ingest, so an out-of-band value
     * here is a core defect). Saturate — never reinterpret, never assert:
     * a bad value must not stall the 20 ms control tick. */
    int16_t clamped = pwm_us;
    if (clamped < MOTOR_PWM_MIN_US) {
        clamped = MOTOR_PWM_MIN_US;
    }
    if (clamped > MOTOR_PWM_MAX_US) {
        clamped = MOTOR_PWM_MAX_US;
    }
    /* Single register write; nonblocking; no adapter state, no ISR
     * interaction. 1 µs per TCPWM count — the value passes through 1:1. */
    if (wheel == MOTOR_LEFT) {
        Left_HB25_PWM_WriteCompare((uint16_t)clamped);
    } else {
        Right_HB25_PWM_WriteCompare((uint16_t)clamped);
    }
}

void motor_set_relay(bool enable) {
    /* One call drives both HB-25 enable pins (idempotent): the protocol
     * has no per-wheel power domain. Policy (when to close/open) is
     * core-owned (core/modectl.c, safety §3); this is the only path to
     * the pins and the only estop actuator (see the Stop()-is-a-no-op
     * warning above). */
    const uint8_t level = enable ? 1u : 0u;
    Left_HB25_Enable_Pin_Write(level);
    Right_HB25_Enable_Pin_Write(level);
}
