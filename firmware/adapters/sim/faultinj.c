/* faultinj.c — sim fault-injection implementation (bead arlobot-v71.1.4.2,
 * S1-iv-b; the model contract is in faultinj.h). Everything here is compiled
 * only under -DARLO_FAULT_INJECTION=1: the default arlobot_sim target does
 * not list this source at all, so the default binary is symbol-free of the
 * hooks (gated by the CTest faultinj_symbol_check).
 *
 * Determinism: the schedule comes from a plain integer LCG with the glibc
 * constants (multiplier 1103515245, increment 12345, mod 2^32) — no libm,
 * no RNG, no wall-clock input. Same seed => same wheel/start/duration =>
 * bit-identical plant replays (cal-capture §10 fault case). */
#ifdef ARLO_FAULT_INJECTION

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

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
    int stalled;        /* currently inside the window (edge tracking) */
    int32_t last_enc;   /* stalled wheel's count at the previous tick end */
    int32_t frozen_enc; /* encoder count held during the stall */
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

/* Arm from the environment (S5 precedent in main.c). ARLO_SIM_STALL_SEED
 * arms the plant stall; ARLO_SIM_STALL_AFTER_MS, when set, pins the plant
 * stall start (it still arms the S5 superloop hang independently — see
 * faultinj.h). Unset seed = injection stays off. */
static void fi_arm_from_env(void) {
    const char *seed_env = getenv("ARLO_SIM_STALL_SEED");
    unsigned long seed = 0;
    unsigned long start_override = 0;
    const char *after_env;

    if (seed_env == NULL || seed_env[0] == '\0') {
        return;
    }
    if (!fi_parse_env("ARLO_SIM_STALL_SEED", seed_env, 0UL, 0xFFFFFFFFUL, &seed)) {
        return;
    }
    after_env = getenv("ARLO_SIM_STALL_AFTER_MS");
    if (after_env != NULL && after_env[0] != '\0') {
        (void)fi_parse_env("ARLO_SIM_STALL_AFTER_MS", after_env, 1UL, 60000UL, &start_override);
    }
    arlo_faultinj_arm((uint32_t)seed, (uint32_t)start_override);
    fprintf(stderr,
            "arlobot_sim: fault injection armed — seed %lu: %s wheel stalls at %u ms for %u ms\n",
            seed, g_fi.wheel == 0 ? "left" : "right", (unsigned)g_fi.start_ms,
            (unsigned)g_fi.duration_ms);
}

void arlo_faultinj_plant_hook(arlo_sim_plant_t *plant, uint32_t uptime_ms) {
    arlo_sim_plant_wheel_t *w;
    int in_window;

    if (plant == NULL) {
        return;
    }
    if (!g_env_checked) {
        g_env_checked = 1;
        fi_arm_from_env();
    }
    if (!g_fi.armed) {
        return;
    }

    w = g_fi.wheel == 0 ? &plant->left : &plant->right;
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

#endif /* ARLO_FAULT_INJECTION */
