/* caltab.c — CAL_WRITE_TABLE validator + mirror-reverse lookup
 * (protocol §6 + protocol B4, cal-capture §2).
 * See caltab.h for the rule summary.
 */
#include "caltab.h"

#include <string.h>

/* §6: table_crc covers the four point arrays — 16 i16 LE entries each. */
#define CALTAB_CRC_BYTES (4U * ARLO_CALTAB_MAX_POINTS * 2U)

/* Write v little-endian into p (2 bytes). */
static void put_i16_le(uint8_t *p, int16_t v) {
    p[0] = (uint8_t)((uint16_t)v & 0xFFU);
    p[1] = (uint8_t)(((uint16_t)v >> 8) & 0xFFU);
}

/* One side of the payload: n = 0 is the identity fallback (nothing to
 * check); otherwise every pwm point must sit in the protocol B4 domain [1500,
 * 2000] strictly increasing and every cps point in [0, 8000] (§6).
 * Both arrays must be STRICTLY monotonic increasing: the stored table is
 * read back through inverse interpolation (CPS→PWM), which is only
 * single-valued when no two points share a cps value — cal-capture §5.3
 * requires the MCU validator and the capture tool to agree on strict
 * (not non-decreasing) monotonicity of both pwm_us[] and cps[]. */
static int side_ok(uint8_t n, const int16_t *pwm_us, const int16_t *cps) {
    uint8_t i;
    if (n > ARLO_CALTAB_MAX_POINTS) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (pwm_us[i] < ARLO_CALTAB_PWM_MIN_US || pwm_us[i] > ARLO_CALTAB_PWM_MAX_US) {
            return 0;
        }
        if (cps[i] < 0 || cps[i] > ARLO_CALTAB_CPS_MAX) {
            return 0;
        }
        if (i > 0 && pwm_us[i] <= pwm_us[i - 1]) {
            return 0;
        }
        if (i > 0 && cps[i] <= cps[i - 1]) {
            return 0;
        }
    }
    return 1;
}

int arlo_caltab_validate_write_table(const arlo_cal_write_table_fields_t *fields) {
    uint8_t arrays[CALTAB_CRC_BYTES];
    size_t off = 0;
    size_t i;

    if (fields == NULL) {
        return 0;
    }
    if (!side_ok(fields->n_left, fields->pwm_l_us, fields->cps_l)) {
        return 0;
    }
    if (!side_ok(fields->n_right, fields->pwm_r_us, fields->cps_r)) {
        return 0;
    }
    /* CRC-16/CCITT-FALSE over the four point arrays (§6, §1.4): rebuild
     * the 128-byte LE layout from the decoded fields. */
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_i16_le(arrays + off, fields->pwm_l_us[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_i16_le(arrays + off, fields->cps_l[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_i16_le(arrays + off, fields->pwm_r_us[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_i16_le(arrays + off, fields->cps_r[i]);
        off += 2;
    }
    if (arlo_crc16_ccitt_false(arrays, off) != fields->table_crc) {
        return 0;
    }
    return 1;
}

int arlo_caltab_validate_body(const uint8_t *body, size_t body_len) {
    arlo_cal_write_table_fields_t fields;

    if (body == NULL || body_len != ARLO_CAL_WRITE_TABLE_BODY_BYTES) {
        return 0;
    }
    if (arlo_cal_write_table_decode(body, body_len, &fields) != ARLO_OK) {
        return 0;
    }
    return arlo_caltab_validate_write_table(&fields);
}

void arlo_caltab_load(arlo_caltab_t *t, uint8_t n, const int16_t pwm_us[ARLO_CALTAB_MAX_POINTS],
                      const int16_t cps[ARLO_CALTAB_MAX_POINTS]) {
    if (t == NULL) {
        return;
    }
    if (n > ARLO_CALTAB_MAX_POINTS || pwm_us == NULL || cps == NULL) {
        /* Garbage count or missing arrays: identity fallback (§6). */
        t->n = 0;
        return;
    }
    t->n = n;
    memcpy(t->pwm_us, pwm_us, (size_t)n * sizeof pwm_us[0]);
    memcpy(t->cps, cps, (size_t)n * sizeof cps[0]);
}

/* f(m): interpolated inverse of the stored magnitude curve — commanded
 * |cps| magnitude m → forward PWM. Clamped at both curve ends; linear
 * between bracketing points (round-to-nearest). Precondition: t->n >= 1
 * (the n = 0 identity fallback is handled by arlo_caltab_pwm_for_cps
 * before this is reached). */
static int16_t magnitude_pwm(const arlo_caltab_t *t, int32_t m) {
    uint8_t i;
    /* Low-end clamp (creep-at-knee, protocol §6 amendment v0.11,
     * ADR-0047): the capture stores the anchor as (pwm_z, 0) with pwm_z
     * the measured deadband knee (cal-capture §5.2), so commanded 0 cps
     * outputs pwm_us[0] = pwm_z — which may exceed 1500 µs — not a
     * forced 1500 µs neutral. */
    if (m <= t->cps[0]) {
        return t->pwm_us[0];
    }
    if (m >= t->cps[t->n - 1U]) {
        return t->pwm_us[t->n - 1U];
    }
    for (i = 0; (uint8_t)(i + 1U) < t->n; i++) {
        int32_t c0 = t->cps[i];
        int32_t c1 = t->cps[i + 1];
        if (c0 <= m && m < c1) {
            int32_t den = c1 - c0;
            if (den <= 0) {
                return t->pwm_us[i + 1];
            }
            return (int16_t)(t->pwm_us[i] +
                             (int32_t)(((int32_t)(t->pwm_us[i + 1] - t->pwm_us[i]) * (m - c0)) +
                                       (den / 2)) /
                                 den);
        }
    }
    return t->pwm_us[t->n - 1U];
}

int16_t arlo_caltab_pwm_for_cps(const arlo_caltab_t *t, int16_t cmd_cps) {
    int32_t mag;
    int32_t fwd;
    if (t == NULL) {
        return ARLO_CALTAB_PWM_CENTER_US;
    }
    if (t->n == 0) {
        /* Identity fallback (§6 amendment v0.10, ADR-0046): map nominal
         * full-scale cps to the ±500 µs band edges —
         * pwm = 1500 + round(500·|cps| / FULL_SCALE_CPS) — clamped to the
         * physical [1000, 2000] µs range. Multiply-before-divide on the
         * magnitude with the sign applied on output keeps the mirror exact:
         * pwm(+m) + pwm(−m) = 3000. The old 1 µs/cps slope saturated at
         * 500 cps (~12 % of full scale), an ~8–9x hotter plant than the
         * calibrated design. */
        int32_t m = (cmd_cps < 0) ? -(int32_t)cmd_cps : (int32_t)cmd_cps;
        int32_t off = (m * (ARLO_CALTAB_PWM_MAX_US - ARLO_CALTAB_PWM_CENTER_US) +
                       ARLO_CALTAB_FALLBACK_FULL_SCALE_CPS / 2) /
                      ARLO_CALTAB_FALLBACK_FULL_SCALE_CPS;
        if (off > ARLO_CALTAB_PWM_MAX_US - ARLO_CALTAB_PWM_CENTER_US) {
            off = ARLO_CALTAB_PWM_MAX_US - ARLO_CALTAB_PWM_CENTER_US;
        }
        if (cmd_cps >= 0) {
            return (int16_t)(ARLO_CALTAB_PWM_CENTER_US + off);
        }
        return (int16_t)(ARLO_CALTAB_PWM_CENTER_US - off);
    }
    mag = (cmd_cps < 0) ? -(int32_t)cmd_cps : (int32_t)cmd_cps;
    fwd = magnitude_pwm(t, mag);
    if (cmd_cps >= 0) {
        return (int16_t)fwd;
    }
    /* Mirror-reverse (cal-capture §2 + protocol B4): sign applied on output. */
    return (int16_t)(2 * ARLO_CALTAB_PWM_CENTER_US - fwd);
}
