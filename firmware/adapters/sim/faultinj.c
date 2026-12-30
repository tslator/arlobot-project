/* faultinj.c — sim fault-injection implementation (the model contract is
 * in faultinj.h). Everything here is compiled
 * only under -DARLO_FAULT_INJECTION=1: the default arlobot_sim target does
 * not list this source at all, so the default binary is symbol-free of the
 * hooks (gated by the CTest faultinj_symbol_check).
 *
 * Determinism: the schedule comes from a plain integer LCG with the glibc
 * constants (multiplier 1103515245, increment 12345, mod 2^32) — no libm,
 * no RNG, no wall-clock input. Same seed => same wheel/start/duration =>
 * bit-identical plant replays (cal-capture §10 fault case). */
#ifdef ARLO_FAULT_INJECTION

#define _POSIX_C_SOURCE 200809L /* clock_gettime for the loop-timing block */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "faultinj.h"

/* LCG state advance (glibc rand constants; wraps mod 2^32 by design). */
static uint32_t fi_lcg_next(uint32_t *state) {
    *state = (*state) * 1103515245u + 12345u;
    return *state;
}

typedef struct fi_state {
    int armed;         /* 0 = injection disabled */
    int wheel;         /* 0 = left, 1 = right */
    uint32_t start_ms; /* stall window start, boot-relative ms */
    uint32_t duration_ms;
    uint32_t trigger_cps; /* 0 = boot-relative start, otherwise pending threshold */
    int stalled;          /* currently inside the window (edge tracking) */
    int32_t last_enc;     /* stalled wheel's count at the previous tick end */
    int32_t frozen_enc;   /* encoder count held during the stall */
} fi_state_t;

static fi_state_t g_fi;
static int g_env_checked; /* the hook self-arms from env once per process */

void arlo_faultinj_arm(uint32_t seed, uint32_t start_ms_override) {
    uint32_t state = seed;
    uint32_t a = fi_lcg_next(&state);
    uint32_t b = fi_lcg_next(&state);
    uint32_t c = fi_lcg_next(&state);

    g_fi.armed = 1;
    g_fi.wheel = (int)(a % 2u);
    g_fi.start_ms = start_ms_override != 0u ? start_ms_override : 500u + (b % 2001u);
    g_fi.duration_ms = 200u + (c % 801u);
    g_fi.trigger_cps = 0u;
    g_fi.stalled = 0;
    g_fi.frozen_enc = 0;
    g_fi.last_enc = 0;
}

void arlo_faultinj_disarm(void) {
    g_fi.armed = 0;
    g_fi.stalled = 0;
}

void arlo_faultinj_schedule(int *wheel_out, uint32_t *start_ms_out, uint32_t *duration_ms_out) {
    if (wheel_out != NULL) {
        *wheel_out = g_fi.wheel;
    }
    if (start_ms_out != NULL) {
        *start_ms_out = g_fi.start_ms;
    }
    if (duration_ms_out != NULL) {
        *duration_ms_out = g_fi.duration_ms;
    }
}

/* Strict decimal env parse shared by the seed and the start override.
 * Returns 1 and *out on a clean unsigned value in [lo, hi]; 0 otherwise. */
static int fi_parse_env(const char *name, const char *value, unsigned long lo, unsigned long hi,
                        unsigned long *out) {
    char *end = NULL;
    unsigned long v;
    errno = 0;
    v = strtoul(value, &end, 10);
    if (end == value || *end != '\0' || errno == ERANGE || v < lo || v > hi) {
        fprintf(stderr, "arlobot_sim: fault injection: ignoring %s='%s' (want %lu..%lu)\n", name,
                value, lo, hi);
        return 0;
    }
    *out = v;
    return 1;
}

/* Plant-stall-only env pins: ARLO_SIM_STALL_START_MS
 * (0..10000 ms, boot-relative) and ARLO_SIM_STALL_DURATION_MS (0..5000 ms)
 * override the seed-derived stall window when set, WITHOUT arming the S5
 * superloop hang (that stays gated solely on ARLO_SIM_STALL_AFTER_MS in
 * main.c). Unset or empty = no pin, so the seed envelope stays byte-
 * identical. Returns -1 for invalid pins or conflicting start and trigger.
 * A pinned start of 0 is a real pin (stall from boot), unlike the
 * start_ms_override==0 sentinel on arlo_faultinj_arm(). The optional
 * trigger starts the window when the selected wheel reaches its threshold. */
static int fi_parse_stall_pins(uint32_t *start_out, uint32_t *dur_out, uint32_t *trigger_out,
                               int *pin_start, int *pin_dur) {
    const char *start_env = getenv("ARLO_SIM_STALL_START_MS");
    const char *dur_env = getenv("ARLO_SIM_STALL_DURATION_MS");
    const char *trigger_env = getenv("ARLO_SIM_STALL_TRIGGER_CPS");
    unsigned long v;

    *pin_start = 0;
    *pin_dur = 0;
    *start_out = 0u;
    *dur_out = 0u;
    *trigger_out = 0u;
    if (start_env != NULL && start_env[0] != '\0') {
        if (!fi_parse_env("ARLO_SIM_STALL_START_MS", start_env, 0UL, 10000UL, &v)) {
            return -1;
        }
        *pin_start = 1;
        *start_out = (uint32_t)v;
    }
    if (dur_env != NULL && dur_env[0] != '\0') {
        if (!fi_parse_env("ARLO_SIM_STALL_DURATION_MS", dur_env, 0UL, 5000UL, &v)) {
            return -1;
        }
        *pin_dur = 1;
        *dur_out = (uint32_t)v;
    }
    if (trigger_env != NULL && trigger_env[0] != '\0') {
        if (*pin_start) {
            fprintf(stderr,
                    "arlobot_sim: fault injection: stall start and trigger are exclusive\n");
            return -1;
        }
        if (!fi_parse_env("ARLO_SIM_STALL_TRIGGER_CPS", trigger_env, 1UL, 8000UL, &v)) {
            return -1;
        }
        *trigger_out = (uint32_t)v;
    }
    return 0;
}

int arlo_faultinj_stall_pin_check(void) {
    uint32_t start, dur, trigger;
    int pin_start, pin_dur;

    return fi_parse_stall_pins(&start, &dur, &trigger, &pin_start, &pin_dur);
}

/* Arm from the environment (S5 precedent in main.c). ARLO_SIM_STALL_SEED
 * arms the plant stall; ARLO_SIM_STALL_AFTER_MS, when set, pins the plant
 * stall start (it still arms the S5 superloop hang independently — see
 * faultinj.h). The plant-stall-only pins (ARLO_SIM_STALL_START_MS /
 * ARLO_SIM_STALL_DURATION_MS) override the seed/AFTER window and never
 * arm S5. The motion trigger substitutes for the boot-relative start.
 * Unset seed = injection stays off. Returns -1
 * when a pin var is invalid (startup check already refused boot; stay
 * disarmed), 0 otherwise. */
static int fi_arm_from_env(void) {
    const char *seed_env = getenv("ARLO_SIM_STALL_SEED");
    unsigned long seed = 0;
    unsigned long start_override = 0;
    const char *after_env;
    uint32_t pin_start, pin_dur, trigger;
    int pin_start_set, pin_dur_set;

    if (seed_env == NULL || seed_env[0] == '\0') {
        return 0;
    }
    if (!fi_parse_env("ARLO_SIM_STALL_SEED", seed_env, 0UL, 0xFFFFFFFFUL, &seed)) {
        return 0;
    }
    if (fi_parse_stall_pins(&pin_start, &pin_dur, &trigger, &pin_start_set, &pin_dur_set) != 0) {
        return -1;
    }
    after_env = getenv("ARLO_SIM_STALL_AFTER_MS");
    if (after_env != NULL && after_env[0] != '\0') {
        (void)fi_parse_env("ARLO_SIM_STALL_AFTER_MS", after_env, 1UL, 60000UL, &start_override);
    }
    arlo_faultinj_arm((uint32_t)seed, (uint32_t)start_override);
    if (pin_start_set) {
        g_fi.start_ms = pin_start; /* explicit pin beats seed/AFTER start */
    }
    if (pin_dur_set) {
        g_fi.duration_ms = pin_dur;
    }
    g_fi.trigger_cps = trigger;
    if (trigger != 0u) {
        fprintf(stderr,
                "arlobot_sim: fault injection armed — seed %lu: %s wheel stalls at %u cps "
                "for %u ms\n",
                seed, g_fi.wheel == 0 ? "left" : "right", (unsigned)trigger,
                (unsigned)g_fi.duration_ms);
        return 0;
    }
    fprintf(stderr,
            "arlobot_sim: fault injection armed — seed %lu: %s wheel stalls at %u ms for %u ms\n",
            seed, g_fi.wheel == 0 ? "left" : "right", (unsigned)g_fi.start_ms,
            (unsigned)g_fi.duration_ms);
    return 0;
}

int arlo_faultinj_rearm_from_env(void) {
    g_env_checked = 1; /* keep the lazy self-arm from re-running later */
    arlo_faultinj_disarm();
    return fi_arm_from_env();
}

void arlo_faultinj_plant_hook(arlo_sim_plant_t *plant, uint32_t uptime_ms) {
    arlo_sim_plant_wheel_t *w;
    int in_window;

    if (plant == NULL) {
        return;
    }
    if (!g_env_checked) {
        g_env_checked = 1;
        (void)fi_arm_from_env();
    }
    if (!g_fi.armed) {
        return;
    }

    w = g_fi.wheel == 0 ? &plant->left : &plant->right;
    if (g_fi.trigger_cps != 0u) {
        if (w->cps < (float)g_fi.trigger_cps) {
            g_fi.last_enc = w->enc;
            return;
        }
        g_fi.start_ms = uptime_ms;
        g_fi.trigger_cps = 0u;
    }
    in_window = uptime_ms >= g_fi.start_ms && uptime_ms < g_fi.start_ms + g_fi.duration_ms;
    if (!in_window) {
        g_fi.stalled = 0;
        g_fi.last_enc = w->enc; /* count at this tick end (pre-window) */
        return;
    }
    if (!g_fi.stalled) {
        g_fi.stalled = 1;
        /* Pin to the count the wheel had at the last tick before the
         * window: the stall takes effect exactly at start_ms, so no
         * counts accrue inside the window at all. */
        g_fi.frozen_enc = g_fi.last_enc;
        fprintf(stderr, "arlobot_sim: fault injection — %s wheel stalled at %u ms for %u ms\n",
                g_fi.wheel == 0 ? "left" : "right", (unsigned)g_fi.start_ms,
                (unsigned)g_fi.duration_ms);
    }
    /* Dead stop while the PWM stays applied (cal-capture §10 stall): the
     * lag state, the reported rate and the fractional accumulator zero,
     * and the integer count is pinned to the stall-start value. */
    w->cps = 0.0f;
    w->omega = 0.0f;
    w->cps_meas = 0.0f;
    w->acc = 0.0f;
    w->enc = g_fi.frozen_enc;
}

/* ---- loop-timing injection -------------------------------------------------
 * Env-armed one-shot superloop block (the model contract is in faultinj.h).
 * The busy-wait uses the same monotonic clock the sim's now_ms() reads, so
 * the blocked wall time lands exactly where arlo_safety_tick measures its
 * tick gap: a single >50 ms gap is a near-miss (S3), 5+ consecutive late
 * ticks latch loop_overrun (S4). */

typedef struct lb_state {
    int armed;           /* 0 = injection disabled (never armed) */
    int started;         /* the after-delay elapsed; blocks in progress */
    int done;            /* the block schedule completed (one-shot) */
    uint32_t t0_ms;      /* monotonic clock at the first hook call */
    uint32_t after_ms;   /* delay from t0 before the first block */
    uint32_t block_ms;   /* busy-wait duration per blocked tick */
    unsigned ticks_left; /* consecutive ticks still to block */
} lb_state_t;

static lb_state_t g_lb;
static int g_lb_env_checked; /* the hook self-arms from env once per process */

/* Monotonic ms clock for the loop-block timing, truncated to uint32
 * (the callers use wrap-safe signed-delta math). Returns 0 if
 * clock_gettime fails; CLOCK_MONOTONIC does not fail on the sim's
 * supported platforms. */
static uint32_t lb_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0U;
    }
    return (uint32_t)(((uint64_t)ts.tv_sec * 1000ULL) + (uint64_t)(ts.tv_nsec / 1000000L));
}

/* Block the caller for `ms` wall-clock ms (S5 sim_hang precedent, but
 * bounded: the smoke cases keep every block far under the sim WDT). */
static void lb_busy_wait(uint32_t ms) {
    uint32_t deadline = lb_now_ms() + ms;
    while ((int32_t)(lb_now_ms() - deadline) < 0) {
    }
}

/* Arm from the environment (independent of the plant-stall seed). The
 * AFTER var is required; the per-tick duration and tick count default to
 * the S3 near-miss shape (one 75 ms block). */
static void lb_arm_from_env(void) {
    const char *after_env = getenv("ARLO_SIM_LOOP_BLOCK_AFTER_MS");
    const char *block_env;
    const char *ticks_env;
    unsigned long after = 0;
    unsigned long block = 75UL;
    unsigned long ticks = 1UL;

    if (after_env == NULL || after_env[0] == '\0') {
        return;
    }
    if (!fi_parse_env("ARLO_SIM_LOOP_BLOCK_AFTER_MS", after_env, 1UL, 60000UL, &after)) {
        return;
    }
    block_env = getenv("ARLO_SIM_LOOP_BLOCK_MS");
    if (block_env != NULL && block_env[0] != '\0' &&
        !fi_parse_env("ARLO_SIM_LOOP_BLOCK_MS", block_env, 1UL, 500UL, &block)) {
        return;
    }
    ticks_env = getenv("ARLO_SIM_LOOP_BLOCK_TICKS");
    if (ticks_env != NULL && ticks_env[0] != '\0' &&
        !fi_parse_env("ARLO_SIM_LOOP_BLOCK_TICKS", ticks_env, 1UL, 64UL, &ticks)) {
        return;
    }

    g_lb.armed = 1;
    g_lb.started = 0;
    g_lb.done = 0;
    g_lb.t0_ms = lb_now_ms();
    g_lb.after_ms = (uint32_t)after;
    g_lb.block_ms = (uint32_t)block;
    g_lb.ticks_left = (unsigned)ticks;
    fprintf(stderr,
            "arlobot_sim: loop-timing injection armed — %lu tick(s) x %lu ms block after %lu ms\n",
            ticks, block, after);
}

void arlo_faultinj_loop_hook(void) {
    if (!g_lb_env_checked) {
        g_lb_env_checked = 1;
        lb_arm_from_env();
    }
    if (!g_lb.armed || g_lb.done) {
        return;
    }
    if (!g_lb.started) {
        if ((int32_t)(lb_now_ms() - g_lb.t0_ms) < (int32_t)g_lb.after_ms) {
            return;
        }
        g_lb.started = 1;
        fprintf(stderr,
                "arlobot_sim: loop-timing injection — blocking the superloop %u tick(s) "
                "for %u ms each\n",
                g_lb.ticks_left, (unsigned)g_lb.block_ms);
    }
    lb_busy_wait(g_lb.block_ms);
    if (--g_lb.ticks_left == 0U) {
        g_lb.done = 1;
    }
}

/* ---- NVM commit-latency injection --------------------------------------
 * Env-armed per-row latency and one-shot erase failure (the model
 * contract is in faultinj.h).
 * The sim's nvm_file backend has no latency guarantee, so S17's
 * worst-case row timing (10 rows x 20 ms for a CAL commit) and S18's
 * worst-case NVM_ERASE (64 rows x 20 ms) are modeled by delaying every
 * row write and erase call: the blob core's commit and erase loops are
 * row-granular, so one delay per call is one delay per row. Stays armed
 * for the process lifetime (every commit is delayed, not just the next
 * one); the smoke case drives exactly one commit. */

static uint32_t g_nvm_row_delay_ms; /* 0 = injection disabled (never armed) */
/* One-shot erase-failure row (T18 model): row index whose next single-row
 * erase fails exactly once; FI_ROW_NONE = not armed. */
#define FI_NVM_ROW_NONE 0xFFFFU
/* Row geometry mirror (ports/nvm.h NVM_ROW_SIZE): faultinj builds without
 * the ports include path, and 16 B rows are the frozen v0 geometry. */
#define FI_NVM_ROW_BYTES 16U
static uint16_t g_nvm_erase_fail_row = FI_NVM_ROW_NONE;
static int g_nvm_no_feed;     /* 1 = ops feed hook is a no-op (S18 control) */
static int g_nvm_env_checked; /* the hooks self-arm from env once per process */

static void nvm_arm_from_env(void) {
    const char *env;
    unsigned long v = 0;

    env = getenv("ARLO_SIM_NVM_ROW_DELAY_MS");
    if (env != NULL && env[0] != '\0' &&
        fi_parse_env("ARLO_SIM_NVM_ROW_DELAY_MS", env, 1UL, 50UL, &v)) {
        g_nvm_row_delay_ms = (uint32_t)v;
        fprintf(stderr,
                "arlobot_sim: nvm-latency injection armed — every row write/erase delayed "
                "by %lu ms\n",
                v);
    }
    v = 0;
    env = getenv("ARLO_SIM_NVM_ERASE_FAIL_ROW");
    if (env != NULL && env[0] != '\0' &&
        fi_parse_env("ARLO_SIM_NVM_ERASE_FAIL_ROW", env, 0UL, 63UL, &v)) {
        g_nvm_erase_fail_row = (uint16_t)v;
        fprintf(stderr, "arlobot_sim: nvm-erase-fail injection armed — row %lu fails once\n", v);
    }
    v = 0;
    env = getenv("ARLO_SIM_NVM_NO_FEED");
    if (env != NULL && env[0] != '\0' && fi_parse_env("ARLO_SIM_NVM_NO_FEED", env, 1UL, 1UL, &v)) {
        g_nvm_no_feed = 1;
        fprintf(stderr, "arlobot_sim: nvm no-feed gate armed — the ops feed hook is a no-op\n");
    }
}

static void nvm_arm_once(void) {
    if (!g_nvm_env_checked) {
        g_nvm_env_checked = 1;
        nvm_arm_from_env();
    }
}

static void nvm_row_delay(void) {
    if (g_nvm_row_delay_ms != 0u) {
        lb_busy_wait(g_nvm_row_delay_ms);
    }
}

void arlo_faultinj_nvm_hook(void) {
    nvm_arm_once();
    nvm_row_delay();
}

int arlo_faultinj_nvm_erase_hook(uint16_t off, uint16_t n_rows) {
    nvm_arm_once();
    nvm_row_delay(); /* the row-latency knob delays erase rows too (S18) */
    if (g_nvm_erase_fail_row != FI_NVM_ROW_NONE && n_rows == 1U &&
        off == (uint16_t)(g_nvm_erase_fail_row * FI_NVM_ROW_BYTES)) {
        unsigned row = g_nvm_erase_fail_row;
        g_nvm_erase_fail_row = FI_NVM_ROW_NONE; /* one-shot: transient failure */
        fprintf(stderr, "arlobot_sim: nvm-erase-fail injection firing on row %u\n", row);
        return 1;
    }
    return 0;
}

int arlo_faultinj_nvm_no_feed(void) {
    nvm_arm_once();
    return g_nvm_no_feed;
}

/* ---- low-voltage event injection (arlobot-thlj.3) -----------------------
 * One-shot LVD event at a boot-relative uptime (model contract in
 * faultinj.h): self-arms from the env once per process, then fires on the
 * first poll at or after the pin and stays consumed — the sticky-bit
 * semantics the PSoC port guarantees (ports/fault.h), so whichever
 * consumer polls first (control tick or an inter-row site) is the one
 * that sees and acts on the event. */

static uint32_t g_lvd_after_ms; /* 0 = injection disabled (never armed) */
static int g_lvd_fired;         /* 1 = the one-shot has been consumed */
static int g_lvd_env_checked;   /* the hook self-arms from env once per process */

int arlo_faultinj_lvd_hook(uint32_t uptime_ms) {
    if (!g_lvd_env_checked) {
        const char *env;
        unsigned long v = 0;
        g_lvd_env_checked = 1;
        env = getenv("ARLO_SIM_LVD_AFTER_MS");
        if (env != NULL && env[0] != '\0' &&
            fi_parse_env("ARLO_SIM_LVD_AFTER_MS", env, 1UL, 600000UL, &v)) {
            g_lvd_after_ms = (uint32_t)v;
            fprintf(
                stderr,
                "arlobot_sim: lvd injection armed — one low-voltage event at >= %lu ms uptime\n",
                v);
        }
    }
    if (g_lvd_after_ms == 0u || g_lvd_fired || uptime_ms < g_lvd_after_ms) {
        return 0;
    }
    g_lvd_fired = 1;
    fprintf(stderr, "arlobot_sim: lvd injection firing at %u ms uptime\n", uptime_ms);
    return 1;
}

/* ---- encoder-spike injection ------------------------------------------
 * Env-armed one-shot count spike (the model contract is in faultinj.h).
 * Each spiked tick adds a fixed +1000 counts to the LEFT plant encoder
 * after the plant step, so the caller's per-tick delta reads 50 000 cps at
 * the 20 ms tick — far over ARLO_SAFETY_ENC_MAX_CPS (safety-v0 §6). The
 * monitor substitutes the wheel's previous rate (motion stays sane) and
 * bumps enc_spike_count (S9); a run of 5+ raises encoder_implausible (S10).
 * The jump is deterministic (no RNG): same arm => same substituted ticks. */

#define ES_SPIKE_COUNTS 1000 /* +50 000 cps at the 20 ms control tick */

typedef struct es_state {
    int armed;           /* 0 = injection disabled (never armed) */
    int announced;       /* the first spiked tick logged */
    int done;            /* the spike schedule completed (one-shot) */
    uint32_t after_ms;   /* boot-relative uptime before the first spike */
    unsigned ticks_left; /* consecutive ticks still to spike */
} es_state_t;

static es_state_t g_es;
static int g_es_env_checked; /* the hook self-arms from env once per process */

/* Arm from the environment (independent of the plant-stall seed and the
 * loop-block schedule). The AFTER var is required; the tick count defaults
 * to the S9 shape (one substituted spike). */
static void es_arm_from_env(void) {
    const char *after_env = getenv("ARLO_SIM_ENC_SPIKE_AFTER_MS");
    const char *ticks_env;
    unsigned long after = 0;
    unsigned long ticks = 1UL;

    if (after_env == NULL || after_env[0] == '\0') {
        return;
    }
    if (!fi_parse_env("ARLO_SIM_ENC_SPIKE_AFTER_MS", after_env, 1UL, 60000UL, &after)) {
        return;
    }
    ticks_env = getenv("ARLO_SIM_ENC_SPIKE_TICKS");
    if (ticks_env != NULL && ticks_env[0] != '\0' &&
        !fi_parse_env("ARLO_SIM_ENC_SPIKE_TICKS", ticks_env, 1UL, 64UL, &ticks)) {
        return;
    }

    g_es.armed = 1;
    g_es.announced = 0;
    g_es.done = 0;
    g_es.after_ms = (uint32_t)after;
    g_es.ticks_left = (unsigned)ticks;
    fprintf(stderr,
            "arlobot_sim: encoder-spike injection armed — %lu tick(s) of +%d counts "
            "on the left encoder after %lu ms\n",
            ticks, ES_SPIKE_COUNTS, after);
}

void arlo_faultinj_enc_hook(arlo_sim_plant_t *plant, uint32_t uptime_ms) {
    if (plant == NULL) {
        return;
    }
    if (!g_es_env_checked) {
        g_es_env_checked = 1;
        es_arm_from_env();
    }
    if (!g_es.armed || g_es.done) {
        return;
    }
    if (uptime_ms < g_es.after_ms) {
        return;
    }
    if (!g_es.announced) {
        g_es.announced = 1;
        fprintf(stderr,
                "arlobot_sim: encoder-spike injection — spiking the left encoder at %u ms\n",
                (unsigned)uptime_ms);
    }
    plant->left.enc += ES_SPIKE_COUNTS;
    if (--g_es.ticks_left == 0U) {
        g_es.done = 1;
    }
}

/* Boot-fault marker (safety-v0 §2 case S6): the fi
 * build models the .noinit hard-fault marker with ARLO_SIM_BOOT_FAULT.
 * Only "hard_fault" is modelled (taxonomy code 3 -> mask bit 2); the
 * caller (main.c) owns the boot latch + modectl mirror and reports the
 * latched fault on the wire once a client connects. */
unsigned arlo_faultinj_boot_fault_code(void) {
    const char *env = getenv("ARLO_SIM_BOOT_FAULT");

    if (env == NULL || env[0] == '\0') {
        return 0U;
    }
    if (strcmp(env, "hard_fault") == 0) {
        fprintf(stderr, "arlobot_sim: boot-fault marker — hard_fault (code 3, mask bit 2)\n");
        return 3U; /* ARLO_FAULT_HARD_FAULT (safety-v0 §5) */
    }
    fprintf(stderr,
            "arlobot_sim: boot-fault marker: ignoring ARLO_SIM_BOOT_FAULT='%s' "
            "(only 'hard_fault' is modelled)\n",
            env);
    return 0U;
}

#endif /* ARLO_FAULT_INJECTION */
