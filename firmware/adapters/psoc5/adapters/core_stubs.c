/* core_stubs.c — temporary neutral implementations of the core modules
 * that core/app.c links against but the PSoC project has not integrated
 * yet (bead arlobot-6s6k, integration cycle 4).
 *
 * One translation unit holds the stub for every not-yet-integrated core
 * module (modectl); the remaining integration cycles delete each
 * group as the real core .c file enters the project, so this file shrinks
 * to nothing. The real headers declare every signature here — the stubs
 * cannot drift from the contract.
 *
 * Fail-neutral discipline (the integration runbook's rule): a stub may
 * hold state and keep the loop alive, but it must NEVER fake success.
 * Concretely:
 *  - modectl accepts nothing and stays IDLE-safe (relay off, PWM centered).
 */

#include <string.h>

#include "modectl.h"

/* --- modectl (real: core/modectl.c, cycle arlobot-28m2) ----------------
 * IDLE-safe and non-participating: commands are reported NOT_CONTROL,
 * no ACK or NACK is ever emitted, and the observable outputs stay at the
 * safe standstill (relay off, PWM centered) that arlo_modectl_init
 * installs. */

void arlo_modectl_init(arlo_modectl_t *m, arlo_modectl_sink sink, void *user) {
    memset(m, 0, sizeof *m);
    m->mode = ARLO_MODE_IDLE;
    m->pwm_center = 1U; /* the §5.2 IDLE standstill: relay off, PWM centered */
    m->sink = sink;
    m->user = user;
}

arlo_modectl_result_t arlo_modectl_command(arlo_modectl_t *m, uint8_t msg_id, uint8_t seq,
                                           const uint8_t *body, size_t body_len) {
    (void)msg_id;
    (void)seq;
    (void)body;
    (void)body_len;
    m->reject_reason = ARLO_MODECTL_REJECT_NONE;
    return ARLO_MODECTL_NOT_CONTROL;
}

void arlo_modectl_tick(arlo_modectl_t *m, uint32_t now_ms) { m->last_tick_ms = now_ms; }

void arlo_modectl_force_idle(arlo_modectl_t *m) {
    m->mode = ARLO_MODE_IDLE;
    m->relay_on = 0U;
    m->pwm_center = 1U;
    m->pwm_l_us = 0;
    m->pwm_r_us = 0;
    m->raw_armed = 0U;
    m->raw_energized = 0U;
    m->settle_hold = 0U;
    m->pwm_req_pending = 0U;
    m->pid_cmd_active = 0U;
    m->pid_ramping = 0U;
    m->cmd_timeout_active = 0U;
}

void arlo_modectl_set_fw_fault(arlo_modectl_t *m, unsigned active) { m->fw_fault = active ? 1U : 0U; }

void arlo_modectl_set_nvm_error(arlo_modectl_t *m, unsigned active) {
    m->nvm_error = active ? 1U : 0U;
}

void arlo_modectl_set_mode_hooks(arlo_modectl_t *m, arlo_modectl_mode_hook_fn on_entry,
                                 void *on_entry_user, arlo_modectl_mode_hook_fn on_exit,
                                 void *on_exit_user) {
    m->on_mode_entry = on_entry;
    m->on_mode_entry_user = on_entry_user;
    m->on_mode_exit = on_exit;
    m->on_mode_exit_user = on_exit_user;
}

void arlo_modectl_set_ramp_to_zero(arlo_modectl_t *m, arlo_modectl_ramp_fn ramp, void *user) {
    m->ramp_to_zero = ramp;
    m->ramp_to_zero_user = user;
}

arlo_modectl_reject_reason_t arlo_modectl_reject_reason(const arlo_modectl_t *m) {
    return m->reject_reason;
}
