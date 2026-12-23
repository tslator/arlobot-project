/* test_vectors.c — C replay of the protocol/vectors golden corpus (bead
 * workspace-x85.1.2, plan §7 C1b).
 *
 * For every golden vector (the per-message files listed by index.json, plus
 * the envelope_edge.json groups):
 *   - build the arlo_<msg>_fields_t from the vector's "fields" object,
 *     arlo_<msg>_encode it, and require the body to match the bytes between
 *     msg_id|seq and crc16 in hex_payload;
 *   - arlo_frame_encode(msg_id, seq, body) must reproduce hex_wire exactly
 *     (COBS-framed, 0x00-delimited);
 *   - arlo_frame_decode(hex_wire) must recover msg_id/seq/body, and
 *     arlo_<msg>_decode must recover the vector's field values.
 * For every negatives.json case: decode-side cases feed hex_wire to
 * arlo_frame_decode, encode-side oversized_payload cases feed hex_body to
 * arlo_frame_encode; both must return the expected_codec_error value.
 *
 * The JSON reader below is a minimal, test-local parser scoped to the fixed
 * vector schemas (objects, arrays, strings with escapes, bare number tokens,
 * true/false/null). Vendoring a JSON library is a flagged deviation, so none
 * is used here.
 *
 * The vectors directory is injected as ARLO_VECTORS_DIR by
 * firmware/CMakeLists.txt.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arlobot_codec.h"
#include "unity.h"

#ifndef ARLO_VECTORS_DIR
#error "ARLO_VECTORS_DIR must be defined (path to protocol/vectors)"
#endif

void setUp(void) {}
void tearDown(void) {}

/* ------------------------------------------------------------------ JSON -- */

typedef struct jval jval;

typedef enum {
    JV_NULL,
    JV_BOOL,
    JV_NUM,
    JV_STR,
    JV_ARR,
    JV_OBJ
} jkind;

struct jval {
    jkind kind;
    int boolean; /* JV_BOOL */
    char *text;  /* JV_STR: decoded text; JV_NUM: raw token */
    jval **kids; /* JV_ARR: elements; JV_OBJ: values */
    char **keys; /* JV_OBJ: keys, parallel to kids */
    size_t n;
};

typedef struct {
    const char *p;
    const char *end;
} jparser;

/* Current parse buffer base, for error offsets only. */
static const char *g_file;

/* Schema violations are harness errors, not codec failures: exit(2) loudly. */
static void jdie(const jparser *jp, const char *what) {
    fprintf(stderr, "test_vectors: JSON parse error: %s at offset %zu\n", what,
            jp ? (size_t)(jp->p - g_file) : 0U);
    exit(2);
}

static void *xmalloc(size_t n) {
    void *p = malloc(n);
    if (p == NULL) {
        fprintf(stderr, "test_vectors: out of memory\n");
        exit(2);
    }
    return p;
}

static void skip_ws(jparser *jp) {
    while (jp->p < jp->end &&
           (*jp->p == ' ' || *jp->p == '\t' || *jp->p == '\n' || *jp->p == '\r')) {
        jp->p++;
    }
}

static int jpeek(const jparser *jp) {
    return jp->p < jp->end ? (unsigned char)*jp->p : -1;
}

static int jtake(jparser *jp, int c) {
    if (jpeek(jp) == c) {
        jp->p++;
        return 1;
    }
    return 0;
}

static unsigned parse_hex4(jparser *jp) {
    unsigned v = 0;
    int i;
    for (i = 0; i < 4; i++) {
        int c = jpeek(jp);
        v <<= 4;
        if (c >= '0' && c <= '9') {
            v |= (unsigned)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            v |= (unsigned)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            v |= (unsigned)(c - 'A' + 10);
        } else {
            jdie(jp, "bad \\u escape");
        }
        jp->p++;
    }
    return v;
}

/* Parse a string literal (opening quote not yet consumed) into a fresh
 * NUL-terminated buffer; \uXXXX (BMP only) is encoded as UTF-8. */
static char *parse_string(jparser *jp) {
    size_t cap = 32, len = 0;
    char *buf = xmalloc(cap);
    if (!jtake(jp, '"')) {
        jdie(jp, "expected string");
    }
    for (;;) {
        int c;
        if (jp->p >= jp->end) {
            jdie(jp, "unterminated string");
        }
        c = (unsigned char)*jp->p++;
        if (c == '"') {
            break;
        }
        if (len + 4 >= cap) { /* room for 3-byte UTF-8 + NUL */
            cap *= 2;
            buf = realloc(buf, cap);
            if (buf == NULL) {
                jdie(jp, "out of memory");
            }
        }
        if (c != '\\') {
            buf[len++] = (char)c;
            continue;
        }
        if (jp->p >= jp->end) {
            jdie(jp, "unterminated escape");
        }
        c = (unsigned char)*jp->p++;
        switch (c) {
        case '"':
            buf[len++] = '"';
            break;
        case '\\':
            buf[len++] = '\\';
            break;
        case '/':
            buf[len++] = '/';
            break;
        case 'b':
            buf[len++] = '\b';
            break;
        case 'f':
            buf[len++] = '\f';
            break;
        case 'n':
            buf[len++] = '\n';
            break;
        case 'r':
            buf[len++] = '\r';
            break;
        case 't':
            buf[len++] = '\t';
            break;
        case 'u': {
            unsigned cp = parse_hex4(jp);
            if (cp < 0x80U) {
                buf[len++] = (char)cp;
            } else if (cp < 0x800U) {
                buf[len++] = (char)(0xC0U | (cp >> 6));
                buf[len++] = (char)(0x80U | (cp & 0x3FU));
            } else {
                buf[len++] = (char)(0xE0U | (cp >> 12));
                buf[len++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
                buf[len++] = (char)(0x80U | (cp & 0x3FU));
            }
            break;
        }
        default:
            jdie(jp, "bad escape");
        }
    }
    buf[len] = '\0';
    return buf;
}

static jval *new_val(jkind kind) {
    jval *v = xmalloc(sizeof *v);
    memset(v, 0, sizeof *v);
    v->kind = kind;
    return v;
}

static void push_kid(jparser *jp, jval *v, char *key, jval *kid) {
    v->kids = realloc(v->kids, (v->n + 1) * sizeof *v->kids);
    if (v->kids == NULL) {
        jdie(jp, "out of memory");
    }
    v->kids[v->n] = kid;
    if (key != NULL) {
        v->keys = realloc(v->keys, (v->n + 1) * sizeof *v->keys);
        if (v->keys == NULL) {
            jdie(jp, "out of memory");
        }
        v->keys[v->n] = key;
    }
    v->n++;
}

static jval *parse_value(jparser *jp);

static jval *parse_number(jparser *jp) {
    const char *start = jp->p;
    jval *v;
    while (jp->p < jp->end && (strchr("-+0123456789.eE", *jp->p) != NULL)) {
        jp->p++;
    }
    if (jp->p == start) {
        jdie(jp, "empty number");
    }
    v = new_val(JV_NUM);
    v->text = xmalloc((size_t)(jp->p - start) + 1);
    memcpy(v->text, start, (size_t)(jp->p - start));
    v->text[jp->p - start] = '\0';
    return v;
}

static jval *parse_value(jparser *jp) {
    skip_ws(jp);
    if (jpeek(jp) == '"') {
        jval *v = new_val(JV_STR);
        v->text = parse_string(jp);
        return v;
    }
    if (jpeek(jp) == '[') {
        jval *v = new_val(JV_ARR);
        jp->p++;
        skip_ws(jp);
        if (jtake(jp, ']')) {
            return v;
        }
        for (;;) {
            push_kid(jp, v, NULL, parse_value(jp));
            skip_ws(jp);
            if (jtake(jp, ',')) {
                continue;
            }
            if (jtake(jp, ']')) {
                return v;
            }
            jdie(jp, "expected , or ] in array");
        }
    }
    if (jpeek(jp) == '{') {
        jval *v = new_val(JV_OBJ);
        jp->p++;
        skip_ws(jp);
        if (jtake(jp, '}')) {
            return v;
        }
        for (;;) {
            char *key;
            jval *kid;
            skip_ws(jp);
            key = parse_string(jp);
            skip_ws(jp);
            if (!jtake(jp, ':')) {
                jdie(jp, "expected : in object");
            }
            kid = parse_value(jp);
            push_kid(jp, v, key, kid);
            skip_ws(jp);
            if (jtake(jp, ',')) {
                continue;
            }
            if (jtake(jp, '}')) {
                return v;
            }
            jdie(jp, "expected , or } in object");
        }
    }
    if (jp->end - jp->p >= 4 && strncmp(jp->p, "true", 4) == 0) {
        jp->p += 4;
        jval *v = new_val(JV_BOOL);
        v->boolean = 1;
        return v;
    }
    if (jp->end - jp->p >= 5 && strncmp(jp->p, "false", 5) == 0) {
        jp->p += 5;
        return new_val(JV_BOOL);
    }
    if (jp->end - jp->p >= 4 && strncmp(jp->p, "null", 4) == 0) {
        jp->p += 4;
        return new_val(JV_NULL);
    }
    if (jpeek(jp) == '-' || (jpeek(jp) >= '0' && jpeek(jp) <= '9')) {
        return parse_number(jp);
    }
    jdie(jp, "unexpected character");
    return NULL; /* not reached */
}

static const jval *jget(const jval *o, const char *key) {
    size_t i;
    if (o == NULL || o->kind != JV_OBJ) {
        return NULL;
    }
    for (i = 0; i < o->n; i++) {
        if (strcmp(o->keys[i], key) == 0) {
            return o->kids[i];
        }
    }
    return NULL;
}

static const jval *jneed(const jval *o, const char *key, const char *ctx) {
    const jval *v = jget(o, key);
    if (v == NULL) {
        fprintf(stderr, "test_vectors: missing key \"%s\" (%s)\n", key, ctx);
        exit(2);
    }
    return v;
}

static const char *jstr(const jval *v, const char *ctx) {
    if (v->kind != JV_STR) {
        fprintf(stderr, "test_vectors: expected string (%s)\n", ctx);
        exit(2);
    }
    return v->text;
}

static unsigned long long ju64(const jval *v, const char *ctx) {
    char *tail;
    unsigned long long u;
    if (v->kind != JV_NUM) {
        fprintf(stderr, "test_vectors: expected number (%s)\n", ctx);
        exit(2);
    }
    u = strtoull(v->text, &tail, 10);
    if (*tail != '\0') {
        fprintf(stderr, "test_vectors: bad number \"%s\" (%s)\n", v->text, ctx);
        exit(2);
    }
    return u;
}

static long long ji64(const jval *v, const char *ctx) {
    char *tail;
    long long i;
    if (v->kind != JV_NUM) {
        fprintf(stderr, "test_vectors: expected number (%s)\n", ctx);
        exit(2);
    }
    i = strtoll(v->text, &tail, 10);
    if (*tail != '\0') {
        fprintf(stderr, "test_vectors: bad number \"%s\" (%s)\n", v->text, ctx);
        exit(2);
    }
    return i;
}

static float jf32(const jval *v, const char *ctx) {
    char *tail;
    float f;
    if (v->kind != JV_NUM) {
        fprintf(stderr, "test_vectors: expected number (%s)\n", ctx);
        exit(2);
    }
    f = strtof(v->text, &tail);
    if (*tail != '\0') {
        fprintf(stderr, "test_vectors: bad number \"%s\" (%s)\n", v->text, ctx);
        exit(2);
    }
    return f;
}

/* Parse a "0x.." hex id string (msg_id fields in the corpus). */
static unsigned long hexid(const jval *v, const char *ctx) {
    char *tail;
    unsigned long u = strtoul(jstr(v, ctx), &tail, 0);
    if (*tail != '\0') {
        fprintf(stderr, "test_vectors: bad hex id (%s)\n", ctx);
        exit(2);
    }
    return u;
}

/* Decode a hex string into out; returns the byte count. Harness-aborts on
 * malformed input or overflow. */
static size_t unhex(const char *hex, uint8_t *out, size_t cap) {
    size_t len = strlen(hex), i;
    if (len % 2U != 0U || len / 2U > cap) {
        fprintf(stderr, "test_vectors: bad hex string length %zu\n", len);
        exit(2);
    }
    for (i = 0; i < len / 2U; i++) {
        char b[3];
        char *tail;
        unsigned long v;
        b[0] = hex[2 * i];
        b[1] = hex[2 * i + 1];
        b[2] = '\0';
        v = strtoul(b, &tail, 16);
        if (*tail != '\0' || v > 0xFFUL) {
            fprintf(stderr, "test_vectors: bad hex byte \"%s\"\n", b);
            exit(2);
        }
        out[i] = (uint8_t)v;
    }
    return len / 2U;
}

/* Read a whole file from ARLO_VECTORS_DIR and parse it. Leaks by design:
 * one-shot host test binary. */
static const jval *load_json(const char *name) {
    char path[512];
    FILE *f;
    long sz;
    char *buf;
    jparser jp;
    jval *root;
    snprintf(path, sizeof path, "%s/%s", ARLO_VECTORS_DIR, name);
    f = fopen(path, "rb");
    if (f == NULL) {
        fprintf(stderr, "test_vectors: cannot open %s\n", path);
        exit(2);
    }
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0) {
        fprintf(stderr, "test_vectors: cannot size %s\n", path);
        exit(2);
    }
    rewind(f);
    buf = xmalloc((size_t)sz + 1);
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "test_vectors: short read %s\n", path);
        exit(2);
    }
    buf[sz] = '\0';
    fclose(f);
    g_file = buf;
    jp.p = buf;
    jp.end = buf + sz;
    root = parse_value(&jp);
    skip_ws(&jp);
    if (jp.p != jp.end) {
        jdie(&jp, "trailing content");
    }
    return root;
}

/* ------------------------------------------------- field descriptors ---- */

/* Maps one JSON "fields" key onto one arlo_<msg>_fields_t member so the
 * generic fill/compare below can drive any message codec. */
typedef enum {
    FT_U8,
    FT_U16,
    FT_U32,
    FT_I16,
    FT_I32,
    FT_F32,
    FT_STR,
    FT_U8ARR,
    FT_I16ARR
} fkind;

typedef struct {
    const char *name;
    size_t off;   /* byte offset of the member in the fields struct */
    size_t count; /* elements: 1 for scalars, array length for arrays/strings */
    fkind kind;
} fdesc;

#define F_U8(S, m) {#m, offsetof(S, m), 1, FT_U8}
#define F_U16(S, m) {#m, offsetof(S, m), 1, FT_U16}
#define F_U32(S, m) {#m, offsetof(S, m), 1, FT_U32}
#define F_I16(S, m) {#m, offsetof(S, m), 1, FT_I16}
#define F_I32(S, m) {#m, offsetof(S, m), 1, FT_I32}
#define F_F32(S, m) {#m, offsetof(S, m), 1, FT_F32}
#define F_STR(S, m) {#m, offsetof(S, m), sizeof(((S *)0)->m), FT_STR}
#define F_U8ARR(S, m) {#m, offsetof(S, m), sizeof(((S *)0)->m), FT_U8ARR}
#define F_I16ARR(S, m) {#m, offsetof(S, m), sizeof(((S *)0)->m) / sizeof(int16_t), FT_I16ARR}
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* Type-erased encode/decode wrappers around the generated per-message API. */
#define WRAP_CODEC(lower)                                                                          \
    static int enc_##lower(const void *f, uint8_t *b, size_t c, size_t *n) {                       \
        return arlo_##lower##_encode((const arlo_##lower##_fields_t *)f, b, c, n);                 \
    }                                                                                              \
    static int dec_##lower(const uint8_t *b, size_t n, void *o) {                                  \
        return arlo_##lower##_decode(b, n, (arlo_##lower##_fields_t *)o);                          \
    }

WRAP_CODEC(hello)
WRAP_CODEC(hello_ack)
WRAP_CODEC(ping)
WRAP_CODEC(pong)
WRAP_CODEC(ack)
WRAP_CODEC(nack)
WRAP_CODEC(reset)
WRAP_CODEC(nvm_erase)
WRAP_CODEC(cmd_vel)
WRAP_CODEC(set_mode)
WRAP_CODEC(estop)
WRAP_CODEC(estop_clear)
WRAP_CODEC(odom_clear)
WRAP_CODEC(enc_clear)
WRAP_CODEC(status)
WRAP_CODEC(odom)
WRAP_CODEC(encoders)
WRAP_CODEC(sample)
WRAP_CODEC(cal_get_table)
WRAP_CODEC(cal_table)
WRAP_CODEC(cal_write_table)
WRAP_CODEC(cal_clear)
WRAP_CODEC(raw_motor)
WRAP_CODEC(cfg_get)
WRAP_CODEC(cfg_snapshot)
WRAP_CODEC(cfg_set)
WRAP_CODEC(cfg_save)
WRAP_CODEC(cfg_load)
WRAP_CODEC(cfg_clear)
WRAP_CODEC(fault)
WRAP_CODEC(fault_get)

static const fdesc hello_fields[] = {F_U8(arlo_hello_fields_t, major),
                                     F_U8(arlo_hello_fields_t, minor),
                                     F_STR(arlo_hello_fields_t, host_id)};
static const fdesc hello_ack_fields[] = {
    F_U8(arlo_hello_ack_fields_t, major),     F_U8(arlo_hello_ack_fields_t, minor),
    F_U8(arlo_hello_ack_fields_t, fw_maj),    F_U8(arlo_hello_ack_fields_t, fw_min),
    F_U8(arlo_hello_ack_fields_t, fw_patch),  F_U32(arlo_hello_ack_fields_t, board_id),
    F_U16(arlo_hello_ack_fields_t, caps),     F_U8(arlo_hello_ack_fields_t, max_sample_hz),
    F_STR(arlo_hello_ack_fields_t, git_hash), F_U32(arlo_hello_ack_fields_t, build_date)};
static const fdesc ping_fields[] = {F_U32(arlo_ping_fields_t, t_ms)};
static const fdesc pong_fields[] = {F_U32(arlo_pong_fields_t, t_ms)};
static const fdesc ack_fields[] = {F_U8(arlo_ack_fields_t, ref_id),
                                   F_U8(arlo_ack_fields_t, ref_seq)};
static const fdesc nack_fields[] = {F_U8(arlo_nack_fields_t, ref_id),
                                    F_U8(arlo_nack_fields_t, ref_seq),
                                    F_U8(arlo_nack_fields_t, err_code)};
static const fdesc reset_fields[] = {F_U32(arlo_reset_fields_t, magic)};
static const fdesc nvm_erase_fields[] = {F_U32(arlo_nvm_erase_fields_t, magic)};
static const fdesc cmd_vel_fields[] = {F_F32(arlo_cmd_vel_fields_t, v_m_s),
                                       F_F32(arlo_cmd_vel_fields_t, w_rad_s)};
static const fdesc set_mode_fields[] = {F_U8(arlo_set_mode_fields_t, mode)};
static const fdesc estop_clear_fields[] = {F_U32(arlo_estop_clear_fields_t, magic)};
static const fdesc status_fields[] = {
    F_U8(arlo_status_fields_t, mode),           F_U16(arlo_status_fields_t, flags),
    F_U16(arlo_status_fields_t, cmd_age_ms),    F_F32(arlo_status_fields_t, v_cmd),
    F_F32(arlo_status_fields_t, w_cmd),         F_F32(arlo_status_fields_t, v_meas),
    F_F32(arlo_status_fields_t, w_meas),        F_U32(arlo_status_fields_t, uptime_ms),
    F_U16(arlo_status_fields_t, packet_number), F_U16(arlo_status_fields_t, resync_count)};
static const fdesc odom_fields[] = {
    F_F32(arlo_odom_fields_t, x),     F_F32(arlo_odom_fields_t, y),
    F_F32(arlo_odom_fields_t, theta), F_F32(arlo_odom_fields_t, v),
    F_F32(arlo_odom_fields_t, w),     F_I32(arlo_odom_fields_t, enc_l),
    F_I32(arlo_odom_fields_t, enc_r), F_U32(arlo_odom_fields_t, t_ms)};
static const fdesc encoders_fields[] = {
    F_I32(arlo_encoders_fields_t, enc_l), F_I32(arlo_encoders_fields_t, enc_r),
    F_I32(arlo_encoders_fields_t, cps_l), F_I32(arlo_encoders_fields_t, cps_r),
    F_U32(arlo_encoders_fields_t, t_ms)};
static const fdesc sample_fields[] = {
    F_U32(arlo_sample_fields_t, t_ms),     F_I16(arlo_sample_fields_t, pwm_l_us),
    F_I16(arlo_sample_fields_t, pwm_r_us), F_I16(arlo_sample_fields_t, cps_l),
    F_I16(arlo_sample_fields_t, cps_r),    F_I16(arlo_sample_fields_t, tgt_cps_l),
    F_I16(arlo_sample_fields_t, tgt_cps_r)};
#define CAL_TABLE_FIELDS(S)                                                                        \
    {F_U8(S, n_left),    F_U8(S, n_right),      F_U8ARR(S, reserved), F_I16ARR(S, pwm_l_us),       \
     F_I16ARR(S, cps_l), F_I16ARR(S, pwm_r_us), F_I16ARR(S, cps_r),   F_U16(S, table_crc)}
static const fdesc cal_table_fields[] = CAL_TABLE_FIELDS(arlo_cal_table_fields_t);
static const fdesc cal_write_table_fields[] = CAL_TABLE_FIELDS(arlo_cal_write_table_fields_t);
static const fdesc cal_clear_fields[] = {F_U32(arlo_cal_clear_fields_t, magic)};
static const fdesc raw_motor_fields[] = {F_I16(arlo_raw_motor_fields_t, pwm_l_us),
                                         F_I16(arlo_raw_motor_fields_t, pwm_r_us)};
static const fdesc cfg_get_fields[] = {F_U16(arlo_cfg_get_fields_t, key)};
static const fdesc cfg_snapshot_fields[] = {F_U16(arlo_cfg_snapshot_fields_t, key),
                                            F_F32(arlo_cfg_snapshot_fields_t, value)};
static const fdesc cfg_set_fields[] = {F_U16(arlo_cfg_set_fields_t, key),
                                       F_F32(arlo_cfg_set_fields_t, value)};
static const fdesc cfg_save_fields[] = {F_U32(arlo_cfg_save_fields_t, magic)};
static const fdesc cfg_load_fields[] = {F_U32(arlo_cfg_load_fields_t, magic)};
static const fdesc cfg_clear_fields[] = {F_U32(arlo_cfg_clear_fields_t, magic)};
static const fdesc fault_fields[] = {F_U16(arlo_fault_fields_t, active_mask),
                                     F_U16(arlo_fault_fields_t, latched_mask),
                                     F_U16(arlo_fault_fields_t, event_count),
                                     F_U16(arlo_fault_fields_t, near_miss_count),
                                     F_U16(arlo_fault_fields_t, enc_spike_count),
                                     F_U16(arlo_fault_fields_t, cmd_reject_count),
                                     F_U32(arlo_fault_fields_t, t_ms)};

typedef struct {
    const char *name; /* corpus message name, e.g. "HELLO" */
    uint8_t msg_id;
    int (*enc)(const void *fields, uint8_t *body, size_t cap, size_t *len_out);
    int (*dec)(const uint8_t *body, size_t len, void *fields_out);
    const fdesc *fields;
    size_t n_fields;
} msg_codec;

#define CODEC_ENTRY(upper, lower)                                                                  \
    {#upper, ARLO_MSG_##upper, enc_##lower, dec_##lower, lower##_fields, ARRAY_LEN(lower##_fields)}
#define CODEC_ENTRY_EMPTY(upper, lower)                                                            \
    {#upper, ARLO_MSG_##upper, enc_##lower, dec_##lower, NULL, 0}

static const msg_codec codecs[] = {
    CODEC_ENTRY(HELLO, hello),
    CODEC_ENTRY(HELLO_ACK, hello_ack),
    CODEC_ENTRY(PING, ping),
    CODEC_ENTRY(PONG, pong),
    CODEC_ENTRY(ACK, ack),
    CODEC_ENTRY(NACK, nack),
    CODEC_ENTRY(RESET, reset),
    CODEC_ENTRY(NVM_ERASE, nvm_erase),
    CODEC_ENTRY(CMD_VEL, cmd_vel),
    CODEC_ENTRY(SET_MODE, set_mode),
    CODEC_ENTRY_EMPTY(ESTOP, estop),
    CODEC_ENTRY(ESTOP_CLEAR, estop_clear),
    CODEC_ENTRY_EMPTY(ODOM_CLEAR, odom_clear),
    CODEC_ENTRY_EMPTY(ENC_CLEAR, enc_clear),
    CODEC_ENTRY(STATUS, status),
    CODEC_ENTRY(ODOM, odom),
    CODEC_ENTRY(ENCODERS, encoders),
    CODEC_ENTRY(SAMPLE, sample),
    CODEC_ENTRY_EMPTY(CAL_GET_TABLE, cal_get_table),
    CODEC_ENTRY(CAL_TABLE, cal_table),
    CODEC_ENTRY(CAL_WRITE_TABLE, cal_write_table),
    CODEC_ENTRY(CAL_CLEAR, cal_clear),
    CODEC_ENTRY(RAW_MOTOR, raw_motor),
    CODEC_ENTRY(CFG_GET, cfg_get),
    CODEC_ENTRY(CFG_SNAPSHOT, cfg_snapshot),
    CODEC_ENTRY(CFG_SET, cfg_set),
    CODEC_ENTRY(CFG_SAVE, cfg_save),
    CODEC_ENTRY(CFG_LOAD, cfg_load),
    CODEC_ENTRY(CFG_CLEAR, cfg_clear),
    CODEC_ENTRY(FAULT, fault),
    CODEC_ENTRY_EMPTY(FAULT_GET, fault_get),
};

static const msg_codec *codec_for(const char *name, const char *ctx) {
    size_t i;
    for (i = 0; i < ARRAY_LEN(codecs); i++) {
        if (strcmp(codecs[i].name, name) == 0) {
            return &codecs[i];
        }
    }
    fprintf(stderr, "test_vectors: no codec registered for message \"%s\" (%s)\n", name, ctx);
    exit(2);
}

/* ------------------------------------------------ JSON <-> fields struct -- */

static uint32_t fbits(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static const jval *jfield(const jval *jf, const fdesc *f, const char *ctx) {
    const jval *v = jget(jf, f->name);
    if (v == NULL) {
        fprintf(stderr, "test_vectors: missing field \"%s\" (%s)\n", f->name, ctx);
        exit(2);
    }
    return v;
}

static void fill_fields(const msg_codec *mc, const jval *jf, void *st, const char *ctx) {
    size_t i, k;
    for (i = 0; i < mc->n_fields; i++) {
        const fdesc *f = &mc->fields[i];
        const jval *v = jfield(jf, f, ctx);
        char *base = (char *)st + f->off;
        switch (f->kind) {
        case FT_U8:
            *(uint8_t *)base = (uint8_t)ju64(v, ctx);
            break;
        case FT_U16:
            *(uint16_t *)base = (uint16_t)ju64(v, ctx);
            break;
        case FT_U32:
            *(uint32_t *)base = (uint32_t)ju64(v, ctx);
            break;
        case FT_I16:
            *(int16_t *)base = (int16_t)ji64(v, ctx);
            break;
        case FT_I32:
            *(int32_t *)base = (int32_t)ji64(v, ctx);
            break;
        case FT_F32:
            *(float *)base = jf32(v, ctx);
            break;
        case FT_STR: {
            const char *s = jstr(v, ctx);
            if (strlen(s) > f->count) {
                fprintf(stderr, "test_vectors: string too long for %s (%s)\n", f->name, ctx);
                exit(2);
            }
            memcpy(base, s, strlen(s)); /* rest stays zero from memset */
            break;
        }
        case FT_U8ARR:
            if (v->kind != JV_ARR || v->n != f->count) {
                fprintf(stderr, "test_vectors: %s must be a %zu-element array (%s)\n", f->name,
                        f->count, ctx);
                exit(2);
            }
            for (k = 0; k < f->count; k++)
                base[k] = (uint8_t)ju64(v->kids[k], ctx);
            break;
        case FT_I16ARR:
            if (v->kind != JV_ARR || v->n != f->count) {
                fprintf(stderr, "test_vectors: %s must be a %zu-element array (%s)\n", f->name,
                        f->count, ctx);
                exit(2);
            }
            for (k = 0; k < f->count; k++)
                ((int16_t *)base)[k] = (int16_t)ji64(v->kids[k], ctx);
            break;
        }
    }
}

static void compare_fields(const msg_codec *mc, const jval *jf, const void *st, const char *ctx) {
    size_t i, k;
    for (i = 0; i < mc->n_fields; i++) {
        const fdesc *f = &mc->fields[i];
        const jval *v = jfield(jf, f, ctx);
        const char *base = (const char *)st + f->off;
        char where[128];
        switch (f->kind) {
        case FT_U8:
            snprintf(where, sizeof where, "%s: %s", ctx, f->name);
            TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned)ju64(v, where), *(const uint8_t *)base, where);
            break;
        case FT_U16:
            snprintf(where, sizeof where, "%s: %s", ctx, f->name);
            TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned)ju64(v, where), *(const uint16_t *)base,
                                           where);
            break;
        case FT_U32:
            snprintf(where, sizeof where, "%s: %s", ctx, f->name);
            TEST_ASSERT_EQUAL_HEX32_MESSAGE((uint32_t)ju64(v, where), *(const uint32_t *)base,
                                            where);
            break;
        case FT_I16:
            snprintf(where, sizeof where, "%s: %s", ctx, f->name);
            TEST_ASSERT_EQUAL_INT_MESSAGE((int)ji64(v, where), *(const int16_t *)base, where);
            break;
        case FT_I32:
            snprintf(where, sizeof where, "%s: %s", ctx, f->name);
            TEST_ASSERT_EQUAL_INT_MESSAGE((int)ji64(v, where), *(const int32_t *)base, where);
            break;
        case FT_F32:
            /* Bit-exact: every corpus float is an exactly representable
             * float32, so strtof round-trips without tolerance. */
            snprintf(where, sizeof where, "%s: %s", ctx, f->name);
            TEST_ASSERT_EQUAL_HEX32_MESSAGE(fbits(jf32(v, where)), fbits(*(const float *)base),
                                            where);
            break;
        case FT_STR: {
            const char *want = jstr(v, ctx);
            for (k = 0; k < f->count; k++) {
                snprintf(where, sizeof where, "%s: %s[%u]", ctx, f->name, (unsigned)k);
                TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned char)want[k], (unsigned char)base[k],
                                               where);
            }
            break;
        }
        case FT_U8ARR:
            for (k = 0; k < f->count; k++) {
                snprintf(where, sizeof where, "%s: %s[%u]", ctx, f->name, (unsigned)k);
                TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned)ju64(v->kids[k], where),
                                               (unsigned char)base[k], where);
            }
            break;
        case FT_I16ARR:
            for (k = 0; k < f->count; k++) {
                snprintf(where, sizeof where, "%s: %s[%u]", ctx, f->name, (unsigned)k);
                TEST_ASSERT_EQUAL_INT_MESSAGE((int)ji64(v->kids[k], where),
                                              ((const int16_t *)base)[k], where);
            }
            break;
        }
    }
}

/* --------------------------------------------------------- case replay -- */

static void golden_case(const jval *c, const msg_codec *mc, const char *tag) {
    const jval *jf = jneed(c, "fields", tag);
    const char *hex_payload = jstr(jneed(c, "hex_payload", tag), tag);
    const char *hex_wire = jstr(jneed(c, "hex_wire", tag), tag);
    uint8_t pay[256], wire[256], want[256], body[256], body2[256];
    uint64_t st[64], out[64];
    char where[160];
    size_t pay_len, want_len, blen = 0, wlen = 0, blen2 = 0;
    uint8_t dmsg = 0, dseq = 0;
    int rc;

    /* Fill the fields struct from the JSON fields. */
    memset(st, 0, sizeof st);
    fill_fields(mc, jf, st, tag);

    /* Encode: struct -> body must equal the corpus body bytes. hex_payload
     * is msg_id|seq|body|crc16, so the body is pay[2 .. pay_len-4]. */
    pay_len = unhex(hex_payload, pay, sizeof pay);
    rc = mc->enc(st, body, sizeof body, &blen);
    snprintf(where, sizeof where, "%s: encode rc", tag);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, rc, where);
    snprintf(where, sizeof where, "%s: encoded body length", tag);
    TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned)(pay_len - 4U), (unsigned)blen, where);
    snprintf(where, sizeof where, "%s: encoded body bytes", tag);
    if (blen > 0)
        TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(pay + 2, body, blen, where);

    /* Frame: msg_id + seq + body -> wire must equal the corpus frame. */
    rc = arlo_frame_encode(wire, sizeof wire, &wlen, mc->msg_id,
                           (uint8_t)ju64(jneed(c, "seq", tag), tag), body, blen);
    snprintf(where, sizeof where, "%s: frame_encode rc", tag);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, rc, where);
    want_len = unhex(hex_wire, want, sizeof want);
    snprintf(where, sizeof where, "%s: wire length", tag);
    TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned)want_len, (unsigned)wlen, where);
    snprintf(where, sizeof where, "%s: wire bytes", tag);
    TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(want, wire, wlen, where);

    /* Decode frame: wire -> msg_id, seq, body. */
    rc = arlo_frame_decode(wire, wlen, &dmsg, &dseq, body2, sizeof body2, &blen2);
    snprintf(where, sizeof where, "%s: frame_decode rc", tag);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, rc, where);
    snprintf(where, sizeof where, "%s: decoded msg_id", tag);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(mc->msg_id, dmsg, where);
    snprintf(where, sizeof where, "%s: decoded seq", tag);
    TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned)pay[1], dseq, where);
    snprintf(where, sizeof where, "%s: decoded body length", tag);
    TEST_ASSERT_EQUAL_UINT_MESSAGE((unsigned)blen, (unsigned)blen2, where);
    snprintf(where, sizeof where, "%s: decoded body bytes", tag);
    if (blen2 > 0)
        TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(body, body2, blen2, where);

    /* Decode body: bytes -> struct fields must match the JSON fields. */
    memset(out, 0, sizeof out);
    rc = mc->dec(body, blen, out);
    snprintf(where, sizeof where, "%s: decode rc", tag);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, rc, where);
    compare_fields(mc, jf, out, tag);
}

static void negative_case(const jval *c, const char *tag) {
    int expected = (int)ji64(jneed(jneed(c, "expected_codec_error", tag), "value", tag), tag);
    const jval *jh = jget(c, "hex_wire");
    char where[160];
    if (jh != NULL) {
        /* Decode side: the raw wire frame must be rejected. */
        uint8_t raw[256], body[256];
        size_t n = unhex(jstr(jh, tag), raw, sizeof raw);
        uint8_t mid, seq;
        size_t len = 0;
        int rc = arlo_frame_decode(raw, n, &mid, &seq, body, sizeof body, &len);
        snprintf(where, sizeof where, "%s: decode error", tag);
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected, rc, where);
    } else {
        /* Encode side: an oversized body must be rejected before framing. */
        uint8_t body[512], dst[256];
        size_t n = unhex(jstr(jneed(c, "hex_body", tag), tag), body, sizeof body);
        size_t len = 0;
        int rc = arlo_frame_encode(dst, sizeof dst, &len, ARLO_MSG_PING, 0, body, n);
        snprintf(where, sizeof where, "%s: encode error", tag);
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected, rc, where);
    }
}

/* ------------------------------------------------------------- runner --- */

static char g_label[192];
static const jval *g_case;
static const msg_codec *g_mc;

static void do_golden(void) {
    golden_case(g_case, g_mc, g_label);
}
static void do_negative(void) {
    negative_case(g_case, g_label);
}

static void run_golden(const char *label, const jval *c, const msg_codec *mc) {
    snprintf(g_label, sizeof g_label, "%s", label);
    g_case = c;
    g_mc = mc;
    UnityDefaultTestRun(do_golden, g_label, 0);
}

static void run_negative(const char *label, const jval *c) {
    snprintf(g_label, sizeof g_label, "%s", label);
    g_case = c;
    UnityDefaultTestRun(do_negative, g_label, 0);
}

static void replay_message_file(const char *fname) {
    const jval *root = load_json(fname);
    const jval *cases = jneed(root, "vectors", fname);
    const jval *mid = jneed(root, "msg_id", fname);
    const msg_codec *mc = codec_for(jstr(jneed(root, "message", fname), fname), fname);
    size_t k;
    if (cases->kind != JV_ARR) {
        fprintf(stderr, "test_vectors: %s has no vectors array\n", fname);
        exit(2);
    }
    if (hexid(mid, fname) != mc->msg_id) {
        fprintf(stderr, "test_vectors: %s msg_id disagrees with codec registry\n", fname);
        exit(2);
    }
    for (k = 0; k < cases->n; k++) {
        char label[192];
        snprintf(label, sizeof label, "%s #%u", fname, (unsigned)k);
        run_golden(label, cases->kids[k], mc);
    }
}

static void replay_envelope_edges(void) {
    const char *fname = "envelope_edge.json";
    const jval *root = load_json(fname);
    const jval *groups = jneed(root, "groups", fname);
    size_t i, k;
    if (groups->kind != JV_ARR) {
        fprintf(stderr, "test_vectors: %s has no groups array\n", fname);
        exit(2);
    }
    for (i = 0; i < groups->n; i++) {
        const jval *g = groups->kids[i];
        const char *gname = jstr(jneed(g, "group", fname), fname);
        const jval *cases = jneed(g, "cases", fname);
        for (k = 0; k < cases->n; k++) {
            const jval *c = cases->kids[k];
            const msg_codec *mc = codec_for(jstr(jneed(c, "message", gname), gname), gname);
            char label[192];
            snprintf(label, sizeof label, "%s: %s #%u", fname, gname, (unsigned)k);
            run_golden(label, c, mc);
        }
    }
}

static void replay_negatives(void) {
    const char *fname = "negatives.json";
    const jval *root = load_json(fname);
    const jval *classes = jneed(root, "classes", fname);
    size_t i, k;
    if (classes->kind != JV_ARR) {
        fprintf(stderr, "test_vectors: %s has no classes array\n", fname);
        exit(2);
    }
    for (i = 0; i < classes->n; i++) {
        const jval *cls = classes->kids[i];
        const char *cname = jstr(jneed(cls, "class", fname), fname);
        const jval *cases = jneed(cls, "cases", fname);
        for (k = 0; k < cases->n; k++) {
            char label[192];
            snprintf(label, sizeof label, "%s: %s #%u", fname, cname, (unsigned)k);
            run_negative(label, cases->kids[k]);
        }
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    const jval *root = load_json("index.json");
    const jval *files = jneed(root, "files", "index.json");
    size_t i;
    if (files->kind != JV_ARR) {
        fprintf(stderr, "test_vectors: index.json has no files array\n");
        exit(2);
    }
    UNITY_BEGIN();
    for (i = 0; i < files->n; i++) {
        const jval *fe = files->kids[i];
        const char *fname = jstr(jneed(fe, "file", "index.json"), "index.json");
        /* envelope_edge.json is listed in the manifest but has a groups
         * layout; it is replayed separately below. */
        if (strcmp(fname, "envelope_edge.json") == 0)
            continue;
        replay_message_file(fname);
    }
    replay_envelope_edges();
    replay_negatives();
    return (int)UNITY_END();
}
