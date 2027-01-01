/* =========================================================================
 * app.c — the firmware superloop policy (bead arlobot-8yy).
 *
 * Extracted behavior-for-behavior from the sim's main.c superloop (see
 * app.h for the contract and the adapter split). Every machine touch
 * goes through the frozen ports; the NVRAM medium arrives through the
 * ops table in the config so the sim keeps its fault-injection wrappers
 * and per-row WDT feed adapter-side.
 * ========================================================================= */
#include "app.h"

#include <string.h>

#include "dbc.h"
#include "encoder.h" /* ports/encoder.h */
#include "fault.h"   /* ports/fault.h */
#include "link.h"    /* ports/link.h */
#include "motor.h"   /* ports/motor.h */
#include "time.h"    /* ports/time.h */

DBC_MODULE_NAME("app") // note: no trailing semicolon

/* DBC label registry (core/dbc.h label policy; unique, never reused):
 *  10  arlo_app_init: app != NULL
 *  11  arlo_app_init: cfg != NULL
 *  12  arlo_app_init: cfg->odom_params != NULL
 *  13  arlo_app_init: odom r > 0 (wheel radius)
 *  14  arlo_app_init: odom L > 0 (track width)
 *  15  arlo_app_init: odom cpr > 0 (counts per wheel revolution)
 *  16  write_motor_outputs: PWM offsets inside the port band (both wheels)
 *  17  write_motor_outputs: relay off means zero PWM offsets (both wheels) */

/* Wheel-revolution constant for the cps <-> m/s conversions (the plant
 * and the odometer use the same 2*pi/cpr mapping). */
#define APP_TWO_PI 6.283185307179586f

/* Feedforward trim band, cps (arlobot-tfc4.10): in PID mode the applied
 * PWM is the calibration-table lookup at (wheel setpoint + clamped PID
 * trim), so the table — not the integral — carries the operating-point
 * PWM (including the deadband knee, §6 v0.11 creep semantics) and the
 * PID only supplies the correction. The trim clamp bounds how far the
 * correction can push the lookup off the setpoint point, and
 * caltabs_reload caps each wheel's PID saturation bound at this value
 * so i_term can never wind beyond what the trim can apply.
 * 1000 cps ≈ 24 % of the ~4100 cps full scale (cal-capture §3): wide
 * enough to cover the plant's accel-lag error at the ROM-bounded ramp
 * (lim.accel 20 m/s^2 at the sim kinematics is ~910 cps of first-order
 * lag per 0.1 s time constant) plus the table-vs-plant mismatch, narrow
 * enough that a fully wound trim unwinds in a few ticks and bounds any
 * transient overshoot to roughly one trim band above the setpoint. */
#define ARLO_PID_TRIM_BAND_CPS 1000.0f

/* PID-mode final stage (arlobot-tfc4.10): the calibration table is the
 * feedforward and the PID output is a trim added in cps space BEFORE the
 * lookup: pwm = f(setpoint + clamp(out_cps, +-trim band)). The table (or
 * the identity fallback) carries the operating-point PWM — including the
 * deadband knee, §6 v0.11 creep semantics — and the PID only supplies the
 * correction, so a setpoint change no longer waits on the integral to
 * rebuild the knee from error. Applying the trim in cps space keeps the
 * lookup's units, knee anchor and monotonicity guarantees intact. The
 * sum is clamped to the +-ARLO_PID_CMD_CPS_MAX table domain before the
 * i16 cast, so the cast cannot truncate; the lookup returns absolute
 * PWM us and the motor port takes center offsets. */
static int pid_feedforward_pwm(const arlo_caltab_t *cal, float setpoint_cps, float out_cps) {
    float trim = out_cps;
    if (trim > ARLO_PID_TRIM_BAND_CPS) {
        trim = ARLO_PID_TRIM_BAND_CPS;
    } else if (trim < -ARLO_PID_TRIM_BAND_CPS) {
        trim = -ARLO_PID_TRIM_BAND_CPS;
    }
    float sum = setpoint_cps + trim;
    if (sum > ARLO_PID_CMD_CPS_MAX) {
        sum = ARLO_PID_CMD_CPS_MAX;
    } else if (sum < -ARLO_PID_CMD_CPS_MAX) {
        sum = -ARLO_PID_CMD_CPS_MAX;
    }
    return (int)arlo_caltab_pwm_for_cps(cal, (int16_t)sum) - MOTOR_PWM_CENTER_US;
}

/* Link drain buffer: each link_read hands this to the framing reader,
 * which accepts any chunk size. */
#define APP_RX_MAX 512U
static uint8_t s_rx[APP_RX_MAX];

/* Hard bound on link_read calls per arlo_app_step() drain pass
 * (arlobot-4jd6.10): sustained input must never keep the drain from
 * yielding to the control tick (modectl watchdogs, safety loop-health,
 * WDT feed all live in arlo_app_control_tick). The primary bound is the
 * tick deadline itself (below); this cap is the backstop for a clock that
 * does not advance between reads. Bytes already read are fully fed to the
 * framing reader before the break, and the link keeps the rest for the
 * next pass in arrival order, so frame ordering and the C21 reboot-drain
 * rule are untouched. */
#define APP_DRAIN_MAX_READS 16U

/* --- TX: every emitted frame goes straight out the link -----------------
 *
 * The sim's historical TX buffered frames and flushed at fixed points;
 * the port contract's link_write_all is the synchronous drain (the C21
 * UART-drain analogue), so buffering would only re-introduce a drop
 * point. The port distinguishes the two failure kinds (ports/link.h):
 * DEAD latches the sticky tx_error flag — the adapter drops the client —
 * while DROPPED (backpressure) only counts a loss: per frozen protocol §1
 * the session survives and later writes are attempted normally. Telemetry
 * frames (0x2x) are tagged evictable so adapters with a TX buffer can
 * drop-oldest them for control replies; control frames never are. */
static void app_tx_emit(arlo_app_t *app, const uint8_t *frame, size_t frame_len,
                        arlo_link_tx_class_t cls) {
    if (frame_len > 0U && frame_len <= 65535U) {
        arlo_link_tx_t tx = link_write_all(frame, (uint16_t)frame_len, cls);
        if (tx == ARLO_LINK_TX_DEAD) {
            app->tx_error = 1U;
        } else if (tx == ARLO_LINK_TX_DROPPED) {
            app->tx_drops++;
        }
    }
}

/* Sink for the session/modectl reply paths: everything those modules emit
 * (ACK/NACK/HELLO_ACK/PONG replies) is a control frame. */
static void app_tx_sink(void *user, const uint8_t *frame, size_t frame_len) {
    app_tx_emit((arlo_app_t *)user, frame, frame_len, ARLO_LINK_TX_CONTROL);
}

/* Emit one MCU->host frame (envelope seq 0, §1.2) through the tx path —
 * the ACK/NACK/snapshot replies of the dispatchers and the telemetry
 * pushes. A frame that fails to encode (body larger than the fixed buffer
 * allows) is dropped silently: every caller passes a schema-sized body,
 * so encode failure is a build bug, not link data. The explicit app chain
 * keeps the core instance-based (no file-static singleton). The class tag
 * for the §1 drop policy comes from the msg id: the 0x2x block is
 * telemetry (evictable under backpressure), everything else is a control
 * frame. (Classified from the msg_id argument, not the encoded bytes:
 * COBS hides the id behind the first code byte.) */
#define EMIT(app, msg_id, body, body_len)                                                          \
    do {                                                                                           \
        uint8_t frame_[ARLO_FRAME_MAX_PAYLOAD_BYTES + 2U];                                         \
        size_t flen_ = 0;                                                                          \
        if (arlo_frame_encode(frame_, sizeof frame_, &flen_, (msg_id), 0U, (body), (body_len)) ==  \
            ARLO_OK) {                                                                             \
            app_tx_emit((app), frame_, flen_,                                                      \
                        ((msg_id) & 0xF0U) == 0x20U ? ARLO_LINK_TX_TELEMETRY                       \
                                                    : ARLO_LINK_TX_CONTROL);                       \
        }                                                                                          \
    } while (0)

/* ACK (ref_id, ref_seq) — §3.4: exactly one response per ACKed-class
 * command, emitted in arrival order (the session already occupied the
 * single pending slot for the command being answered). */
static void emit_ack(arlo_app_t *app, uint8_t ref_id, uint8_t ref_seq) {
    arlo_ack_fields_t f;
    uint8_t body[ARLO_ACK_BODY_BYTES];
    size_t n = 0;
    f.ref_id = ref_id;
    f.ref_seq = ref_seq;
    if (arlo_ack_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        EMIT(app, ARLO_MSG_ACK, body, n);
    }
}

/* NACK (ref_id, ref_seq, err) — §4/§5.3. */
static void emit_nack(arlo_app_t *app, uint8_t ref_id, uint8_t ref_seq, uint8_t err_code) {
    arlo_nack_fields_t f;
    uint8_t body[ARLO_NACK_BODY_BYTES];
    size_t n = 0;
    f.ref_id = ref_id;
    f.ref_seq = ref_seq;
    f.err_code = err_code;
    if (arlo_nack_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        EMIT(app, ARLO_MSG_NACK, body, n);
    }
}

/* Mirror the blob-fault OR (STATUS.nvm_error, nvram §10) into the mode
 * FSM so PID/RAW entry is gated while any blob fault is latched (§5.2,
 * err 6). Called at boot/reset and after every cal/config commit — a
 * good save clears the fault and opens the gate without a reboot
 * (nvram §12 T11). */
static void mirror_modectl_fault(arlo_app_t *app) {
    arlo_modectl_set_nvm_error(&app->modectl, arlo_nvm_nvm_error(&app->nvm) ? 1U : 0U);
}

/* FAULT (0x50) push (protocol §5.1 v0.2): encode the monitor's
 * current state — active/latched masks, the four since-boot counters and
 * t_ms — and emit exactly one frame through the shared tx sink. Event
 * driven + on-query only; never ACKed (the session classifies the whole
 * 0x5 class as never-ACKed, §3.4). */
static void push_fault_frame(arlo_app_t *app) {
    arlo_fault_fields_t f;
    uint8_t body[ARLO_FAULT_BODY_BYTES];
    size_t n = 0;
    f.active_mask = app->safety.active_mask;
    f.latched_mask = app->safety.latched_mask;
    f.event_count = app->safety.event_count;
    f.near_miss_count = app->safety.near_miss_count;
    f.enc_spike_count = app->safety.enc_spike_count;
    f.cmd_reject_count = app->safety.cmd_reject_count;
    f.t_ms = time_ms();
    if (arlo_fault_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        EMIT(app, ARLO_MSG_FAULT, body, n);
    }
}

void arlo_app_push_fault(arlo_app_t *app) {
    push_fault_frame(app);
}

/* Rebuild the active per-wheel calibration curves from the RAM cal image
 * (§6 + cal-capture §1): decode the committed 134 B body and load both
 * sides. Any decode failure (including an all-zero image, whose table_crc
 * cannot match) loads the n = 0 identity fallback, so the control tick
 * always has a usable cps -> PWM stage. Called at boot, after a
 * CAL_WRITE_TABLE commit, and after CAL_CLEAR. */
static void caltabs_reload(arlo_app_t *app) {
    arlo_cal_write_table_fields_t f;
    float bound_l = ARLO_PID_TRIM_BAND_CPS;
    float bound_r = ARLO_PID_TRIM_BAND_CPS;
    if (arlo_cal_write_table_decode(app->cal_body, sizeof app->cal_body, &f) == ARLO_OK) {
        arlo_caltab_load(&app->cal_l, f.n_left, f.pwm_l_us, f.cps_l);
        arlo_caltab_load(&app->cal_r, f.n_right, f.pwm_r_us, f.cps_r);
    } else {
        memset(&app->cal_l, 0, sizeof app->cal_l);
        memset(&app->cal_r, 0, sizeof app->cal_r);
    }
    /* Per-wheel PID anti-windup bound (pid.h contract, cal-capture §3,
     * arlobot-tfc4.10): with the table as feedforward the PID only
     * supplies a trim clamped to +-ARLO_PID_TRIM_BAND_CPS, so the
     * integral can never usefully wind beyond the trim band — the bound
     * is min(table top cps, trim band). The table top still matters when
     * it sits *below* the band: a slow wheel's integral must not wind
     * past what that motor can measurably deliver. With no table (n = 0
     * identity fallback) no tighter bound is known and the trim band
     * alone bounds the integral. The outer +-ARLO_PID_CMD_CPS_MAX DBC
     * postcondition in pid.c is unchanged. This covers every reload
     * path: boot, CAL_WRITE_TABLE commit and CAL_CLEAR. */
    if (app->cal_l.n > 0U) {
        float top = (float)app->cal_l.cps[app->cal_l.n - 1U];
        bound_l = top < ARLO_PID_TRIM_BAND_CPS ? top : ARLO_PID_TRIM_BAND_CPS;
    }
    if (app->cal_r.n > 0U) {
        float top = (float)app->cal_r.cps[app->cal_r.n - 1U];
        bound_r = top < ARLO_PID_TRIM_BAND_CPS ? top : ARLO_PID_TRIM_BAND_CPS;
    }
    arlo_pid_set_saturation_bound(&app->pid, bound_l, bound_r);
}

/* CAL_* dispatcher (protocol §6, nvram-blob §10).
 * Reached only for frames the session already accepted (post-HELLO,
 * well-framed); CAL_WRITE_TABLE payloads that fail the §6 validator were
 * NACK'd in session.c before this point.
 *  - CAL_GET_TABLE: answer with the current RAM image as a CAL_TABLE
 *    frame (a response, not a command, §3.4), then the ACK.
 *  - CAL_WRITE_TABLE: single-shot validate-apply-persist (§6). The blob
 *    core validates the 134 B body before touching NVRAM (REJECT leaves
 *    the old table active → NACK(BAD_PAYLOAD)), runs the A/B ping-pong
 *    commit with read-back verify (verify/write failure → NACK(NVM_ERROR),
 *    fault latched), and answers NACK(BUSY) while a commit is in flight
 *    (§10). On success the RAM image is the committed body, the cal-blob
 *    fault clears without a reboot (T11), and the modectl mirror is
 *    refreshed so the PID/RAW gate opens immediately.
 *  - CAL_CLEAR: RAM-only identity fallback (§10) — magic-gated (§4);
 *    nothing is persisted and caps/blob faults do not change. */
static void handle_cal_frame(arlo_app_t *app, const arlo_frame_t *frame) {
    if (frame->msg_id == ARLO_MSG_CAL_GET_TABLE) {
        EMIT(app, ARLO_MSG_CAL_TABLE, app->cal_body, sizeof app->cal_body);
        emit_ack(app, frame->msg_id, frame->seq);
        return;
    }
    if (frame->msg_id == ARLO_MSG_CAL_WRITE_TABLE) {
        /* Sanctioned blocker window (safety-v0 §4): the commit is synchronous
         * and can outlast the overrun budget (worst case 64 rows × 20 ms), so
         * suspend the loop-overrun detector around it. Resume immediately
         * after the call — before any rc branch — so no result path (OK,
         * BUSY, NVM_ERROR, BAD_PAYLOAD) can leak the suspended state and
         * permanently disarm the detector. */
        arlo_safety_set_suspend(&app->safety, 1U);
        arlo_nvm_commit_result_t rc = arlo_nvm_commit_cal(&app->nvm, frame->body, frame->body_len);
        arlo_safety_set_suspend(&app->safety, 0U);
        if (rc == ARLO_NVM_COMMIT_OK) {
            memcpy(app->cal_body, arlo_nvm_cal_image(&app->nvm), sizeof app->cal_body);
            caltabs_reload(app); /* the new table drives the next tick (§6 apply) */
            mirror_modectl_fault(app);
            emit_ack(app, frame->msg_id, frame->seq);
        } else if (rc == ARLO_NVM_COMMIT_BUSY) {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BUSY);
        } else if (rc == ARLO_NVM_COMMIT_NVM_ERROR) {
            mirror_modectl_fault(app);
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_NVM_ERROR);
        } else {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
        }
        return;
    }
    /* CAL_CLEAR (0x33): magic 0x43414C30 ("CAL0"), else NACK(BAD_PAYLOAD). */
    {
        arlo_cal_clear_fields_t cc;
        if (arlo_cal_clear_decode(frame->body, frame->body_len, &cc) != ARLO_OK ||
            cc.magic != ARLO_CAL_CLEAR_MAGIC) {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        memset(app->cal_body, 0, sizeof app->cal_body);
        caltabs_reload(app); /* zero image fails decode -> identity fallback (§10) */
        emit_ack(app, frame->msg_id, frame->seq);
    }
}
/* One CFG_SNAPSHOT frame (key, value) — §4 0x41, not acked. */
static void emit_cfg_snapshot(arlo_app_t *app, uint16_t key, float value) {
    arlo_cfg_snapshot_fields_t f;
    uint8_t body[ARLO_CFG_SNAPSHOT_BODY_BYTES];
    size_t n = 0;
    f.key = key;
    f.value = value;
    if (arlo_cfg_snapshot_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        EMIT(app, ARLO_MSG_CFG_SNAPSHOT, body, n);
    }
}

/* True when the live store value for key differs from its ROM default.
 * A persisted blob carries all 19 keys, so a stored value equal to the
 * default is indistinguishable from "never configured" — the boot apply
 * uses this to tell operator intent from table noise (see boot_core).
 * Exact compare is deliberate: an untouched slot is a verbatim copy of
 * the table entry. */
static int cfg_differs_from_rom(const arlo_app_t *app, uint16_t key) {
    int idx = arlo_config_index(key);
    return idx >= 0 && app->cfg.values[idx] != arlo_config_keys[idx].default_value;
}

/* Read a store value for a live-apply pass: true when the key is in scope
 * (only_key, when non-zero, restricts the pass to one explicitly set key),
 * present in the store, and — for the boot pass (boot_only_changed) — when
 * the value differs from its ROM default. */
static int cfg_apply_value(const arlo_app_t *app, uint16_t key, int boot_only_changed,
                           uint16_t only_key, float *out) {
    if (only_key != 0U && key != only_key) {
        return 0;
    }
    if (arlo_config_get(&app->cfg, key, out) != ARLO_CFG_OK) {
        return 0;
    }
    return boot_only_changed ? cfg_differs_from_rom(app, key) : 1;
}

/* Finite and strictly positive: NaN fails every comparison, so one test
 * rejects NaN, infinities, zero and negatives together. */
static int app_pos_finite(float v) {
    return v > 0.0f && v < 1e30f;
}

/* Live-apply hook (protocol §7 "CFG_SET applies live"): push the store's
 * pid.* gains and lim.* limits into the running PID instance through the
 * PID setters (gains without integrator reset; set_limits re-clamps
 * the stored target). boot_only_changed (the boot pass) pushes only the
 * values that differ from their ROM default — see boot_core. only_key
 * (the CFG_SET pass) restricts the apply to the one key the operator
 * just set: the store's other entries may still be untouched ROM defaults,
 * and pushing those would silently overwrite the adapter seeds. */
static void apply_config_to_pid(arlo_app_t *app, int boot_only_changed, uint16_t only_key) {
    arlo_pid_params_t p = app->pid.params;
    arlo_pid_limits_t lm = app->pid.limits;
    float v;
    if (cfg_apply_value(app, ARLO_CFG_PID_KP_L, boot_only_changed, only_key, &v)) {
        p.kp_l = v;
    }
    if (cfg_apply_value(app, ARLO_CFG_PID_KI_L, boot_only_changed, only_key, &v)) {
        p.ki_l = v;
    }
    if (cfg_apply_value(app, ARLO_CFG_PID_KD_L, boot_only_changed, only_key, &v)) {
        p.kd_l = v;
    }
    if (cfg_apply_value(app, ARLO_CFG_PID_KP_R, boot_only_changed, only_key, &v)) {
        p.kp_r = v;
    }
    if (cfg_apply_value(app, ARLO_CFG_PID_KI_R, boot_only_changed, only_key, &v)) {
        p.ki_r = v;
    }
    if (cfg_apply_value(app, ARLO_CFG_PID_KD_R, boot_only_changed, only_key, &v)) {
        p.kd_r = v;
    }
    arlo_pid_set_params(&app->pid, &p);
    if (cfg_apply_value(app, ARLO_CFG_LIM_V_MAX, boot_only_changed, only_key, &v)) {
        lm.v_max = v;
    }
    if (cfg_apply_value(app, ARLO_CFG_LIM_W_MAX, boot_only_changed, only_key, &v)) {
        lm.w_max = v;
    }
    if (cfg_apply_value(app, ARLO_CFG_LIM_ACCEL, boot_only_changed, only_key, &v)) {
        lm.accel = v;
    }
    if (cfg_apply_value(app, ARLO_CFG_LIM_ACCEL_W, boot_only_changed, only_key, &v)) {
        lm.accel_w = v;
    }
    arlo_pid_set_limits(&app->pid, &lm);
}

/* Kinematics live-apply (protocol §7): push kin.* into the loop's odom
 * parameters — the cps <-> m/s conversions and STATUS.w_meas read
 * app->odom_params, and the session integrator keeps its own copy for
 * the pose update. The integrator's params are re-stamped in place so a
 * mid-run kin change rescales future integration without discarding the
 * accumulated pose. Values that are not finite and positive are skipped:
 * CFG_SET cannot store them (the ROM bounds reject at the store), but a
 * hand-crafted persisted blob could carry them. */
static void apply_config_to_odom(arlo_app_t *app, int boot_only_changed, uint16_t only_key) {
    arlo_odom_params_t o = app->odom_params;
    float v;
    if (cfg_apply_value(app, ARLO_CFG_KIN_WHEEL_RADIUS, boot_only_changed, only_key, &v) &&
        app_pos_finite(v)) {
        o.r = v;
    }
    if (cfg_apply_value(app, ARLO_CFG_KIN_TRACK_WIDTH, boot_only_changed, only_key, &v) &&
        app_pos_finite(v)) {
        o.L = v;
    }
    if (cfg_apply_value(app, ARLO_CFG_KIN_CPR, boot_only_changed, only_key, &v) &&
        app_pos_finite(v)) {
        o.cpr = v;
    }
    app->odom_params = o;
    /* The PID's wheel-cps setpoint conversion (§4.1(3) inverse) must use
     * the same sanitized kinematics as the odometer: stamp them into the
     * live PID params so a kin.* change rescales the wheel setpoints on
     * the next tick (gains and integrator state are untouched). */
    {
        arlo_pid_params_t pp = app->pid.params;
        pp.track_width = o.L;
        pp.wheel_radius_m = o.r;
        pp.cpr = o.cpr;
        arlo_pid_set_params(&app->pid, &pp);
    }
    /* Boot passes run before arlo_session_init re-inits the odometer from
     * app->odom_params (the write is harmless there); runtime passes
     * require it, session_init being long past. */
    app->session.odom.params = o;
}

/* True for the key families with a live consumer (pid 0x01xx, kin 0x0200,
 * lim 0x03xx); other families persist in the store only.
 * tmo.* (0x0400) is deliberately NOT live-applied: modectl.h documents
 * ARLO_PID_CMD_TIMEOUT_MS and ARLO_RAW_WATCHDOG_MS as compile-time
 * constants with the config keys as the intended future source, and the
 * safety-v0 §7 ROM bounds are enforced at CFG_SET (protocol/spec.yaml) —
 * the timeout keys stay persist-and-report until the watchdogs read
 * them. */
static int is_live_applied_key(uint16_t key) {
    uint16_t family = key & 0xFF00U;
    return family == 0x0100U || family == 0x0200U || family == 0x0300U;
}

/* Map an arlo_cfg_result rejection onto the §5.3 NACK code. */
static uint8_t cfg_nack_code(arlo_cfg_result r) {
    return r == ARLO_CFG_RATE_LIMIT ? ARLO_NACK_RATE_LIMIT : ARLO_NACK_BAD_PAYLOAD;
}

/* Config-class (0x4x) dispatch (protocol §4/§7). The session has already
 * gated HELLO, occupied the single pending slot, and returned UNHANDLED,
 * so this dispatcher owes exactly one ACK/NACK in arrival order.
 *  - CFG_SAVE: magic-gated (§4), then the config-blob commit through the
 *    blob core (nvram §4): validate → A/B ping-pong → read-back verify.
 *    OK → ACK (durably persisted, host budget 500 ms, §3.2 v0.1); REJECT
 *    → NACK(BAD_PAYLOAD) with NVRAM untouched; NVM_ERROR → NACK(NVM_ERROR)
 *    with the fault latched and the old copy authoritative; a re-entrant
 *    retry mid-save (T10, §10) → NACK(BUSY). The modectl nvm_error mirror
 *    is refreshed on every commit outcome, so a good save re-opens the
 *    PID/RAW gate without a reboot (T11 symmetry with the CAL path).
 *  - CFG_LOAD: magic-gated, then arlo_nvm_cfg_load over the live store
 *    (nvram §10): VALID reloads the persisted image (ACK), FACTORY loads
 *    the ROM defaults (ACK), INVALID NACKs(NVM_ERROR) with the running
 *    config untouched. The pid/kin/lim groups apply live after a load. */
static void handle_config_frame(arlo_app_t *app, const arlo_frame_t *frame) {
    switch (frame->msg_id) {
    case ARLO_MSG_CFG_SET: {
        arlo_cfg_set_fields_t f;
        arlo_cfg_result r;
        if (arlo_cfg_set_decode(frame->body, frame->body_len, &f) != ARLO_OK) {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        r = arlo_config_set(&app->cfg, f.key, f.value);
        if (r != ARLO_CFG_OK) {
            /* Atomic reject: the live value is untouched (config.h). */
            emit_nack(app, frame->msg_id, frame->seq, cfg_nack_code(r));
            return;
        }
        if (is_live_applied_key(f.key)) {
            if ((f.key & 0xFF00U) == 0x0200U) {
                apply_config_to_odom(app, 0, f.key);
            } else {
                apply_config_to_pid(app, 0, f.key);
            }
        }
        emit_ack(app, frame->msg_id, frame->seq);
        return;
    }
    case ARLO_MSG_CFG_GET: {
        arlo_cfg_get_fields_t f;
        if (arlo_cfg_get_decode(frame->body, frame->body_len, &f) != ARLO_OK) {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        if (f.key == ARLO_CFG_SNAPSHOT_KEY) {
            /* Full snapshot (§4): one CFG_SNAPSHOT per key, terminated
             * by a frame with key = 0xFFFF, then the ACK. */
            size_t i;
            for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
                emit_cfg_snapshot(app, arlo_config_keys[i].key, app->cfg.values[i]);
            }
            emit_cfg_snapshot(app, ARLO_CFG_SNAPSHOT_KEY, 0.0f);
            emit_ack(app, frame->msg_id, frame->seq);
            return;
        }
        {
            float value;
            if (arlo_config_get(&app->cfg, f.key, &value) != ARLO_CFG_OK) {
                emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
                return;
            }
            emit_cfg_snapshot(app, f.key, value);
            emit_ack(app, frame->msg_id, frame->seq);
        }
        return;
    }
    case ARLO_MSG_CFG_CLEAR: {
        arlo_cfg_clear_fields_t f;
        if (arlo_cfg_clear_decode(frame->body, frame->body_len, &f) != ARLO_OK ||
            f.magic != ARLO_CFG_CLEAR_MAGIC) {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        arlo_config_reset(&app->cfg);
        /* The documented default set applies live on both consumers: an
         * explicit CFG_CLEAR carries operator intent, so — unlike the
         * boot pass — the ROM kin defaults do overwrite the adapter
         * seeds here. */
        apply_config_to_pid(app, 0, 0U);
        apply_config_to_odom(app, 0, 0U);
        emit_ack(app, frame->msg_id, frame->seq);
        return;
    }
    case ARLO_MSG_CFG_SAVE: {
        arlo_cfg_save_fields_t f;
        if (arlo_cfg_save_decode(frame->body, frame->body_len, &f) != ARLO_OK ||
            f.magic != ARLO_CFG_SAVE_MAGIC) {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        /* Sanctioned blocker window (safety-v0 §4): suspend the loop-overrun
         * detector around the synchronous commit (same reasoning as the
         * CAL_WRITE_TABLE site); resume immediately after the call so no
         * result path can leak the suspended state. */
        arlo_safety_set_suspend(&app->safety, 1U);
        arlo_nvm_commit_result_t rc = arlo_nvm_commit_config(&app->nvm, &app->cfg);
        arlo_safety_set_suspend(&app->safety, 0U);
        if (rc == ARLO_NVM_COMMIT_OK) {
            mirror_modectl_fault(app); /* a good save clears the config fault */
            emit_ack(app, frame->msg_id, frame->seq);
        } else if (rc == ARLO_NVM_COMMIT_BUSY) {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BUSY);
        } else if (rc == ARLO_NVM_COMMIT_NVM_ERROR) {
            mirror_modectl_fault(app); /* §5.2 gate closes on the new fault */
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_NVM_ERROR);
        } else {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
        }
        return;
    }
    case ARLO_MSG_CFG_LOAD: {
        arlo_cfg_load_fields_t f;
        if (arlo_cfg_load_decode(frame->body, frame->body_len, &f) != ARLO_OK ||
            f.magic != ARLO_CFG_LOAD_MAGIC) {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        if (arlo_nvm_cfg_load(&app->nvm, &app->cfg) == ARLO_NVM_LOAD_NVM_ERROR) {
            /* INVALID blob: running config untouched (nvram §10, T12). */
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_NVM_ERROR);
            return;
        }
        apply_config_to_pid(app, 0, 0U); /* VALID reload or FACTORY defaults apply live */
        apply_config_to_odom(app, 0, 0U);
        emit_ack(app, frame->msg_id, frame->seq);
        return;
    }
    default:
        /* No 0x4-class message is left unclaimed. */
        return;
    }
}

/* Write the actuator outputs to the ports (ports/motor.h): absolute servo
 * pulse widths — the offsets rebased on the 1500 µs center — and the relay
 * (the port is idempotent). Shared by the control tick and the NVM_ERASE
 * pre-erase safe state so the two write-outs cannot drift (safety-v0
 * S18).
 *
 * Port preconditions (ports/motor.h: the value arrives already validated
 * by the core; an out-of-band width is a core defect, not something the
 * adapter may reinterpret): the rebased absolute widths must stay inside
 * the commanded [MOTOR_PWM_MIN_US, MOTOR_PWM_MAX_US] band — equivalently
 * each center offset in [-500, +500] — and with the relay open no motion
 * command may reach the port, so both offsets must be zero. Checked once
 * here so the sim and PSoC builds enforce the same contract; the adapters
 * keep their defensive saturation but carry no asserts. */
static void write_motor_outputs(int pwm_l, int pwm_r, int relay_on) {
    DBC_REQUIRE(16U, pwm_l >= MOTOR_PWM_MIN_US - MOTOR_PWM_CENTER_US &&
                         pwm_l <= MOTOR_PWM_MAX_US - MOTOR_PWM_CENTER_US &&
                         pwm_r >= MOTOR_PWM_MIN_US - MOTOR_PWM_CENTER_US &&
                         pwm_r <= MOTOR_PWM_MAX_US - MOTOR_PWM_CENTER_US);
    DBC_REQUIRE(17U, relay_on != 0 || (pwm_l == 0 && pwm_r == 0));
    motor_set_pwm(MOTOR_LEFT, (int16_t)(MOTOR_PWM_CENTER_US + pwm_l));
    motor_set_pwm(MOTOR_RIGHT, (int16_t)(MOTOR_PWM_CENTER_US + pwm_r));
    motor_set_relay(relay_on != 0U);
}

/* LVD safe-state hooks for the blocking NVM loops (nvmcore.h lvd hooks,
 * arlobot-thlj.3): the same action as the control-tick consumer below —
 * force IDLE and push the safe physical outputs synchronously. The
 * blocking operation is not aborted (relay-off does not tear the blob;
 * LVD is interrupt-not-reset, safety-v0 §2). The poll wrapper ignores
 * its user: the latch is a global port reading (ports/fault.h). */
static bool app_lvd_poll(void *user) {
    (void)user;
    return fault_lvd_event();
}

static void app_lvd_event(void *user) {
    arlo_app_t *app = (arlo_app_t *)user;
    arlo_modectl_force_idle(&app->modectl);
    write_motor_outputs(0, 0, 0);
}

/* System-class dispatcher (protocol §4, ADR-0033): RESET (0x08) and
 * NVM_ERASE (0x09). The session has already applied the pre-HELLO
 * (NOT_READY) and controlling-client (BUSY) gates and classifies both as
 * ACKED (§3.4), so a frame that reaches here gets exactly one response:
 * NACK(BAD_PAYLOAD) on a magic mismatch (no effect), or ACK then the
 * act. Deferral is structural (ADR-0034): a frame arriving mid-commit is
 * dispatched only when the blocking commit returns, in arrival order —
 * these handlers carry no deferral logic, and NACK(BUSY) is never
 * emitted here. The ACK must be fully drained before the act (C21):
 * link_write_all is the synchronous drain (the UART-drain analogue) — a
 * reboot that skipped it would discard the just-ACKed reply. The reset
 * itself is deferred to the adapter: set reboot_pending and let
 * arlo_app_step return; the adapter runs the physical reset and calls
 * arlo_app_boot() with the cause. */
static void handle_system_frame(arlo_app_t *app, const arlo_frame_t *frame) {
    if (frame->msg_id == ARLO_MSG_RESET) {
        arlo_reset_fields_t f;
        if (arlo_reset_decode(frame->body, frame->body_len, &f) != ARLO_OK ||
            f.magic != ARLO_RESET_MAGIC) {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        emit_ack(app, frame->msg_id, frame->seq);
        link_flush(); /* C21: the ACK is fully out before the act */
        app->reboot_pending = 1U;
        app->reboot_code = 0U; /* clean boot: §5 RESET-only latch clear */
        return;
    }
    /* NVM_ERASE (0x09): ACK → force IDLE → erase both regions → reboot
     * either way (ADR-0033). An erase failure is never NACK(NVM_ERROR) —
     * the ACK is already on the wire — it latches taxonomy code 6 at the
     * boot after the reboot (nvram §4, T18). */
    {
        arlo_nvm_erase_fields_t f;
        if (arlo_nvm_erase_decode(frame->body, frame->body_len, &f) != ARLO_OK ||
            f.magic != ARLO_NVM_ERASE_MAGIC) {
            emit_nack(app, frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        emit_ack(app, frame->msg_id, frame->seq);
        link_flush();
        arlo_modectl_force_idle(&app->modectl); /* motors safe before the blocker */
        /* force_idle only moves the FSM — push the IDLE outputs to the
         * ports now, synchronously (centered PWM, relay off: exactly
         * what an IDLE control tick would write), so the previous
         * PWM/relay cannot persist through the blocking erase until the
         * reboot (safety-v0 S18). */
        write_motor_outputs(0, 0, 0);
        /* Sanctioned blocker window (safety-v0 §4): same suspend
         * discipline as the commit sites — resume before any result
         * path. The erase feeds the WDT per row through the ops feed
         * hook (ADR-0031); an unfed erase still reboots, with the WDT
         * cause outranking the command cause (adapter-side). */
        arlo_safety_set_suspend(&app->safety, 1U);
        bool ok = arlo_nvm_erase_all(&app->nvm);
        arlo_safety_set_suspend(&app->safety, 0U);
        app->reboot_pending = 1U;
        app->reboot_code = ok ? 0U : ARLO_FAULT_NVM_ERASE_FAILED;
    }
}

/* Framing sink: hand each validated frame to the session. UNHANDLED means
 * a known command the session leaves to this dispatcher; unclaimed frames
 * are dropped (the link keeps flowing). RAW_MOTOR and PING
 * are the exceptions: the session consumes both (liveness accounting /
 * PONG, returns HANDLED) but modectl still owns the RAW watchdog
 * (§3.2: a valid PING feeds it alongside RAW_MOTOR; modectl re-validates
 * the PING body itself), so the sink routes both whenever the session
 * accepted the frame (READY; single-client, so the controlling-client
 * check is implicit). Pre-HELLO RAW_MOTOR is NACK'd by the session and
 * must not feed the watchdog.
 * Routing order for frames the session leaves UNHANDLED: FAULT_GET → the
 * FAULT push; config-class (0x4x) → handle_config_frame (protocol §4/§7
 * — that dispatcher owns the per-command CFG_* contract); calibration-
 * class (0x3x) → handle_cal_frame (protocol §6); system-class RESET /
 * NVM_ERASE → handle_system_frame (protocol §4); everything else → the
 * modectl command routing below.
 */
static void framing_frame_sink(void *user, const arlo_frame_t *frame) {
    arlo_app_t *app = user;
    /* Once a reboot is requested the link is dead until the boot
     * handshake: a trailing frame in the same read buffer must neither
     * execute nor respond before the reboot. Drop it silently (no NACK)
     * so the host's framing stays honest about the dead link. The reboot
     * frame itself is unaffected — its handler ran before the flag was
     * set — and frames dispatched earlier in the buffer already ran. The
     * arlo_app_step loop break stays as defense-in-depth for later reads. */
    if (app->reboot_pending != 0U) {
        return;
    }
    int raw_for_modectl = app->session.state == ARLO_SESSION_READY &&
                          (frame->msg_id == ARLO_MSG_RAW_MOTOR || frame->msg_id == ARLO_MSG_PING);
    arlo_session_result_t r =
        arlo_session_handle(&app->session, frame->msg_id, frame->seq, frame->body, frame->body_len);
    if (r == ARLO_SESSION_UNHANDLED || raw_for_modectl) {
        /* FAULT_GET (0x51): answered by the FAULT frame itself
         * (protocol §5.1 v0.2) — never ACKed, so the reply is the whole
         * response. */
        if (frame->msg_id == ARLO_MSG_FAULT_GET) {
            push_fault_frame(app);
            return;
        }
        /* Config-class (0x4x) commands are answered by the config
         * dispatcher before the modectl routing. */
        if ((frame->msg_id & 0xF0U) == 0x40U) {
            handle_config_frame(app, frame);
            return;
        }
        /* Calibration-class (0x3) commands are answered by the CAL
         * dispatcher before the modectl routing (protocol §6):
         * CAL_GET_TABLE / CAL_WRITE_TABLE / CAL_CLEAR. */
        if (frame->msg_id == ARLO_MSG_CAL_GET_TABLE || frame->msg_id == ARLO_MSG_CAL_WRITE_TABLE ||
            frame->msg_id == ARLO_MSG_CAL_CLEAR) {
            handle_cal_frame(app, frame);
            return;
        }
        /* System-class RESET / NVM_ERASE (0x08/0x09) are answered by the
         * system dispatcher before the modectl routing (protocol §4,
         * ADR-0033/0034). */
        if (frame->msg_id == ARLO_MSG_RESET || frame->msg_id == ARLO_MSG_NVM_ERASE) {
            handle_system_frame(app, frame);
            return;
        }
        /* Control-class (0x1) commands go through the mode gate; modectl
         * emits the single ACK/NACK through the shared tx sink. The §7
         * CMD_VEL non-finite guard lives in modectl: a NaN/inf payload is
         * NACK(BAD_PAYLOAD) there before the mode gate, the stored
         * command is untouched, cmd_age_ms is NOT refreshed (a
         * NaN-flooding host still times out at 2 s), and the dispatcher
         * counts only those rejects here (safety-v0 §7 C22: a
         * malformed-body BAD_PAYLOAD never bumps cmd_reject_count). */
        arlo_modectl_result_t mr = arlo_modectl_command(&app->modectl, frame->msg_id, frame->seq,
                                                        frame->body, frame->body_len);
        if (mr == ARLO_MODECTL_CONSUMED && frame->msg_id == ARLO_MSG_ESTOP) {
            /* ESTOP safe outputs (safety-v0 §8, arlobot-thlj.4): the ACK
             * is already on the wire (modectl emits it before applying
             * the effect and the sink is the synchronous drain), and
             * exit_to_idle has moved the FSM — but the physical ports
             * still hold the previous tick's PWM/relay until the next
             * control tick. Push the safe outputs now, in the same step
             * the frame is consumed, so sustained inbound traffic cannot
             * keep stale motion applied past the ESTOP (the same
             * synchronous pattern as the NVM_ERASE and LVD safe-state
             * sites; the app is the sole owner of the motor ports). */
            write_motor_outputs(0, 0, 0);
        }
        if (mr == ARLO_MODECTL_REJECTED &&
            arlo_modectl_reject_reason(&app->modectl) == ARLO_MODECTL_REJECT_NONFINITE) {
            arlo_safety_cmd_reject(&app->safety);
        } else if (mr == ARLO_MODECTL_ACCEPTED && frame->msg_id == ARLO_MSG_CMD_VEL) {
            arlo_cmd_vel_fields_t cv;
            if (arlo_cmd_vel_decode(frame->body, frame->body_len, &cv) == ARLO_OK) {
                arlo_pid_set_target(&app->pid, cv.v_m_s, cv.w_rad_s);
            }
        } else if (mr == ARLO_MODECTL_ACCEPTED &&
                   (frame->msg_id == ARLO_MSG_ODOM_CLEAR || frame->msg_id == ARLO_MSG_ENC_CLEAR)) {
            /* §4.1(1) clear effects, applied only after the §5.2 mode
             * gate ACCEPTED the command (the ACK is already on the wire —
             * modectl emits it before returning, the same ACK-before-act
             * pattern as ESTOP above). A clear NACK'd in IDLE never gets
             * here, so a rejected command leaves every observable
             * untouched. The two clears are independent:
             * ODOM_CLEAR zeroes the pose (x, y, theta, v, w) and keeps all
             * counters; ENC_CLEAR is one atomic reset of the whole encoder
             * chain — physical port counts, the loop's last-read mirror
             * and wrap-safe baselines, the virtual counts and their
             * fractional accumulators, and the odometer's dN baseline —
             * so the next tick's delta restarts at zero instead of
             * injecting a fake step from the stale baseline; the pose is
             * preserved. */
            if (frame->msg_id == ARLO_MSG_ODOM_CLEAR) {
                arlo_odom_clear_pose(&app->session.odom);
            } else {
                encoder_clear(ENCODER_LEFT);
                encoder_clear(ENCODER_RIGHT);
                app->enc_l = 0;
                app->enc_r = 0;
                app->prev_enc_l = 0;
                app->prev_enc_r = 0;
                app->virt_enc_l = 0;
                app->virt_enc_r = 0;
                app->odom_acc_l = 0.0f;
                app->odom_acc_r = 0.0f;
                arlo_odom_clear_counters(&app->session.odom);
            }
        }
    }
}

/* §2.2 repeated-HELLO handover hook: flush the framing reader's partial
 * frame (the integrator wrapper session.h expects). */
static void decoder_flush_hook(void *user) {
    arlo_framing_flush((arlo_framing_t *)user);
}

/* §2.2 repeated-HELLO handover hook: force IDLE (zero PWM, relay off)
 * through the mode controller — the same forced-IDLE path as the RAW
 * watchdog (§3.2, safety-v0 §4). */
static void handover_force_idle_hook(void *user) {
    arlo_modectl_force_idle((arlo_modectl_t *)user);
}

/* PID mode-exit hook (pid.h: the integrator resets the pipeline on exit;
 * covers timeout auto-exit, ESTOP, and manual SET_MODE). */
static void mode_exit_hook(void *user, uint8_t mode) {
    arlo_app_t *app = user;
    if (mode == ARLO_MODE_PID) {
        arlo_pid_reset(&app->pid);
    }
}
/* Emit one STATUS telemetry frame (protocol §5.1) through the shared tx
 * sink. The loop streams STATUS at telem.status_hz while READY (0 = off,
 * same rate gate as the ODOM / ENCODERS / SAMPLE streams below; protocol
 * §4, telem_due). */
static void emit_status(arlo_app_t *app, uint32_t now) {
    arlo_status_fields_t st;
    uint8_t body[ARLO_STATUS_BODY_BYTES];
    size_t blen = 0;
    uint16_t flags = 0U;

    memset(&st, 0, sizeof st);
    if (app->modectl.estop_latched) {
        flags |= ARLO_STATUS_ESTOP_LATCHED;
    }
    if (app->modectl.cmd_timeout_active) {
        flags |= ARLO_STATUS_CMD_TIMEOUT_ACTIVE;
    }
    if (app->modectl.relay_on) {
        flags |= ARLO_STATUS_MOTOR_RELAY_ON;
    }
    if (app->modectl.mode == ARLO_MODE_PID) {
        flags |= ARLO_STATUS_PID_ENABLED;
    }
    if (app->safety.latched_mask != 0U) {
        flags |= ARLO_STATUS_FW_FAULT; /* bit9 (v0.2): any latched fault */
    }
    if (arlo_nvm_nvm_error(&app->nvm)) {
        flags |= ARLO_STATUS_NVM_ERROR; /* bit3 (nvram §10): blob-fault OR */
    }
    /* STATUS.resynced (bit8, §1.3/§5.1): at least one framing-reader
     * resync happened since the previous STATUS frame; cleared by being
     * reported (ruling 2026-12-30, spec §5.1 note). */
    if (app->reader.resync_count != app->status_resync_last) {
        flags |= ARLO_STATUS_RESYNCED;
        app->status_resync_last = app->reader.resync_count;
    }
    st.mode = app->modectl.mode;
    st.flags = flags;
    st.cmd_age_ms =
        app->modectl.pid_cmd_active ? (uint16_t)(now - app->modectl.pid_last_cmd_ms) : 0xFFFFU;
    st.v_cmd = app->pid.v_cmd;
    st.w_cmd = app->pid.w_cmd;
    st.v_meas = 0.5f * (app->meas_l + app->meas_r);
    st.w_meas = (app->meas_r - app->meas_l) / app->odom_params.L;
    st.uptime_ms = app->uptime_ms;
    st.packet_number = ++app->status_pkt;
    /* STATUS.resync_count (§5.1: "decoder resync events since boot"):
     * the framing reader's real §1.3 counter. The wire field is u16, so
     * the u32 counter is reported modulo 2^16 — an accepted truncation
     * for a diagnostic counter (spec §5.1 note, 2026-12-30). */
    st.resync_count = (uint16_t)app->reader.resync_count;

    if (arlo_status_encode(&st, body, sizeof body, &blen) != ARLO_OK) {
        return;
    }
    EMIT(app, ARLO_MSG_STATUS, body, blen);
}

/* Telemetry rate gate (protocol §4): a telem.* rate of hz frames/s fed by
 * the 50 Hz tick emits when the rate accumulator crosses one tick's
 * budget, and the OVERSHOOT carries into the next tick (hz <= 0 = off).
 * The remainder carry makes non-divisor rates average the configured
 * rate: 30 Hz emits on a 2,2,1-tick pattern (30 frames per 50 ticks),
 * not the 25 Hz a zeroed accumulator would produce. hz above the tick
 * rate emits every tick (the tick is the effective ceiling); the
 * accumulator is clamped at one tick's budget so the above-tick surplus
 * cannot grow without bound. */
static int telem_due(float *acc, float hz) {
    const float tick_hz = (float)(1000U / ARLO_APP_TICK_MS);
    if (hz <= 0.0f) {
        return 0;
    }
    *acc += hz;
    if (*acc >= tick_hz) {
        *acc -= tick_hz;
        if (*acc > tick_hz) {
            *acc = tick_hz;
        }
        return 1;
    }
    return 0;
}

/* Round-half-away float -> i32 (the ENCODERS cps fields are integers). */
static int32_t cps_round(float cps) {
    return (int32_t)(cps >= 0.0f ? cps + 0.5f : cps - 0.5f);
}

/* Emit one ENCODERS telemetry frame (protocol §4 0x22): the encoder
 * counts + the sanitized measured cps (safety §6: what the PID and the
 * odometer actually act on). */
static void emit_encoders(arlo_app_t *app) {
    arlo_encoders_fields_t f;
    uint8_t body[ARLO_ENCODERS_BODY_BYTES];
    size_t n = 0;
    f.enc_l = app->enc_l;
    f.enc_r = app->enc_r;
    f.cps_l = app->meas_cps_l;
    f.cps_r = app->meas_cps_r;
    f.t_ms = app->uptime_ms;
    if (arlo_encoders_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        EMIT(app, ARLO_MSG_ENCODERS, body, n);
    }
}

/* Clamp an integer to the i16 SAMPLE field domain (defensive: the fields
 * are physically bounded — ±500 µs PWM, a few thousand cps — but config
 * is f32 and the encoder must not silently truncate). */
static int16_t i16_clamp(int32_t v) {
    if (v > 32767) {
        return 32767;
    }
    if (v < -32768) {
        return -32768;
    }
    return (int16_t)v;
}

/* Emit one SAMPLE telemetry frame (protocol §4 0x23): the PWM actually
 * applied this tick, the sanitized measured cps, and the PID wheel
 * setpoints (already wheel cps). This is the
 * high-rate stream the tuning capture consumes; the 20 ms tick caps
 * the effective rate at 50 Hz even when telem.sample_hz asks for more
 * (telem_due emits every tick above the tick rate). */
static void emit_sample(arlo_app_t *app, int pwm_l_us, int pwm_r_us) {
    arlo_sample_fields_t f;
    uint8_t body[ARLO_SAMPLE_BODY_BYTES];
    size_t n = 0;
    f.t_ms = app->uptime_ms;
    f.pwm_l_us = i16_clamp(pwm_l_us);
    f.pwm_r_us = i16_clamp(pwm_r_us);
    f.cps_l = i16_clamp(app->meas_cps_l);
    f.cps_r = i16_clamp(app->meas_cps_r);
    if (app->modectl.relay_on && app->modectl.mode == ARLO_MODE_PID) {
        /* tgt_cps keeps reporting the wheel setpoint (the accel-ramped
         * target), not the feedforward sum setpoint+trim: the table-as-
         * feedforward stage (arlobot-tfc4.10) sits after the PID and does
         * not change what tgt_cps means (§4 0x23). */
        f.tgt_cps_l = i16_clamp(cps_round(app->pid.left.setpoint));
        f.tgt_cps_r = i16_clamp(cps_round(app->pid.right.setpoint));
    } else {
        f.tgt_cps_l = 0;
        f.tgt_cps_r = 0;
    }
    if (arlo_sample_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        EMIT(app, ARLO_MSG_SAMPLE, body, n);
    }
}

/* Emit one ODOM telemetry frame (protocol §4 0x21): the session
 * integrator's pose + instantaneous v/w + the encoder counts. */
static void emit_odom(arlo_app_t *app) {
    arlo_odom_fields_t f;
    uint8_t body[ARLO_ODOM_BODY_BYTES];
    size_t n = 0;
    f.x = app->session.odom.x;
    f.y = app->session.odom.y;
    f.theta = app->session.odom.theta;
    f.v = app->session.odom.v;
    f.w = app->session.odom.w;
    f.enc_l = app->enc_l;
    f.enc_r = app->enc_r;
    f.t_ms = app->uptime_ms;
    if (arlo_odom_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        EMIT(app, ARLO_MSG_ODOM, body, n);
    }
}

/* The 20 ms control tick (repo-plan §7): modectl watchdogs (RAW 200 ms,
 * CMD_VEL 2 s + ramp seam), the safety monitor tick, the PID/accel-limiter
 * update, the actuator outputs (motor_set_pwm pair + relay — the sim's
 * plant steps behind the port adapter), the encoder read + sanity
 * sanitize, the session odometer, the WDT feed, and the telem-key-gated
 * STATUS / ODOM / ENCODERS / SAMPLE streams (protocol §4:
 * telem.status_hz / telem.odom_hz / telem.enc_hz / telem.sample_hz,
 * 0 = off).
 * The applied PWM follows the mode: PID wheel outputs in PID, the
 * RAW outputs in RAW, zero otherwise; the relay and the settle hold gate
 * both (safety-v0 §3). */
void arlo_app_control_tick(arlo_app_t *app) {
    uint32_t now = time_ms();
    int pwm_l = 0;
    int pwm_r = 0;
    float telem_hz;

    arlo_modectl_tick(&app->modectl, now);
    /* Low-voltage response (safety-v0 §2, arlobot-thlj.3): a true
     * fault_lvd_event() forces IDLE and pushes the safe physical outputs
     * synchronously — before this tick's normal write-out — so the relay
     * drops in the same tick the event is seen. Interim poll semantics:
     * the PSoC adapter polls the sticky DLVI latch (ports/fault.h), so
     * detection latency is bounded to one 20 ms tick and no event is
     * missed between polls (the bit persists until read); arlobot-437s
     * replaces the poll with the literal interrupt latch, and this
     * consumer stays as-is either way. The blocking commit/erase loops
     * poll the same port at their inter-row sites (nvmcore.h lvd hooks,
     * wired in boot_core), so no blocking window delays the drop past
     * one row. */
    if (fault_lvd_event()) {
        arlo_modectl_force_idle(&app->modectl);
        write_motor_outputs(0, 0, 0);
    }
    arlo_safety_tick(&app->safety, now); /* §4 loop-health feed (wall clock) */
    /* Runtime-fault response (safety-v0 §5, arlobot-thlj.4): mirror a
     * newly latched fault into modectl BEFORE this tick's PWM
     * computation/write-out, so the tick in which the fault latches
     * pushes the safe physical outputs (centered PWM, relay off) instead
     * of stale motion — force IDLE drops relay_on here, and the shared
     * write-out below lands the zeros in the same tick (the same
     * synchronous pattern as the LVD consumer above). Encoder faults
     * latch later in this tick, at the encoder sample below, and take
     * this mirror on the next tick as before. */
    if (app->safety.latched_mask != 0U && !app->modectl.fw_fault) {
        arlo_modectl_set_fw_fault(&app->modectl, 1U);
        arlo_modectl_force_idle(&app->modectl);
    }
    arlo_pid_update(&app->pid, (float)app->meas_cps_l, (float)app->meas_cps_r);
    if (app->modectl.relay_on && !app->modectl.settle_hold) {
        if (app->modectl.mode == ARLO_MODE_PID) {
            /* Final commanded-cps -> PWM stage (cal-capture §1):
             * table-as-feedforward with a clamped PID trim — see
             * pid_feedforward_pwm and ARLO_PID_TRIM_BAND_CPS above. */
            pwm_l = pid_feedforward_pwm(&app->cal_l, app->pid.left.setpoint, app->pid.left.out_cps);
            pwm_r =
                pid_feedforward_pwm(&app->cal_r, app->pid.right.setpoint, app->pid.right.out_cps);
        } else if (app->modectl.mode == ARLO_MODE_RAW) {
            pwm_l = (int)app->modectl.pwm_l_us;
            pwm_r = (int)app->modectl.pwm_r_us;
        }
    }
    /* Actuator outputs (ports/motor.h): the modectl offsets rebased on
     * the center, and the relay mirroring the FSM's observable output
     * (the shared write-out, see write_motor_outputs). */
    write_motor_outputs(pwm_l, pwm_r, app->modectl.relay_on);

    app->enc_l = encoder_get_counts(ENCODER_LEFT);
    app->enc_r = encoder_get_counts(ENCODER_RIGHT);
    /* Encoder path (safety-v0 §6): the per-tick count deltas
     * (wrap-safe two's-complement rule) go through the monitor's sanity
     * check, and the returned cps — the substituted previous rate on an
     * implausible sample — feeds the PID feedback and the odometer. With
     * plausible samples the cps is exactly delta*1000/tick, so the
     * odometer's virtual counts track the raw counts bit-exactly. */
    {
        int32_t dl = (int32_t)((uint32_t)app->enc_l - (uint32_t)app->prev_enc_l);
        int32_t dr = (int32_t)((uint32_t)app->enc_r - (uint32_t)app->prev_enc_r);
        int32_t cps_l;
        int32_t cps_r;
        int32_t nl;
        int32_t nr;
        app->prev_enc_l = app->enc_l;
        app->prev_enc_r = app->enc_r;
        cps_l = arlo_safety_enc_sample(&app->safety, ARLO_SAFETY_WHEEL_LEFT, dl, ARLO_APP_TICK_MS);
        cps_r = arlo_safety_enc_sample(&app->safety, ARLO_SAFETY_WHEEL_RIGHT, dr, ARLO_APP_TICK_MS);
        app->meas_cps_l = cps_l;
        app->meas_cps_r = cps_r;
        app->meas_l = (float)cps_l * APP_TWO_PI / app->odom_params.cpr * app->odom_params.r;
        app->meas_r = (float)cps_r * APP_TWO_PI / app->odom_params.cpr * app->odom_params.r;
        app->odom_acc_l += (float)cps_l * (float)ARLO_APP_TICK_MS / 1000.0f;
        app->odom_acc_r += (float)cps_r * (float)ARLO_APP_TICK_MS / 1000.0f;
        nl = (int32_t)app->odom_acc_l; /* trunc toward zero, as the plant does */
        nr = (int32_t)app->odom_acc_r;
        app->odom_acc_l -= (float)nl;
        app->odom_acc_r -= (float)nr;
        /* §4.1 two's-complement wrap convention, same unsigned-cast
         * accumulation as the delta rule above: avoids signed-overflow UB
         * while staying bit-identical on two's-complement targets. */
        app->virt_enc_l = (int32_t)((uint32_t)app->virt_enc_l + (uint32_t)nl);
        app->virt_enc_r = (int32_t)((uint32_t)app->virt_enc_r + (uint32_t)nr);
    }
    arlo_odom_update(&app->session.odom, app->virt_enc_l, app->virt_enc_r);
    /* Event-driven FAULT push (protocol §5.1 v0.2): exactly one frame per
     * mask change (set or clear), never ACKed, no periodic stream. The
     * latched-fault → force-IDLE mirror moved earlier in the tick
     * (arlobot-thlj.4) so the latching tick already writes safe outputs. */
    if (arlo_safety_take_mask_changed(&app->safety)) {
        push_fault_frame(app);
    }
    fault_wdt_feed();
    app->uptime_ms += ARLO_APP_TICK_MS;
    if (app->session.state == ARLO_SESSION_READY) {
        if (arlo_config_get(&app->cfg, ARLO_CFG_TELEM_STATUS_HZ, &telem_hz) == ARLO_CFG_OK &&
            telem_due(&app->telem_status_acc, telem_hz)) {
            emit_status(app, now);
        }
        if (arlo_config_get(&app->cfg, ARLO_CFG_TELEM_ODOM_HZ, &telem_hz) == ARLO_CFG_OK &&
            telem_due(&app->telem_odom_acc, telem_hz)) {
            emit_odom(app);
        }
        if (arlo_config_get(&app->cfg, ARLO_CFG_TELEM_ENC_HZ, &telem_hz) == ARLO_CFG_OK &&
            telem_due(&app->telem_enc_acc, telem_hz)) {
            emit_encoders(app);
        }
        if (arlo_config_get(&app->cfg, ARLO_CFG_TELEM_SAMPLE_HZ, &telem_hz) == ARLO_CFG_OK &&
            telem_due(&app->telem_sample_acc, telem_hz)) {
            emit_sample(app, pwm_l, pwm_r);
        }
    }
}
/* --- Boot sequence and public API -------------------------------------- */

/* The boot sequence proper (safety-v0 §3 boot table): re-init the mode FSM
 * (watchdog clocks, tx sink, PID ramp seam), the PID, the config store
 * (ROM defaults), re-boot NVRAM over the bound ops (RAM cal image,
 * persisted config, and the blob-fault gate all re-derive from the medium
 * exactly like a cold boot, nvram §5/§10), re-init the session identity +
 * handover hooks and the odometer, re-clear the encoders (the sim's port
 * re-inits its plant), zero the loop's measurement/telemetry ledger, and
 * run the boot-cause handling (§2/§5): a nonzero taxonomy code latches
 * active+latched at boot, mirrors into modectl so the rebooted app stays
 * IDLE-blocked, and pushes one FAULT frame while the link is still open
 * (§3: report before the adapter severs it); a clean boot runs the §5
 * RESET-only recovery primitive instead. status_pkt deliberately
 * persists (the sim's historical boot table). */
static void boot_core(arlo_app_t *app, uint16_t boot_code) {
    arlo_session_init_t id;
    size_t gi;

    arlo_modectl_init(&app->modectl, app_tx_sink, app);
    arlo_modectl_set_mode_hooks(&app->modectl, NULL, NULL, mode_exit_hook, app);
    arlo_modectl_set_ramp_to_zero(&app->modectl, arlo_pid_modectl_ramp_fn, &app->pid);
    /* Prime the modectl tick clock: the wall clock is not 0 at boot, and a
     * command handled before the first tick would otherwise stamp its
     * watchdogs against last_tick_ms == 0 and expire instantly. */
    arlo_modectl_tick(&app->modectl, time_ms());
    arlo_pid_init(&app->pid, &app->pid_params, &app->pid_limits);
    arlo_config_init(&app->cfg); /* boot table: ROM defaults (§7) */

    arlo_nvm_init(&app->nvm, app->nvm_ops); /* NULL ops: ports/nvm.h globals */
    /* LVD wiring (arlobot-thlj.3): the blocking commit/erase loops poll
     * the low-voltage port at their inter-row sites and run this app's
     * safe-state action on a true poll (nvmcore.h lvd hooks), so a droop
     * during a blocking operation still drops the relay immediately.
     * lvd_poll: keep an adapter-provided poll when the ops table brought
     * one (the default binding already polls fault_lvd_event); otherwise
     * bind the app's own poll so every composition — sim custom ops
     * included — gets detection. lvd_event is always the app's: only the
     * app owns the motor outputs. */
    if (app->nvm.ops.lvd_poll == NULL) {
        app->nvm.ops.lvd_poll = app_lvd_poll;
    }
    app->nvm.ops.lvd_event = app_lvd_event;
    app->nvm.ops.lvd_user = app;
    arlo_nvm_boot(&app->nvm);
    memcpy(app->cal_body, arlo_nvm_cal_image(&app->nvm), sizeof app->cal_body);
    caltabs_reload(app); /* persisted table (or identity fallback) drives this boot */
    /* Persisted config wins over the ROM defaults when a VALID blob was
     * found at boot (§10 CFG_LOAD semantics, applied at boot); FACTORY/
     * INVALID leave the defaults in place. */
    (void)arlo_nvm_cfg_load(&app->nvm, &app->cfg);
    /* The reloaded store reaches the live consumers at boot (and on every
     * simulated reboot), so the live PID/odometry always match CFG_GET.
     * Only values that differ from the ROM default are pushed: the blob
     * carries all 19 keys, and a default-valued entry is indistinguishable
     * from "never configured" — pushing those would overwrite the adapter
     * seeds with table noise. The sim plant deliberately seeds PID gains
     * and kinematics that differ from the protocol defaults (see the sim
     * adapter), so an operator-set value survives the reboot while an
     * untouched seed does not get clobbered by the store's defaults. The
     * documented blind spot: a value explicitly set to exactly the ROM
     * default keeps the adapter seed at boot (CFG_SET/CFG_CLEAR/CFG_LOAD
     * still apply it live at runtime). */
    apply_config_to_pid(app, 1, 0U);
    apply_config_to_odom(app, 1, 0U);

    /* caps bit1 (CAL_TABLES_PRESENT) derives from the PROCESS-boot nvm
     * boot and stays fixed for the process lifetime: §10 defines it per
     * boot, but the session identity is fixed at init, and the sim's
     * historical behavior kept the process-boot value across simulated
     * reboots (the caps_valid flag is set once, at arlo_app_init's boot). */
    if (!app->caps_valid) {
        if (arlo_nvm_cal_tables_present(&app->nvm)) {
            app->caps |= (uint16_t)ARLO_CAP_CAL_TABLES_PRESENT;
        }
        app->caps_valid = 1U;
    }

    memset(&id, 0, sizeof id);
    id.board_id = app->board_id;
    id.fw_major = app->fw_major;
    id.fw_minor = app->fw_minor;
    id.fw_patch = app->fw_patch;
    id.caps = app->caps;
    id.max_sample_hz = app->max_sample_hz;
    /* git_hash is a fixed 8-byte field; the adapter's string is copied
     * byte-wise and zero-padded (never reads past its NUL). */
    for (gi = 0; gi < 7U && app->git_hash[gi] != '\0'; gi++) {
        id.git_hash[gi] = app->git_hash[gi];
    }
    for (; gi < 8U; gi++) {
        id.git_hash[gi] = '\0';
    }
    id.build_date = app->build_date;

    arlo_session_init(&app->session, &id, app_tx_sink, app);
    arlo_session_set_handover_hooks(&app->session, decoder_flush_hook, &app->reader,
                                    handover_force_idle_hook, &app->modectl);
    /* The session owns the odometer integrator; re-init it with the
     * adapter kinematics after the session_init memset (which zeroes the
     * embedded odom params — a division-by-zero source the sim's
     * historical boot path left latent). */
    arlo_odom_init(&app->session.odom, &app->odom_params);
    arlo_framing_init(&app->reader, framing_frame_sink, app);

    /* Plant + telemetry state back to the boot standstill (§3): the
     * encoder clears go through the port (the sim's port re-inits its
     * plant), then the loop's own ledger is zeroed. */
    encoder_clear(ENCODER_LEFT);
    encoder_clear(ENCODER_RIGHT);
    app->meas_l = 0.0f;
    app->meas_r = 0.0f;
    app->meas_cps_l = 0;
    app->meas_cps_r = 0;
    app->enc_l = 0;
    app->enc_r = 0;
    app->prev_enc_l = 0;
    app->prev_enc_r = 0;
    app->virt_enc_l = 0;
    app->virt_enc_r = 0;
    app->odom_acc_l = 0.0f;
    app->odom_acc_r = 0.0f;
    app->telem_status_acc = 0.0f;
    app->telem_odom_acc = 0.0f;
    app->telem_enc_acc = 0.0f;
    app->telem_sample_acc = 0.0f;
    app->status_resync_last = 0U; /* the reader re-inits above: count is since-boot */
    app->uptime_ms = 0U;

    /* Fresh boot: clean latches + counters, then the boot-cause handling
     * (§2/§5) mirrored into modectl so a fault-booted app stays
     * IDLE-blocked. A clean command boot instead runs the §5 recovery
     * primitive — the RESET-only latch clear (safety.h): init models the
     * .bss wipe of a real reset, arlo_safety_reset is the contract the
     * RESET command itself carries. */
    arlo_safety_init(&app->safety);
    if (boot_code != 0U) {
        arlo_safety_boot_latch(&app->safety, boot_code);
        arlo_modectl_set_fw_fault(&app->modectl, 1U);
    } else {
        arlo_safety_reset(&app->safety);
    }
    mirror_modectl_fault(app); /* re-derived blob gate after the reset */
    if (app->link_up != 0U && boot_code != 0U) {
        push_fault_frame(app); /* report on the wire before severing (§3) */
    }
    (void)arlo_safety_take_mask_changed(&app->safety); /* reported above */
    app->reboot_pending = 0U;
    app->reboot_code = 0U;
    app->tx_error = 0U;
    app->tx_drops = 0U;
    arlo_app_reprime_tick(app);
}

void arlo_app_init(arlo_app_t *app, const arlo_app_cfg_t *cfg) {
    /* Preconditions (app.h contract): the kinematics are a required
     * argument because the odometer divides by r, L and cpr every tick —
     * a zeroed or omitted struct silently produces inf/NaN poses. */
    DBC_REQUIRE(10U, app != NULL);
    DBC_REQUIRE(11U, cfg != NULL);
    DBC_REQUIRE(12U, cfg->odom_params != NULL);
    DBC_REQUIRE(13U, cfg->odom_params->r > 0.0f);
    DBC_REQUIRE(14U, cfg->odom_params->L > 0.0f);
    DBC_REQUIRE(15U, cfg->odom_params->cpr > 0.0f);
    memset(app, 0, sizeof *app);
    app->board_id = cfg->board_id;
    app->fw_major = cfg->fw_major;
    app->fw_minor = cfg->fw_minor;
    app->fw_patch = cfg->fw_patch;
    app->git_hash = cfg->git_hash != NULL ? cfg->git_hash : "";
    app->build_date = cfg->build_date;
    app->caps = cfg->caps;
    app->max_sample_hz = cfg->max_sample_hz;
    app->nvm_ops = cfg->nvm_ops;
    if (cfg->pid_params != NULL) {
        app->pid_params = *cfg->pid_params;
    }
    if (cfg->pid_limits != NULL) {
        app->pid_limits = *cfg->pid_limits;
    }
    app->odom_params = *cfg->odom_params;
    boot_core(app, 0U);
}

void arlo_app_boot(arlo_app_t *app, uint16_t boot_code) {
    boot_core(app, boot_code);
}

int arlo_app_step(arlo_app_t *app) {
    uint32_t now;
    unsigned reads = 0U;

    /* Drain the link (the adapter's poll says data is waiting; O_NONBLOCK
     * reads return 0 when the socket runs dry). Bounded (arlobot-4jd6.10):
     * at least one read happens (drain-first, so a due tick cannot starve
     * traffic), then the drain yields as soon as the control tick has
     * become due (wrap-safe compare, the same rule as the tick check
     * below) or after APP_DRAIN_MAX_READS reads — whichever comes first.
     * Buffered bytes stay dispatchable on the next pass in arrival order. */
    for (;;) {
        uint16_t n = link_read(s_rx, (uint16_t)APP_RX_MAX);
        if (n == 0U) {
            break;
        }
        arlo_framing_feed(&app->reader, s_rx, n, time_ms());
        if (app->reboot_pending != 0U) {
            break; /* C21: the ACK's bytes are already fully written */
        }
        reads++;
        now = time_ms();
        if ((int32_t)(now - app->next_tick) >= 0 || reads >= APP_DRAIN_MAX_READS) {
            break;
        }
    }
    if (app->reboot_pending != 0U) {
        return 1;
    }

    /* Control tick if due (fixed-dt: one tick per pass, overdue ticks are
     * dropped by the re-prime below, never burst-replayed — E4/B10). */
    now = time_ms();
    if ((int32_t)(now - app->next_tick) >= 0) {
        arlo_app_control_tick(app);
        app->next_tick += ARLO_APP_TICK_MS;
        now = time_ms();
        if ((int32_t)(now - app->next_tick) >= 0) {
            app->next_tick = now + ARLO_APP_TICK_MS; /* fell behind: skip missed ticks */
        }
    }
    link_flush();
    return 0;
}

uint32_t arlo_app_timeout_ms(const arlo_app_t *app) {
    int32_t until = (int32_t)(app->next_tick - time_ms());
    if (until < 1) {
        return 1U;
    }
    if (until > (int32_t)ARLO_APP_POLL_MAX_MS) {
        return ARLO_APP_POLL_MAX_MS;
    }
    return (uint32_t)until;
}

void arlo_app_reprime_tick(arlo_app_t *app) {
    app->next_tick = time_ms() + ARLO_APP_TICK_MS;
}

void arlo_app_link_up(arlo_app_t *app) {
    /* A newcomer starts on a clean decoder (partial bytes from the old
     * client, if any, are dropped); the HELLO gate itself is the
     * session's (§2.2). */
    arlo_framing_flush(&app->reader);
    app->link_up = 1U;
}

void arlo_app_link_down(arlo_app_t *app) {
    /* The link is gone: the session returns to UNSYNC so the tick stops
     * generating telemetry for a ghost client, and a newcomer must HELLO
     * again (§2). Odometer, plant, and fault state deliberately persist —
     * a link drop is not a reboot. */
    app->session.state = ARLO_SESSION_UNSYNC;
    app->session.pending_valid = 0U;
    arlo_framing_flush(&app->reader);
    app->link_up = 0U;
}

int arlo_app_take_reboot(arlo_app_t *app, uint16_t *code) {
    if (app->reboot_pending == 0U) {
        return 0;
    }
    if (code != NULL) {
        *code = app->reboot_code;
    }
    app->reboot_pending = 0U;
    return 1;
}

int arlo_app_take_tx_error(arlo_app_t *app) {
    unsigned e = app->tx_error;
    app->tx_error = 0U;
    return e != 0U;
}

uint32_t arlo_app_tx_drop_count(const arlo_app_t *app) {
    return app->tx_drops;
}
