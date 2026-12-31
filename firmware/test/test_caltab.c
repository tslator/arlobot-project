/* test_caltab.c — Unity suite for the cal table module (protocol §6 +
 * the calibration pwm-domain amendment, cal-capture §2).
 *
 * Covers the mirror-reverse lookup (cal-capture §2): symmetry for
 * every magnitude incl. zero and the curve extremes (pwm(+m) + pwm(-m) =
 * 3000), exact interpolated points, clamping beyond the curve ends, the
 * monotonic forward/reverse sweeps, the single-point degenerate table, and
 * the n = 0 identity fallback (§6 amendment v0.10: full-scale cps →
 * the ±500 µs band edges).
 *
 * Covers the zero-cps anchor semantics (§6 amendment v0.11, ADR-0047,
 * creep-at-knee): pwm(0) = the stored anchor pwm_z (the measured deadband
 * knee, which may exceed 1500 µs), near-anchor interpolation on both
 * signs, and the mirror sweep with the m = 0 identity reading 2·pwm_z.
 *
 * Covers the CAL_WRITE_TABLE validator (§6): valid tables accepted
 * (incl. the [1500, 2000] domain boundaries and the n = 0 identity
 * payload), sub-1500 pwm points rejected (the pwm-domain rule), pwm
 * above 2000 rejected, non-monotonic pwm rejected, cps outside [0, 8000]
 * rejected, table_crc mismatch rejected, n > 16 rejected, NULL rejected —
 * and the golden codec vector's legacy table (pwm from 1000, predating
 * the domain rule) rejected even though its CRC is valid.
 *
 * Covers the session.c wiring: a valid CAL_WRITE_TABLE payload falls
 * through to the dispatcher (pending slot occupied, nothing emitted); a
 * decodable-but-invalid payload is NACK(BAD_PAYLOAD) (err 2) inside the
 * session and never occupies the slot; an undecodable body stays the
 * dispatcher's concern (it owns the malformed-body NACK); the pre-HELLO
 * gate still wins.
 *
 * Plan/decision IDs: B4
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arlobot_codec.h"
#include "caltab.h"
#include "session.h"
#include "unity.h"

/* ------------------------------------------------------- lookup tables --- */

/* Capture-style magnitude curve (cal-capture §3 ladder shape, n = 9):
 * anchor (1500, 0) up to full scale (2000, 4100). */
#define REF_N 9U
static const int16_t ref_pwm[ARLO_CALTAB_MAX_POINTS] = {1500, 1520, 1540, 1560, 1600,
                                                        1700, 1800, 1900, 2000};
static const int16_t ref_cps[ARLO_CALTAB_MAX_POINTS] = {0,    40,   90,   150, 400,
                                                        1200, 2200, 3200, 4100};

static arlo_caltab_t ref_tab;

/* Loads the reference curve (ref_pwm/ref_cps above) into ref_tab; call
 * before any lookup test that uses ref_tab. */
static void load_ref(void) {
    arlo_caltab_load(&ref_tab, REF_N, ref_pwm, ref_cps);
}

/* --------------------------------------------------------- validator ---- */

/* Recompute table_crc over the four point arrays of a (possibly edited)
 * payload: CRC-16/CCITT-FALSE over the 128-byte LE layout (§6). */
static void stamp_crc(arlo_cal_write_table_fields_t *f) {
    uint8_t arrays[4U * ARLO_CALTAB_MAX_POINTS * 2U];
    size_t off = 0;
    size_t i;
    const int16_t *sides[4] = {f->pwm_l_us, f->cps_l, f->pwm_r_us, f->cps_r};
    for (unsigned s = 0; s < 4U; s++) {
        for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
            arrays[off++] = (uint8_t)((uint16_t)sides[s][i] & 0xFFU);
            arrays[off++] = (uint8_t)(((uint16_t)sides[s][i] >> 8) & 0xFFU);
        }
    }
    f->table_crc = arlo_crc16_ccitt_false(arrays, off);
}

/* Fill a CAL_WRITE_TABLE payload from the two sides and stamp the correct
 * table_crc (CRC-16/CCITT-FALSE over the four full point arrays, §6). */
static void build_payload(arlo_cal_write_table_fields_t *f, uint8_t n_l, const int16_t *p_l,
                          const int16_t *c_l, uint8_t n_r, const int16_t *p_r, const int16_t *c_r) {
    size_t i;
    memset(f, 0, sizeof *f);
    f->n_left = n_l;
    f->n_right = n_r;
    for (i = 0; i < n_l; i++) {
        f->pwm_l_us[i] = p_l[i];
        f->cps_l[i] = c_l[i];
    }
    for (i = 0; i < n_r; i++) {
        f->pwm_r_us[i] = p_r[i];
        f->cps_r[i] = c_r[i];
    }
    stamp_crc(f);
}

/* Encode a payload into a CAL_WRITE_TABLE body. */
static size_t encode_payload(const arlo_cal_write_table_fields_t *f, uint8_t *body,
                             size_t body_cap) {
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_cal_write_table_encode(f, body, body_cap, &n),
                                  "payload encodes");
    return n;
}

/* -------------------------------------------------- session plumbing ---- */

#define TEST_BOARD_ID 0x51C70001U
#define TEST_FW_MAJOR 0U
#define TEST_FW_MINOR 3U
#define TEST_FW_PATCH 7U
#define TEST_CAPS (ARLO_CAP_SIM | ARLO_CAP_CAL_TABLES_PRESENT)
#define TEST_MAX_SAMPLE_HZ 100U
#define TEST_BUILD_DATE 20261221U

#define CAP_MAX 8U
#define CAP_WIRE_MAX (ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U)
typedef struct {
    unsigned count;
    size_t len[CAP_MAX];
    uint8_t wire[CAP_MAX][CAP_WIRE_MAX];
} capture;

static capture cap;
static arlo_session_t session;

static const arlo_session_init_t test_id = {TEST_BOARD_ID,
                                            TEST_FW_MAJOR,
                                            TEST_FW_MINOR,
                                            TEST_FW_PATCH,
                                            TEST_CAPS,
                                            TEST_MAX_SAMPLE_HZ,
                                            {'c', 'a', 'f', 'e', 'b', 'a', 'b', 'e'},
                                            TEST_BUILD_DATE};

/* Session emit sink: stores each emitted frame's full wire bytes, in
 * arrival order, into the capture passed as user; count keeps
 * incrementing past CAP_MAX so overflow is observable, not dropped. */
static void sink(void *user, const uint8_t *frame, size_t frame_len) {
    capture *c = (capture *)user;
    if (c->count < CAP_MAX && frame_len <= CAP_WIRE_MAX) {
        unsigned i = (unsigned)c->count;
        c->len[i] = frame_len;
        memcpy(c->wire[i], frame, frame_len);
    }
    c->count++;
}

void setUp(void) {
    memset(&cap, 0, sizeof cap);
    memset(&ref_tab, 0, sizeof ref_tab);
    arlo_session_init(&session, &test_id, sink, &cap);
}

void tearDown(void) {}

/* Complete a HELLO so the session is READY; clears the capture so later
 * assertions count only frames emitted after the handshake. */
static void session_hello(void) {
    arlo_hello_fields_t h;
    uint8_t body[ARLO_HELLO_BODY_BYTES];
    size_t n = 0;
    memset(&h, 0, sizeof h);
    h.major = TEST_FW_MAJOR;
    h.minor = TEST_FW_MINOR;
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_hello_encode(&h, body, sizeof body, &n),
                                  "hello encodes");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_SESSION_HANDLED,
                                  arlo_session_handle(&session, ARLO_MSG_HELLO, 1U, body, n),
                                  "hello handled");
    memset(&cap, 0, sizeof cap);
}

/* Assert captured frame #i is NACK(ref_id, ref_seq, err). */
static void expect_nack(unsigned i, uint8_t ref_id, uint8_t ref_seq, uint8_t err_code) {
    uint8_t body[ARLO_FRAME_MAX_BODY_BYTES];
    arlo_nack_fields_t n;
    uint8_t mid = 0, seq = 0;
    size_t blen = 0;
    char where[48];
    TEST_ASSERT_TRUE_MESSAGE(cap.count > i, "nack emitted");
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_OK, arlo_frame_decode(cap.wire[i], cap.len[i], &mid, &seq, body, sizeof body, &blen),
        "captured frame decodes");
    snprintf(where, sizeof where, "frame %u is NACK", i);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_NACK, mid, where);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_nack_decode(body, blen, &n), "nack decodes");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ref_id, n.ref_id, "NACK ref_id");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ref_seq, n.ref_seq, "NACK ref_seq");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(err_code, n.err_code, "NACK err_code");
}

/* Asserts the session holds no pending reply slot; where names the
 * call site in the failure message. */
static void expect_no_pending(const char *where) {
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_session_pending(&session, NULL, NULL), where);
}

/* ------------------------------------------------- mirror-reverse cases -- */

/* Symmetry (cal-capture §2): for every magnitude — zero, mid-curve, the
 * curve maximum, and beyond-scale values — the forward and mirrored PWMs
 * are exact reflections about the 1500 µs center: pwm(+m) + pwm(-m) =
 * 3000. */
static void test_mirror_symmetry_zero_and_extremes(void) {
    static const int16_t mags[] = {0,    1,    20,   30,   40,   90,   150,  400,  1000,
                                   1200, 2200, 3200, 4099, 4100, 4101, 8000, 32767};
    load_ref();
    for (unsigned i = 0; i < sizeof mags / sizeof mags[0]; i++) {
        char where[48];
        int16_t fwd = arlo_caltab_pwm_for_cps(&ref_tab, mags[i]);
        int16_t rev = arlo_caltab_pwm_for_cps(&ref_tab, (int16_t)-mags[i]);
        snprintf(where, sizeof where, "symmetry at m=%d", (int)mags[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(3000, (int)fwd + (int)rev, where);
    }
}

/* Zero commanded CPS is the anchor: both signs give the stored anchor
 * pwm_us[0] — here pwm_z = 1500, so the neutral (protocol §6 v0.11:
 * pwm(0) = pwm_z, no forced neutral). */
static void test_mirror_zero_is_anchor(void) {
    load_ref();
    TEST_ASSERT_EQUAL_INT_MESSAGE(1500, arlo_caltab_pwm_for_cps(&ref_tab, 0), "zero -> 1500");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1500, arlo_caltab_pwm_for_cps(&ref_tab, -0), "neg zero -> 1500");
}

/* Creep-at-knee (§6 amendment v0.11, ADR-0047): a capture anchor above
 * neutral (cal-capture §5.2 stores (pwm_z, 0) with pwm_z the measured
 * deadband knee) is what pwm(0) returns — not a forced 1500 µs neutral.
 * Small magnitudes interpolate up from the anchor on both signs, the
 * mirror identity pwm(+m) + pwm(-m) = 3000 holds for every m > 0, and at
 * m = 0 it reads 2·pwm_z (3040 here, not 3000). */
static void test_anchor_above_neutral_creep_at_knee(void) {
    arlo_caltab_t t;
    int16_t pwm[ARLO_CALTAB_MAX_POINTS] = {1520, 1600, 1700, 1800, 2000};
    int16_t cps[ARLO_CALTAB_MAX_POINTS] = {0, 500, 1200, 2200, 4100};
    arlo_caltab_load(&t, 5, pwm, cps);
    /* pwm(0) = the stored knee pwm_z = 1520, both signs (0 and -0 are the
     * same command; the sign branch keeps the forward value). */
    TEST_ASSERT_EQUAL_INT_MESSAGE(1520, arlo_caltab_pwm_for_cps(&t, 0), "pwm(0) = pwm_z");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1520, arlo_caltab_pwm_for_cps(&t, -0), "pwm(-0) = pwm_z");
    /* Near-anchor interpolation on (1520,0)-(1600,500): pwm = 1520 +
     * round(80·m/500) forward, mirrored on output for negative m. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(1522, arlo_caltab_pwm_for_cps(&t, 10), "m=10 fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1478, arlo_caltab_pwm_for_cps(&t, -10), "m=10 rev");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1536, arlo_caltab_pwm_for_cps(&t, 100), "m=100 fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1464, arlo_caltab_pwm_for_cps(&t, -100), "m=100 rev");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1560, arlo_caltab_pwm_for_cps(&t, 250), "m=250 fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1440, arlo_caltab_pwm_for_cps(&t, -250), "m=250 rev");
    /* Mirror identity for every magnitude m > 0 (sign applied on output). */
    for (int32_t m = 1; m <= 8000; m += 37) {
        char where[48];
        int16_t fwd = arlo_caltab_pwm_for_cps(&t, (int16_t)m);
        int16_t rev = arlo_caltab_pwm_for_cps(&t, (int16_t)-m);
        snprintf(where, sizeof where, "symmetry at m=%d", (int)m);
        TEST_ASSERT_EQUAL_INT_MESSAGE(3000, (int)fwd + (int)rev, where);
    }
    /* m = 0 semantics: both signs return the anchor, so the identity
     * reads 2·pwm_z = 3040 — equal to 3000 only when pwm_z = 1500. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(2 * 1520,
                                  arlo_caltab_pwm_for_cps(&t, 0) + arlo_caltab_pwm_for_cps(&t, -0),
                                  "m=0 identity reads 2*pwm_z");
}

/* Extremes: the curve maximum maps to the domain ends (2000 forward,
 * 1000 mirrored); magnitudes beyond the curve clamp to the same ends. */
static void test_mirror_extremes_and_clamp(void) {
    load_ref();
    TEST_ASSERT_EQUAL_INT_MESSAGE(2000, arlo_caltab_pwm_for_cps(&ref_tab, 4100), "top fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1000, arlo_caltab_pwm_for_cps(&ref_tab, -4100), "top mirrored");
    TEST_ASSERT_EQUAL_INT_MESSAGE(2000, arlo_caltab_pwm_for_cps(&ref_tab, 8000), "clamp fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1000, arlo_caltab_pwm_for_cps(&ref_tab, -8000), "clamp rev");
    TEST_ASSERT_EQUAL_INT_MESSAGE(2000, arlo_caltab_pwm_for_cps(&ref_tab, 32767), "i16 max fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1000, arlo_caltab_pwm_for_cps(&ref_tab, -32767), "i16 min rev");
}

/* Interpolation on the inverse curve: midpoints between stored cps
 * points interpolate linearly (round-to-nearest), and the mirror applies
 * the sign on output. */
static void test_mirror_interpolation(void) {
    load_ref();
    /* cps 20 sits halfway between (0 -> 1500) and (40 -> 1520): 1510. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(1510, arlo_caltab_pwm_for_cps(&ref_tab, 20), "interp fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1490, arlo_caltab_pwm_for_cps(&ref_tab, -20), "interp rev");
    /* cps 1200 is a stored point: 1700 forward, 1300 mirrored. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(1700, arlo_caltab_pwm_for_cps(&ref_tab, 1200), "stored fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1300, arlo_caltab_pwm_for_cps(&ref_tab, -1200), "stored rev");
}

/* Monotonic sweeps: forward PWM is non-decreasing with |cps|, mirrored
 * PWM non-increasing (the mirror of a strictly monotonic magnitude
 * curve). */
static void test_mirror_monotonic_sweep(void) {
    int16_t prev_fwd = 0;
    int16_t prev_rev = 32767;
    load_ref();
    for (int32_t m = 0; m <= 8000; m += 37) {
        char where[48];
        int16_t fwd = arlo_caltab_pwm_for_cps(&ref_tab, (int16_t)m);
        int16_t rev = arlo_caltab_pwm_for_cps(&ref_tab, (int16_t)-m);
        snprintf(where, sizeof where, "fwd non-decreasing at m=%d", (int)m);
        TEST_ASSERT_TRUE_MESSAGE(fwd >= prev_fwd, where);
        snprintf(where, sizeof where, "rev non-increasing at m=%d", (int)m);
        TEST_ASSERT_TRUE_MESSAGE(rev <= prev_rev, where);
        prev_fwd = fwd;
        prev_rev = rev;
    }
}

/* Degenerate single-point table (anchor only): every magnitude maps to
 * the anchor and its mirror — symmetry still holds. */
static void test_mirror_single_point(void) {
    arlo_caltab_t t;
    int16_t pwm[ARLO_CALTAB_MAX_POINTS] = {1600};
    int16_t cps[ARLO_CALTAB_MAX_POINTS] = {0};
    arlo_caltab_load(&t, 1, pwm, cps);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1600, arlo_caltab_pwm_for_cps(&t, 500), "fwd = anchor");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1400, arlo_caltab_pwm_for_cps(&t, -500), "rev = mirror");
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        3000, arlo_caltab_pwm_for_cps(&t, 500) + arlo_caltab_pwm_for_cps(&t, -500), "symmetry");
}

/* Identity fallback (§6 amendment v0.10, n = 0): pwm = 1500 +
 * round(500·|cps| / 4100) — nominal full scale (4100 cps at the frozen
 * kinematics defaults) maps to the ±500 µs band edges, clamped to
 * [1000, 2000]; mirror-symmetric by construction (sign applied on
 * output). */
static void test_identity_fallback(void) {
    arlo_caltab_t t;
    arlo_caltab_load(&t, 0, NULL, NULL);
    /* Neutral anchor: 0 cps -> 1500 µs. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(1500, arlo_caltab_pwm_for_cps(&t, 0), "center");
    /* Slope: nominal full scale maps to the band edge — 4100 cps -> +500 µs. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(2000, arlo_caltab_pwm_for_cps(&t, 4100), "full scale fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1000, arlo_caltab_pwm_for_cps(&t, -4100), "full scale rev");
    /* Mid-scale slope ~0.122 µs/cps: 500 cps -> 1500 + round(250000/4100) = 1561. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(1561, arlo_caltab_pwm_for_cps(&t, 500), "500 cps fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1439, arlo_caltab_pwm_for_cps(&t, -500), "500 cps rev");
    /* Clamp bounds: beyond full scale saturates at the ±500 µs band edges. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(2000, arlo_caltab_pwm_for_cps(&t, 8000), "clamp fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1000, arlo_caltab_pwm_for_cps(&t, -8000), "clamp rev");
    TEST_ASSERT_EQUAL_INT_MESSAGE(2000, arlo_caltab_pwm_for_cps(&t, 32767), "i16 max fwd");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1000, arlo_caltab_pwm_for_cps(&t, -32767), "i16 min rev");
    /* Mirror symmetry: pwm(+m) + pwm(-m) = 3000 for every magnitude. */
    for (int32_t m = 0; m <= 8000; m += 37) {
        char where[48];
        int16_t fwd = arlo_caltab_pwm_for_cps(&t, (int16_t)m);
        int16_t rev = arlo_caltab_pwm_for_cps(&t, (int16_t)-m);
        snprintf(where, sizeof where, "symmetry at m=%d", (int)m);
        TEST_ASSERT_EQUAL_INT_MESSAGE(3000, (int)fwd + (int)rev, where);
    }
}

/* Load guards: n > 16 falls back to identity; NULL table returns the
 * center. */
static void test_load_guards(void) {
    arlo_caltab_t t;
    arlo_caltab_load(&t, 17, ref_pwm, ref_cps);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, t.n, "n > 16 -> identity");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1512, arlo_caltab_pwm_for_cps(&t, 100), "identity active");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1500, arlo_caltab_pwm_for_cps(NULL, 1234), "NULL -> center");
}

/* ------------------------------------------------------ validator cases -- */

static void test_validator_accepts_valid_tables(void) {
    arlo_cal_write_table_fields_t f;
    /* Asymmetric sides, both inside the [1500, 2000] domain. */
    build_payload(&f, REF_N, ref_pwm, ref_cps, 3, ref_pwm, ref_cps);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, arlo_caltab_validate_write_table(&f), "valid table");
    /* Domain boundaries 1500 and 2000 are accepted. */
    build_payload(&f, 2, ref_pwm, ref_cps, 2, ref_pwm, ref_cps);
    f.pwm_l_us[0] = 1500;
    f.pwm_l_us[1] = 2000;
    f.pwm_r_us[0] = 1500;
    f.pwm_r_us[1] = 2000;
    f.cps_l[0] = 0;
    f.cps_l[1] = 8000;
    f.cps_r[0] = 0;
    f.cps_r[1] = 8000;
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, arlo_caltab_validate_write_table(&f), "domain bounds ok");
}

/* n = 0 on both sides is the identity-fallback payload (§6): accepted
 * (with a matching CRC). */
static void test_validator_accepts_identity_payload(void) {
    arlo_cal_write_table_fields_t f;
    build_payload(&f, 0, NULL, NULL, 0, NULL, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, arlo_caltab_validate_write_table(&f), "identity accepted");
}

/* Core pwm-domain rule: any pwm point below 1500 µs is rejected — on
 * either side, at any index.
 *
 * Plan/decision IDs: B4
 */
static void test_validator_rejects_sub_1500(void) {
    arlo_cal_write_table_fields_t f;
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.pwm_l_us[0] = 1499;
    stamp_crc(&f); /* rejected on the domain rule, not the CRC */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "1499 left rejected");
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.pwm_r_us[4] = 1200;
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "1200 right rejected");
    /* Sub-1500 with a corrected CRC: still rejected (domain, not CRC). */
    build_payload(&f, 2, ref_pwm, ref_cps, 1, ref_pwm, ref_cps);
    f.pwm_l_us[0] = 1000;
    f.pwm_l_us[1] = 1600;
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f),
                                  "sub-1500 with valid CRC rejected");
}

static void test_validator_rejects_out_of_domain_high(void) {
    arlo_cal_write_table_fields_t f;
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.pwm_l_us[REF_N - 1] = 2001;
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "2001 rejected");
}

static void test_validator_rejects_non_monotonic(void) {
    arlo_cal_write_table_fields_t f;
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.pwm_l_us[2] = f.pwm_l_us[3]; /* equal neighbours: not strictly increasing */
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "equal pwm rejected");
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.pwm_r_us[3] = f.pwm_r_us[2] - 1; /* decreasing */
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "decreasing rejected");
}

/* cal-capture §5.3: the inverse (CPS→PWM) lookup must be single-valued,
 * so the validator rejects cps plateaus and decreases on either side —
 * strict monotonicity applies to BOTH arrays, not just pwm. */
static void test_validator_rejects_non_monotonic_cps(void) {
    arlo_cal_write_table_fields_t f;
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.cps_l[3] = f.cps_l[2]; /* plateau: two points share a cps value */
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "cps plateau rejected");
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.cps_r[4] = f.cps_r[3] - 1; /* decreasing */
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "cps decrease rejected");
    /* A cps plateau at zero (two deadband points) is still a plateau: the
     * capture tool collapses the zero run to a single anchor (§5.2) for
     * exactly this reason. */
    build_payload(&f, 3, ref_pwm, ref_cps, 1, ref_pwm, ref_cps);
    f.cps_l[1] = 0;
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f),
                                  "cps zero plateau rejected");
}

static void test_validator_rejects_cps_range(void) {
    arlo_cal_write_table_fields_t f;
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.cps_l[5] = 8001;
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "cps 8001 rejected");
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.cps_r[0] = -1;
    stamp_crc(&f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "cps -1 rejected");
}

static void test_validator_rejects_bad_crc(void) {
    arlo_cal_write_table_fields_t f;
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.table_crc = (uint16_t)(f.table_crc ^ 0x00FFU);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "bad crc rejected");
}

static void test_validator_rejects_bad_n_and_null(void) {
    arlo_cal_write_table_fields_t f;
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.n_left = 17;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f), "n=17 rejected");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(NULL), "NULL rejected");
}

/* The golden codec vector (protocol/vectors/cal_write_table.json) is a
 * legacy table: pwm starts at 1000 with a valid table_crc. The validator
 * domain must reject it on the pwm rule alone.
 *
 * Plan/decision IDs: B4
 */
static void test_validator_rejects_golden_pre_b4_table(void) {
    arlo_cal_write_table_fields_t f;
    static const int16_t p_l[16] = {1000, 1066, 1133, 1200, 1266, 1333, 1400, 1466,
                                    1533, 1600, 1666, 1733, 1800, 1866, 1933, 2000};
    static const int16_t c_l[16] = {0,    500,  1000, 1500, 2000, 2500, 3000, 3500,
                                    4000, 4500, 5000, 5500, 6000, 6500, 7000, 7500};
    static const int16_t p_r[16] = {1000, 1070, 1140, 1210, 1280, 1350, 1420, 1490,
                                    1560, 1630, 1700, 1770, 1840, 1910, 1980, 2000};
    static const int16_t c_r[16] = {0,    480,  960,  1440, 1920, 2400, 2880, 3360,
                                    3840, 4320, 4800, 5280, 5760, 6240, 6720, 7200};
    build_payload(&f, 16, p_l, c_l, 16, p_r, c_r);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(26377U, f.table_crc, "golden CRC reproduced");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, arlo_caltab_validate_write_table(&f),
                                  "legacy pre-domain table rejected");
}

/* --------------------------------------------------- session wiring ----- */

/* A valid CAL_WRITE_TABLE payload is handed to the dispatcher: session
 * returns UNHANDLED, occupies the pending slot, emits nothing. */
static void test_session_valid_table_dispatched(void) {
    arlo_cal_write_table_fields_t f;
    uint8_t body[ARLO_CAL_WRITE_TABLE_BODY_BYTES];
    size_t n;
    session_hello();
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    n = encode_payload(&f, body, sizeof body);
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_UNHANDLED,
        arlo_session_handle(&session, ARLO_MSG_CAL_WRITE_TABLE, 0x42, body, n),
        "valid table goes to dispatcher");
    uint8_t pmsg = 0, pseq = 0;
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, arlo_session_pending(&session, &pmsg, &pseq),
                                  "pending slot occupied");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_CAL_WRITE_TABLE, pmsg, "pending id");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0x42, pseq, "pending seq");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "session emits nothing for a valid table");
}

/* A decodable-but-invalid payload is NACK(BAD_PAYLOAD) (err 2) inside the
 * session; the dispatcher never sees it and the slot stays free. */
static void test_session_rejects_invalid_table(void) {
    arlo_cal_write_table_fields_t f;
    uint8_t body[ARLO_CAL_WRITE_TABLE_BODY_BYTES];
    size_t n;
    session_hello();
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.pwm_l_us[0] = 1499; /* sub-1500: domain rejection */
    n = encode_payload(&f, body, sizeof body);
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED,
        arlo_session_handle(&session, ARLO_MSG_CAL_WRITE_TABLE, 0x43, body, n),
        "invalid table consumed by the session");
    expect_nack(0, ARLO_MSG_CAL_WRITE_TABLE, 0x43, ARLO_NACK_BAD_PAYLOAD);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, cap.count, "exactly one NACK");
    expect_no_pending("rejected table frees nothing downstream");
}

/* Bad CRC is rejected the same way (validator covers §6 CRC too). */
static void test_session_rejects_bad_crc_table(void) {
    arlo_cal_write_table_fields_t f;
    uint8_t body[ARLO_CAL_WRITE_TABLE_BODY_BYTES];
    size_t n;
    session_hello();
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.table_crc = (uint16_t)(f.table_crc ^ 0x1234U);
    n = encode_payload(&f, body, sizeof body);
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED,
        arlo_session_handle(&session, ARLO_MSG_CAL_WRITE_TABLE, 0x44, body, n),
        "bad-CRC table consumed");
    expect_nack(0, ARLO_MSG_CAL_WRITE_TABLE, 0x44, ARLO_NACK_BAD_PAYLOAD);
}

/* An undecodable body keeps the dispatcher-ownership contract: the
 * session does not inspect dispatcher payloads it cannot parse — the
 * dispatcher owns the malformed-body NACK. */
static void test_session_undecodable_body_passthrough(void) {
    session_hello();
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_UNHANDLED,
        arlo_session_handle(&session, ARLO_MSG_CAL_WRITE_TABLE, 0x45, NULL, 0),
        "undecodable body stays dispatcher-owned");
    uint8_t pmsg = 0, pseq = 0;
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, arlo_session_pending(&session, &pmsg, &pseq), "pending");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_CAL_WRITE_TABLE, pmsg, "pending id");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, cap.count, "nothing emitted");
}

/* The pre-HELLO gate still wins: CAL_WRITE_TABLE before HELLO is
 * NACK(NOT_READY), not a validator NACK. */
static void test_session_pre_hello_gate_first(void) {
    arlo_cal_write_table_fields_t f;
    uint8_t body[ARLO_CAL_WRITE_TABLE_BODY_BYTES];
    size_t n;
    build_payload(&f, REF_N, ref_pwm, ref_cps, REF_N, ref_pwm, ref_cps);
    f.pwm_l_us[0] = 1499;
    n = encode_payload(&f, body, sizeof body);
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_SESSION_HANDLED,
        arlo_session_handle(&session, ARLO_MSG_CAL_WRITE_TABLE, 0x46, body, n),
        "pre-HELLO consumed");
    expect_nack(0, ARLO_MSG_CAL_WRITE_TABLE, 0x46, ARLO_NACK_NOT_READY);
}

/* ------------------------------------------------------------- main ----- */

#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_mirror_symmetry_zero_and_extremes);
    RUN_CASE(test_mirror_zero_is_anchor);
    RUN_CASE(test_anchor_above_neutral_creep_at_knee);
    RUN_CASE(test_mirror_extremes_and_clamp);
    RUN_CASE(test_mirror_interpolation);
    RUN_CASE(test_mirror_monotonic_sweep);
    RUN_CASE(test_mirror_single_point);
    RUN_CASE(test_identity_fallback);
    RUN_CASE(test_load_guards);
    RUN_CASE(test_validator_accepts_valid_tables);
    RUN_CASE(test_validator_accepts_identity_payload);
    RUN_CASE(test_validator_rejects_sub_1500);
    RUN_CASE(test_validator_rejects_out_of_domain_high);
    RUN_CASE(test_validator_rejects_non_monotonic);
    RUN_CASE(test_validator_rejects_non_monotonic_cps);
    RUN_CASE(test_validator_rejects_cps_range);
    RUN_CASE(test_validator_rejects_bad_crc);
    RUN_CASE(test_validator_rejects_bad_n_and_null);
    RUN_CASE(test_validator_rejects_golden_pre_b4_table);
    RUN_CASE(test_session_valid_table_dispatched);
    RUN_CASE(test_session_rejects_invalid_table);
    RUN_CASE(test_session_rejects_bad_crc_table);
    RUN_CASE(test_session_undecodable_body_passthrough);
    RUN_CASE(test_session_pre_hello_gate_first);
    return (int)UNITY_END();
}
