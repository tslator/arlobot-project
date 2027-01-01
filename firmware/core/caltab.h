/* caltab.h — calibration table validator + mirror-reverse lookup
 * (protocol §6 + protocol B4 amendment, cal-capture-v0 §2).
 *
 * Pure-C11 module: no libc beyond stdint/stddef/string, no ports/
 * dependency. Two independent jobs:
 *
 * 1. CAL_WRITE_TABLE validator (§6, protocol B4 2026-12-20): a decoded payload is
 *    accepted only when
 *      - n_left and n_right are each 0..16 (0 = identity fallback, §6),
 *      - every stored pwm point lies in the protocol B4 validator domain
 *        [1500, 2000] µs — points below 1500 µs are ambiguous under the
 *        mirror-reverse convention and are NEVER stored,
 *      - the pwm points of each side are strictly monotonic increasing,
 *      - every cps point lies in [0, 8000] (non-negative magnitude curve)
 *        and the cps points of each side are strictly monotonic
 *        increasing too — the inverse (CPS→PWM) lookup is only
 *        single-valued without cps plateaus, so the MCU and the capture
 *        tool must agree on strict monotonicity of BOTH arrays
 *        (cal-capture §5.3),
 *      - table_crc matches CRC-16/CCITT-FALSE (§1.4) over the four point
 *        arrays (all 16 entries each, little-endian i16, §6).
 *    A rejection means NACK(BAD_PAYLOAD) (err 2) and the old table stays
 *    active (§6 single-shot validate-apply-persist); the wiring lives in
 *    session.c's CAL_WRITE_TABLE path.
 *
 * 2. Mirror-reverse lookup (cal-capture §2 + protocol B4): the stored table is a
 *    magnitude curve |pwm−1500| ↔ |cps|. The CPS→PWM inverse is NOT derived
 *    at load — each lookup interpolates the stored PWM→CPS points at query
 *    time (protocol §6 amendment v0.12, ADR-0048). A signed commanded CPS
 *    searches the magnitude table by |cps| (linear interpolation of the
 *    CPS→PWM inverse, clamped at both ends) and the command sign is applied
 *    on output:
 *        pwm(cps ≥ 0) = f(|cps|)
 *        pwm(cps < 0) = 1500 − (f(|cps|) − 1500)
 *    where f is the interpolated inverse of the stored table. The mirror
 *    is exact for every magnitude m > 0 (sign applied on output):
 *    pwm(+m) + pwm(−m) = 3000 µs. At m = 0 the lookup returns the stored
 *    anchor pwm_us[0] = pwm_z — the measured deadband knee (cal-capture
 *    §5.2), which may exceed 1500 µs — so a commanded 0 cps creeps at the
 *    knee instead of being forced to the 1500 µs neutral (protocol §6
 *    amendment v0.11, ADR-0047). The identity therefore reads 2·pwm_z at
 *    m = 0 and equals 3000 µs only when pwm_z = 1500.
 *    An empty table (n = 0) falls back to a linear mapping that sends the
 *    nominal full-scale wheel cps (ARLO_CALTAB_FALLBACK_FULL_SCALE_CPS,
 *    §6 amendment v0.10) to the ±500 µs band edges:
 *        pwm = 1500 + round(500·|cps| / FULL_SCALE_CPS)
 *    with the command sign applied on output, clamped to the physical
 *    [1000, 2000] µs range. The old 1 µs/cps slope saturated at 500 cps
 *    (~12 % of full scale) and made an uncalibrated plant ~8–9x hotter
 *    than the calibrated design (see ADR-0046).
 *
 * Scope boundaries (integration points):
 *  - Applying/persisting an accepted table (RAM copy + NVRAM commit +
 *    ACK) is the dispatcher/NVRAM path; this module only decides
 *    accept/reject and answers the magnitude-curve lookup.
 *  - The lookup assumes the cps points are non-decreasing, which the
 *    capture procedure guarantees (cal-capture §5: exactly one zero
 *    anchor, monotonic medians); the validator enforces the §6 rules
 *    verbatim (pwm monotonicity, ranges, CRC) and nothing more.
 */
/* design: arlobot-protocol-v0 §6 */
/* design: cal-capture-v0 §2 */
#ifndef ARLOBOT_CALTAB_H
#define ARLOBOT_CALTAB_H

#include <stddef.h>
#include <stdint.h>

#include "arlobot_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Table geometry (§6): 16 points per side. */
#define ARLO_CALTAB_MAX_POINTS 16U

/* PWM center (neutral) and the protocol B4 validator domain [1500, 2000] µs. The
 * physical layout bound is [1000, 2000] µs (§6) — the identity fallback
 * clamps to that, the validator accepts only the protocol B4 domain. */
#define ARLO_CALTAB_PWM_CENTER_US 1500
#define ARLO_CALTAB_PWM_MIN_US 1500
#define ARLO_CALTAB_PWM_MAX_US 2000
#define ARLO_CALTAB_PWM_PHYS_MIN_US 1000

/* Identity-fallback full scale (§6 amendment v0.10, ADR-0046): nominal
 * full-scale wheel cps at the frozen §7 kinematics defaults — kin.cpr
 * 2000 counts/rev, kin.wheel_radius 0.0775 m, lim.v_max 1.0 m/s give
 * v_max·cpr/(2π·r) ≈ 4107 cps, rounded to ~4100 (cal-capture §3). The
 * fallback maps ±this cps to the ±500 µs band edges [1000, 2000] µs. */
#define ARLO_CALTAB_FALLBACK_FULL_SCALE_CPS 4100

/* Stored cps magnitude bound (§6: cps within [0, 8000]). */
#define ARLO_CALTAB_CPS_MAX 8000

/* Validate a decoded CAL_WRITE_TABLE payload (§6 + protocol B4). Returns 1 when
 * the table may be applied, 0 when it must be rejected with
 * NACK(BAD_PAYLOAD). Pure: touches nothing but its argument. NULL is a
 * rejection. */
int arlo_caltab_validate_write_table(const arlo_cal_write_table_fields_t *fields);

/* Same rules over the raw 134-byte §6 body (n_left, n_right, reserved,
 * four i16 arrays, table_crc little-endian): decode + validate without
 * the caller staging a fields struct. Used by the NVRAM commit path
 * (nvram-blob-v0 §4 step 1), which holds the wire bytes verbatim.
 * Returns 1 accept / 0 reject. Rejection is exact: NULL body or
 * body_len != 134 (the §6 body size) rejects before any rule check. */
int arlo_caltab_validate_body(const uint8_t *body, size_t body_len);

/* One motor's stored magnitude curve (|pwm−1500| ↔ |cps|), the first n
 * entries of each array. n = 0 is the identity fallback (§6). Built from
 * a validated CAL_WRITE_TABLE payload by the table owner (load copies
 * the first n points). */
typedef struct arlo_caltab {
    uint8_t n;
    int16_t pwm_us[ARLO_CALTAB_MAX_POINTS];
    int16_t cps[ARLO_CALTAB_MAX_POINTS];
} arlo_caltab_t;

/* Load a magnitude curve (n = 0..16; any other n loads the identity
 * fallback). pwm_us/cps may be NULL when n = 0. NULL table is a no-op. */
void arlo_caltab_load(arlo_caltab_t *t, uint8_t n, const int16_t pwm_us[ARLO_CALTAB_MAX_POINTS],
                      const int16_t cps[ARLO_CALTAB_MAX_POINTS]);

/* Mirror-reverse inverse lookup (cal-capture §2 + protocol B4): signed commanded
 * CPS → absolute PWM in µs. Positive commands read the stored curve
 * directly; negative commands take the mirrored point (sign applied on
 * output, pwm(+m) + pwm(−m) = 3000 for m > 0). Out-of-range magnitudes
 * clamp to the curve ends — commanded 0 cps returns the stored anchor
 * pwm_us[0] = pwm_z (the measured knee, may exceed 1500 µs, §6 v0.11);
 * the identity fallback (n = 0) maps
 * pwm = 1500 + round(500·|cps| / ARLO_CALTAB_FALLBACK_FULL_SCALE_CPS)
 * with the sign applied on output, clamped to [1000, 2000] (§6 v0.10).
 * NULL table returns the 1500 µs center. */
int16_t arlo_caltab_pwm_for_cps(const arlo_caltab_t *t, int16_t cmd_cps);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_CALTAB_H */
