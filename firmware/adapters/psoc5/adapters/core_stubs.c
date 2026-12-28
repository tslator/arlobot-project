/* core_stubs.c — temporary neutral implementations of the core modules
 * that core/app.c links against but the PSoC project has not integrated
 * yet (bead arlobot-6s6k, integration cycle 4).
 *
 * One translation unit holds the stub for every not-yet-integrated core
 * module (framing, session, modectl, safety, pid, odom, nvmcore, config);
 * cycles 5–13 delete each group as the real core .c file enters the
 * project, so this file shrinks to nothing. The real headers declare every
 * signature here — the stubs cannot drift from the contract.
 *
 * Fail-neutral discipline (the integration runbook's rule): a stub may
 * hold state and keep the loop alive, but it must NEVER fake success.
 * Concretely:
 *  - the framing reader never emits a frame;
 *  - the session swallows every frame (no HELLO_ACK, state stays UNSYNC,
 *    so the tick emits no telemetry and the host sees a silent device);
 *  - modectl accepts nothing and stays IDLE-safe (relay off, PWM centered);
 *  - safety never raises a fault of its own — it only records what the app
 *    explicitly latches (boot codes, mask takes) and passes encoder
 *    samples through unsanitized;
 *  - the PID outputs stay zero and the ramp-to-zero reports completion
 *    immediately (the modectl timeout path then exits PID cleanly);
 *  - the odometer tracks count baselines with zero pose change;
 *  - nvmcore reports both blobs INVALID/faulted — the honest "unverified"
 *    state (the medium is real but the format logic is not linked yet),
 *    which keeps the NVM_ERROR gate closed rather than pretending the
 *    blobs validated;
 *  - the config store is the ONE functional stub: it is a pure table
 *    lookup over the frozen generated arlo_config_keys[] (linked from
 *    gen/arlobot_codec.c), so defaults/bounds are the real ROM values.
 */

#include <string.h>

#include "arlobot_codec.h"
#include "config.h"
#include "framing.h"
#include "modectl.h"
#include "nvmcore.h"
#include "odom.h"
#include "pid.h"
#include "safety.h"
#include "session.h"

/* --- framing (real: core/framing.c, cycle arlobot-xd3q) ----------------
 * Bytes are accepted and dropped: no delimiter scan, no CRC, no frame is
 * ever emitted, so the app's RX dispatch stays unreachable. */

void arlo_framing_init(arlo_framing_t *r, arlo_frame_sink sink, void *user) {
    memset(r, 0, sizeof *r);
    r->sink = sink;
    r->user = user;
}

void arlo_framing_feed(arlo_framing_t *r, const uint8_t *data, size_t len, uint32_t now_ms) {
    (void)r;
    (void)data;
    (void)len;
    (void)now_ms;
}

void arlo_framing_flush(arlo_framing_t *r) { (void)r; }

/* --- session (real: core/session.c, cycle arlobot-a5s0) ----------------
 * Every frame is swallowed as HANDLED: the dispatcher never runs, the
 * state stays UNSYNC, and nothing is ever emitted through the sink. The
 * identity and hooks are still recorded so the struct state stays honest
 * for debugger inspection. */

void arlo_session_init(arlo_session_t *s, const arlo_session_init_t *id, arlo_session_sink sink,
                       void *user) {
    memset(s, 0, sizeof *s);
    if (id != NULL) {
        s->id = *id;
    }
    s->state = ARLO_SESSION_UNSYNC;
    s->controlling_client = ARLO_SESSION_NO_CLIENT;
    s->sink = sink;
    s->user = user;
}

arlo_session_result_t arlo_session_handle(arlo_session_t *s, uint8_t msg_id, uint8_t seq,
                                          const uint8_t *body, size_t body_len) {
    (void)s;
    (void)msg_id;
    (void)seq;
    (void)body;
    (void)body_len;
    return ARLO_SESSION_HANDLED;
}

void arlo_session_set_handover_hooks(arlo_session_t *s, arlo_session_decoder_flush_fn decoder_flush,
                                      void *decoder_flush_user, arlo_session_force_idle_fn force_idle,
                                      void *force_idle_user) {
    s->decoder_flush = decoder_flush;
    s->decoder_flush_user = decoder_flush_user;
    s->force_idle = force_idle;
    s->force_idle_user = force_idle_user;
}

/* --- modectl (real: core/modectl.c, cycle arlobot-28m2) ----------------
 * IDLE-safe and non-participating: commands are reported NOT_CONTROL (the
 * dispatcher path is inert anyway while the session swallows), no ACK or
 * NACK is ever emitted, and the observable outputs stay at the safe
 * standstill (relay off, PWM centered) that arlo_modectl_init installs. */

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

/* --- safety (real: core/safety.c, cycle arlobot-d0na) -------------------
 * No detector runs (no loop-overrun, no encoder sanity): the stub only
 * keeps the latch/counter bookkeeping the app writes consistent.
 * enc_sample is a pure pass-through: cps = delta*1000/dt_ms (the same
 * value the real monitor computes for a plausible sample), with dt == 0
 * reported as 0 instead of dividing. */

void arlo_safety_init(arlo_safety_t *s) { memset(s, 0, sizeof *s); }

void arlo_safety_boot_latch(arlo_safety_t *s, unsigned code) {
    if (code >= 1U && code <= 16U) {
        uint16_t bit = (uint16_t)(1U << (code - 1U));
        if ((s->latched_mask & bit) == 0U) {
            s->event_count++;
        }
        s->active_mask |= bit;
        s->latched_mask |= bit;
        s->mask_changed = 1U;
    }
}

void arlo_safety_tick(arlo_safety_t *s, uint32_t now_ms) {
    s->tick_primed = 1U;
    s->last_tick_ms = now_ms;
    s->resume_reprime = 0U;
}

int32_t arlo_safety_enc_sample(arlo_safety_t *s, unsigned wheel, int32_t delta, uint32_t dt_ms) {
    (void)s;
    (void)wheel;
    if (dt_ms == 0U) {
        return 0;
    }
    return (int32_t)(((int64_t)delta * 1000) / (int64_t)dt_ms);
}

void arlo_safety_cmd_reject(arlo_safety_t *s) { s->cmd_reject_count++; }

void arlo_safety_set_suspend(arlo_safety_t *s, unsigned suspended) {
    s->suspended = suspended ? 1U : 0U;
}

unsigned arlo_safety_take_mask_changed(arlo_safety_t *s) {
    unsigned changed = s->mask_changed;
    s->mask_changed = 0U;
    return changed;
}

void arlo_safety_reset(arlo_safety_t *s) {
    /* §5 recovery primitive: clears the latches only, never the counters
     * (the real contract the RESET command carries). */
    if (s->active_mask != 0U || s->latched_mask != 0U) {
        s->mask_changed = 1U;
    }
    s->active_mask = 0U;
    s->latched_mask = 0U;
}

/* --- pid (real: core/pid.c, cycle arlobot-n0zn) --------------------------
 * Parameters and targets are recorded (visible in the debugger), but the
 * limiter/PID math never runs: v_cmd/w_cmd and both wheel out_us stay 0,
 * and the ramp-to-zero seam reports immediate completion so a PID-mode
 * command timeout auto-exits cleanly instead of hanging. */

void arlo_pid_init(arlo_pid_t *p, const arlo_pid_params_t *params, const arlo_pid_limits_t *limits) {
    memset(p, 0, sizeof *p);
    if (params != NULL) {
        p->params = *params;
    }
    if (limits != NULL) {
        p->limits = *limits;
    }
}

void arlo_pid_reset(arlo_pid_t *p) {
    arlo_pid_params_t params = p->params;
    arlo_pid_limits_t limits = p->limits;
    memset(p, 0, sizeof *p);
    p->params = params;
    p->limits = limits;
}

void arlo_pid_set_params(arlo_pid_t *p, const arlo_pid_params_t *params) {
    if (params != NULL) {
        p->params = *params;
    }
}

void arlo_pid_set_limits(arlo_pid_t *p, const arlo_pid_limits_t *limits) {
    if (limits != NULL) {
        p->limits = *limits;
    }
}

void arlo_pid_set_target(arlo_pid_t *p, float v, float w) {
    p->target_v = v;
    p->target_w = w;
}

void arlo_pid_update(arlo_pid_t *p, float meas_l, float meas_r) {
    (void)p;
    (void)meas_l;
    (void)meas_r;
}

int arlo_pid_modectl_ramp_fn(void *user) {
    (void)user;
    return 1; /* outputs are already zero: the ramp is trivially complete */
}

/* --- odom (real: core/odom.c, cycle arlobot-vnvx) ------------------------
 * Baseline tracking only: the counts are recorded, v/w stay 0, and the
 * pose never moves. The params are copied verbatim — app.c divides by
 * odom_params.cpr, so a zeroed struct here would be a live divide-by-zero
 * (the latent bug the real boot path guards against). */

void arlo_odom_init(arlo_odom_t *o, const arlo_odom_params_t *params) {
    memset(o, 0, sizeof *o);
    if (params != NULL) {
        o->params = *params;
    }
}

void arlo_odom_update(arlo_odom_t *o, int32_t enc_l, int32_t enc_r) {
    o->enc_l = enc_l;
    o->enc_r = enc_r;
    o->v = 0.0f;
    o->w = 0.0f;
}

/* --- nvmcore (real: core/nvmcore.c, cycle arlobot-3fm5) ------------------
 * The medium adapter (nvm_eeprom.c) is live, but the blob format logic is
 * not linked yet, so the honest report is "unverified": both blobs
 * INVALID + faulted, cfg_load/commit/erase all fail with NVM_ERROR, and
 * cal_image serves the zeroed RAM image (an identity-shaped 134 B body,
 * never claimed VALID). The app's NVM_ERROR gate therefore stays closed
 * instead of being faked open. */

void arlo_nvm_init(arlo_nvm_t *n, const arlo_nvm_ops_t *ops) {
    memset(n, 0, sizeof *n);
    if (ops != NULL) {
        n->ops = *ops;
    }
}

void arlo_nvm_boot(arlo_nvm_t *n) {
    n->blob[ARLO_NVM_BLOB_CONFIG].state = ARLO_NVM_BLOB_INVALID;
    n->blob[ARLO_NVM_BLOB_CONFIG].fault = 1U;
    n->blob[ARLO_NVM_BLOB_CAL].state = ARLO_NVM_BLOB_INVALID;
    n->blob[ARLO_NVM_BLOB_CAL].fault = 1U;
    memset(&n->config_image, 0, sizeof n->config_image);
    memset(n->cal_body, 0, sizeof n->cal_body);
}

arlo_nvm_load_result_t arlo_nvm_cfg_load(arlo_nvm_t *n, arlo_config_t *live) {
    (void)n;
    (void)live;
    return ARLO_NVM_LOAD_NVM_ERROR;
}

arlo_nvm_commit_result_t arlo_nvm_commit_config(arlo_nvm_t *n, const arlo_config_t *cfg) {
    (void)n;
    (void)cfg;
    return ARLO_NVM_COMMIT_NVM_ERROR;
}

arlo_nvm_commit_result_t arlo_nvm_commit_cal(arlo_nvm_t *n, const uint8_t *body, size_t body_len) {
    (void)n;
    (void)body;
    (void)body_len;
    return ARLO_NVM_COMMIT_NVM_ERROR;
}

const uint8_t *arlo_nvm_cal_image(const arlo_nvm_t *n) { return n->cal_body; }

bool arlo_nvm_cal_tables_present(const arlo_nvm_t *n) {
    (void)n;
    return false;
}

bool arlo_nvm_nvm_error(const arlo_nvm_t *n) {
    (void)n;
    return true;
}

bool arlo_nvm_erase_all(arlo_nvm_t *n) {
    (void)n;
    return false;
}

/* --- config (real: core/config.c, cycle arlobot-lcsj) --------------------
 * Functionally faithful against the frozen generated table: values[i]
 * mirrors arlo_config_keys[i] (ROM defaults at init/reset), bounds are the
 * table's, and the §7 violation mapping is telem.* (0x0500–0x0503) →
 * RATE_LIMIT, everything else → BAD_PAYLOAD. A NaN value fails the
 * range test and is rejected, never stored. */

static int cfg_find(uint16_t key) {
    size_t i;
    for (i = 0; i < (size_t)ARLO_CFG_KEY_COUNT; i++) {
        if (arlo_config_keys[i].key == key) {
            return (int)i;
        }
    }
    return -1;
}

static void cfg_load_defaults(arlo_config_t *c) {
    size_t i;
    for (i = 0; i < (size_t)ARLO_CFG_KEY_COUNT; i++) {
        c->values[i] = arlo_config_keys[i].default_value;
    }
}

void arlo_config_init(arlo_config_t *c) { cfg_load_defaults(c); }

void arlo_config_reset(arlo_config_t *c) { cfg_load_defaults(c); }

arlo_cfg_result arlo_config_get(const arlo_config_t *c, uint16_t key, float *out) {
    int idx = cfg_find(key);
    if (idx < 0) {
        return ARLO_CFG_BAD_PAYLOAD;
    }
    if (out != NULL) {
        *out = c->values[idx];
    }
    return ARLO_CFG_OK;
}

arlo_cfg_result arlo_config_set(arlo_config_t *c, uint16_t key, float value) {
    int idx = cfg_find(key);
    const arlo_config_key_t *k;
    if (idx < 0) {
        return ARLO_CFG_BAD_PAYLOAD;
    }
    k = &arlo_config_keys[idx];
    if (!(value >= k->min_value && value <= k->max_value)) {
        /* §7: telem.* violations answer RATE_LIMIT, all others
         * BAD_PAYLOAD. The negated range test also rejects NaN. */
        if (key >= 0x0500U && key <= 0x0503U) {
            return ARLO_CFG_RATE_LIMIT;
        }
        return ARLO_CFG_BAD_PAYLOAD;
    }
    c->values[idx] = value;
    return ARLO_CFG_OK;
}
