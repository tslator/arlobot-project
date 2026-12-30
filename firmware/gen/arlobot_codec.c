/* arlobot_codec.c — GENERATED FILE — DO NOT EDIT.
 *
 * Generated from protocol/spec.yaml by arlobot_codegen (repo-plan-v0 §4).
 * Frozen authority: docs/specs/arlobot-protocol-v0.md and
 * docs/specs/safety-v0.md; spec.yaml is their re-expression.
 */
#include "arlobot_codec.h"

/* CRC-16/CRC-16/CCITT-FALSE byte table (poly 0x1021, MSB-first). */
static const uint16_t arlo_crc16_table[256] = {
    0x0000, 0x1021, 0x2042, 0x3063, 0x4084, 0x50A5, 0x60C6, 0x70E7, 0x8108, 0x9129, 0xA14A, 0xB16B,
    0xC18C, 0xD1AD, 0xE1CE, 0xF1EF, 0x1231, 0x0210, 0x3273, 0x2252, 0x52B5, 0x4294, 0x72F7, 0x62D6,
    0x9339, 0x8318, 0xB37B, 0xA35A, 0xD3BD, 0xC39C, 0xF3FF, 0xE3DE, 0x2462, 0x3443, 0x0420, 0x1401,
    0x64E6, 0x74C7, 0x44A4, 0x5485, 0xA56A, 0xB54B, 0x8528, 0x9509, 0xE5EE, 0xF5CF, 0xC5AC, 0xD58D,
    0x3653, 0x2672, 0x1611, 0x0630, 0x76D7, 0x66F6, 0x5695, 0x46B4, 0xB75B, 0xA77A, 0x9719, 0x8738,
    0xF7DF, 0xE7FE, 0xD79D, 0xC7BC, 0x48C4, 0x58E5, 0x6886, 0x78A7, 0x0840, 0x1861, 0x2802, 0x3823,
    0xC9CC, 0xD9ED, 0xE98E, 0xF9AF, 0x8948, 0x9969, 0xA90A, 0xB92B, 0x5AF5, 0x4AD4, 0x7AB7, 0x6A96,
    0x1A71, 0x0A50, 0x3A33, 0x2A12, 0xDBFD, 0xCBDC, 0xFBBF, 0xEB9E, 0x9B79, 0x8B58, 0xBB3B, 0xAB1A,
    0x6CA6, 0x7C87, 0x4CE4, 0x5CC5, 0x2C22, 0x3C03, 0x0C60, 0x1C41, 0xEDAE, 0xFD8F, 0xCDEC, 0xDDCD,
    0xAD2A, 0xBD0B, 0x8D68, 0x9D49, 0x7E97, 0x6EB6, 0x5ED5, 0x4EF4, 0x3E13, 0x2E32, 0x1E51, 0x0E70,
    0xFF9F, 0xEFBE, 0xDFDD, 0xCFFC, 0xBF1B, 0xAF3A, 0x9F59, 0x8F78, 0x9188, 0x81A9, 0xB1CA, 0xA1EB,
    0xD10C, 0xC12D, 0xF14E, 0xE16F, 0x1080, 0x00A1, 0x30C2, 0x20E3, 0x5004, 0x4025, 0x7046, 0x6067,
    0x83B9, 0x9398, 0xA3FB, 0xB3DA, 0xC33D, 0xD31C, 0xE37F, 0xF35E, 0x02B1, 0x1290, 0x22F3, 0x32D2,
    0x4235, 0x5214, 0x6277, 0x7256, 0xB5EA, 0xA5CB, 0x95A8, 0x8589, 0xF56E, 0xE54F, 0xD52C, 0xC50D,
    0x34E2, 0x24C3, 0x14A0, 0x0481, 0x7466, 0x6447, 0x5424, 0x4405, 0xA7DB, 0xB7FA, 0x8799, 0x97B8,
    0xE75F, 0xF77E, 0xC71D, 0xD73C, 0x26D3, 0x36F2, 0x0691, 0x16B0, 0x6657, 0x7676, 0x4615, 0x5634,
    0xD94C, 0xC96D, 0xF90E, 0xE92F, 0x99C8, 0x89E9, 0xB98A, 0xA9AB, 0x5844, 0x4865, 0x7806, 0x6827,
    0x18C0, 0x08E1, 0x3882, 0x28A3, 0xCB7D, 0xDB5C, 0xEB3F, 0xFB1E, 0x8BF9, 0x9BD8, 0xABBB, 0xBB9A,
    0x4A75, 0x5A54, 0x6A37, 0x7A16, 0x0AF1, 0x1AD0, 0x2AB3, 0x3A92, 0xFD2E, 0xED0F, 0xDD6C, 0xCD4D,
    0xBDAA, 0xAD8B, 0x9DE8, 0x8DC9, 0x7C26, 0x6C07, 0x5C64, 0x4C45, 0x3CA2, 0x2C83, 0x1CE0, 0x0CC1,
    0xEF1F, 0xFF3E, 0xCF5D, 0xDF7C, 0xAF9B, 0xBFBA, 0x8FD9, 0x9FF8, 0x6E17, 0x7E36, 0x4E55, 0x5E74,
    0x2E93, 0x3EB2, 0x0ED1, 0x1EF0,
};

uint16_t arlo_crc16_ccitt_false(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFFU;
    size_t i;
    if (data == NULL) {
        return 0;
    }
    for (i = 0; i < len; i++) {
        uint8_t idx = (uint8_t)((crc >> 8) ^ data[i]);
        crc = (uint16_t)((crc << 8) ^ arlo_crc16_table[idx]);
    }
    return (uint16_t)(crc ^ 0x0000U);
}

int arlo_msg_id_is_known(uint8_t msg_id) {
    switch (msg_id) {
    case ARLO_MSG_HELLO:
    case ARLO_MSG_HELLO_ACK:
    case ARLO_MSG_PING:
    case ARLO_MSG_PONG:
    case ARLO_MSG_ACK:
    case ARLO_MSG_NACK:
    case ARLO_MSG_RESET:
    case ARLO_MSG_NVM_ERASE:
    case ARLO_MSG_CMD_VEL:
    case ARLO_MSG_SET_MODE:
    case ARLO_MSG_ESTOP:
    case ARLO_MSG_ESTOP_CLEAR:
    case ARLO_MSG_ODOM_CLEAR:
    case ARLO_MSG_ENC_CLEAR:
    case ARLO_MSG_STATUS:
    case ARLO_MSG_ODOM:
    case ARLO_MSG_ENCODERS:
    case ARLO_MSG_SAMPLE:
    case ARLO_MSG_CAL_GET_TABLE:
    case ARLO_MSG_CAL_TABLE:
    case ARLO_MSG_CAL_WRITE_TABLE:
    case ARLO_MSG_CAL_CLEAR:
    case ARLO_MSG_RAW_MOTOR:
    case ARLO_MSG_CFG_GET:
    case ARLO_MSG_CFG_SNAPSHOT:
    case ARLO_MSG_CFG_SET:
    case ARLO_MSG_CFG_SAVE:
    case ARLO_MSG_CFG_LOAD:
    case ARLO_MSG_CFG_CLEAR:
    case ARLO_MSG_FAULT:
    case ARLO_MSG_FAULT_GET:
        return 1;
    default:
        return 0;
    }
}

/* §7 config keys with safety-v0 §7 ROM bounds (inclusive), spec order. */
const arlo_config_key_t arlo_config_keys[19U] = {
    {0x0100, 2.95f, 0.0f, 100.0f},       /* pid.kp_l — left wheel PID Kp */
    {0x0101, 2.8f, 0.0f, 100.0f},        /* pid.ki_l — left wheel PID Ki */
    {0x0102, 0.525f, 0.0f, 100.0f},      /* pid.kd_l — left wheel PID Kd */
    {0x0103, 2.9f, 0.0f, 100.0f},        /* pid.kp_r — right wheel PID Kp */
    {0x0104, 2.72f, 0.0f, 100.0f},       /* pid.ki_r — right wheel PID Ki */
    {0x0105, 0.53f, 0.0f, 100.0f},       /* pid.kd_r — right wheel PID Kd */
    {0x0200, 0.0775f, 0.01f, 0.5f},      /* kin.wheel_radius — m */
    {0x0201, 0.3968f, 0.05f, 2.0f},      /* kin.track_width — m */
    {0x0202, 2000.0f, 100.0f, 10000.0f}, /* kin.cpr — encoder counts/rev (×4 quadrature) */
    {0x0300, 1.0f, 0.0f, 2.0f},          /* lim.v_max — m/s */
    {0x0301, 3.0f, 0.0f, 6.0f},          /* lim.w_max — rad/s */
    {0x0302, 1.0f, 0.05f, 20.0f},        /* lim.accel — m/s² per-sample accel limit */
    {0x0303, 3.0f, 0.05f, 40.0f},        /* lim.accel_w — rad/s² per-sample accel limit */
    {0x0400, 2.0f, 0.2f, 10.0f},         /* tmo.cmd_s — PID-mode command timeout, s */
    /* tmo.raw_watchdog_ms — RAW watchdog, ms; ROM bounds [50, 500] per safety-v0 §7 (C5,
     * 2026-12-20) */
    {0x0401, 200.0f, 50.0f, 500.0f},
    /* telem.status_hz — 0 = off, cap 50; bridge forces ≥ 1 during an active session (B6, §3.2) */
    {0x0500, 10.0f, 0.0f, 50.0f},
    {0x0501, 50.0f, 0.0f, 100.0f}, /* telem.odom_hz — 0 = off, cap 100 */
    {0x0502, 0.0f, 0.0f, 100.0f},  /* telem.enc_hz — 0 = off, cap 100 */
    {0x0503, 0.0f, 0.0f, 100.0f},  /* telem.sample_hz — 0 = off, cap 100 */
};

const float arlo_timing_reconnect_backoff_s[3] = {0.5f, 1.0f, 2.0f};

size_t arlo_cobs_encode(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap) {
    size_t read = 0;
    size_t write = 1;
    size_t code_idx = 0;
    uint8_t code = 1;
    /* Any encoded output needs >= 1 byte for the leading code, so a
     * zero-capacity destination can never succeed: reject it before
     * any write (the loop below writes dst[code_idx] before its own
     * capacity check on the zero-byte path). */
    if (src == NULL || dst == NULL || dst_cap == 0) {
        return 0;
    }
    while (read < src_len) {
        if (src[read] == 0x00) {
            dst[code_idx] = code;
            code = 1;
            if (write >= dst_cap) {
                return 0;
            }
            code_idx = write++;
        } else {
            if (write >= dst_cap) {
                return 0;
            }
            dst[write++] = src[read];
            code++;
            if (code == 0xFF) {
                dst[code_idx] = code;
                code = 1;
                if (write >= dst_cap) {
                    return 0;
                }
                code_idx = write++;
            }
        }
        read++;
    }
    dst[code_idx] = code;
    return write;
}

int arlo_cobs_decode(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap,
                     size_t *out_len) {
    size_t read = 0;
    size_t write = 0;
    if (src == NULL || dst == NULL || out_len == NULL) {
        return ARLO_ERR_NULL;
    }
    if (src_len == 0) {
        return ARLO_ERR_TRUNCATED;
    }
    while (read < src_len) {
        uint8_t code = src[read++];
        uint8_t i;
        if (code == 0x00) {
            return ARLO_ERR_BAD_COBS;
        }
        for (i = 1; i < code; i++) {
            if (read >= src_len) {
                return ARLO_ERR_TRUNCATED;
            }
            if (write >= dst_cap) {
                return ARLO_ERR_NO_SPACE;
            }
            dst[write++] = src[read++];
        }
        if (code != 0xFF && read < src_len) {
            /* implicit zero between groups (never after the last) */
            if (write >= dst_cap) {
                return ARLO_ERR_NO_SPACE;
            }
            dst[write++] = 0x00;
        }
    }
    *out_len = write;
    return ARLO_OK;
}

int arlo_frame_encode(uint8_t *dst, size_t dst_cap, size_t *out_len, uint8_t msg_id, uint8_t seq,
                      const uint8_t *body, size_t body_len) {
    uint8_t raw[160U];
    size_t i;
    size_t n;
    size_t enc_len;
    uint16_t crc;
    if (dst == NULL || out_len == NULL || (body == NULL && body_len != 0)) {
        return ARLO_ERR_NULL;
    }
    if (body_len > ARLO_FRAME_MAX_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    if (dst_cap < 2) {
        return ARLO_ERR_NO_SPACE;
    }
    n = 2 + body_len + 2; /* msg_id | seq | body | crc16 (§1.2) */
    raw[0] = msg_id;
    raw[1] = seq;
    for (i = 0; i < body_len; i++) {
        raw[2 + i] = body[i];
    }
    crc = arlo_crc16_ccitt_false(raw, 2 + body_len);
    raw[n - 2] = (uint8_t)(crc & 0xFF);
    raw[n - 1] = (uint8_t)(crc >> 8);
    enc_len = arlo_cobs_encode(raw, n, dst, dst_cap - 1);
    if (enc_len == 0) {
        return ARLO_ERR_NO_SPACE;
    }
    dst[enc_len] = ARLO_FRAME_DELIMITER;
    *out_len = enc_len + 1;
    return ARLO_OK;
}

int arlo_frame_decode(const uint8_t *src, size_t src_len, uint8_t *msg_id_out, uint8_t *seq_out,
                      uint8_t *body_out, size_t body_cap, size_t *body_len_out) {
    uint8_t raw[160U];
    size_t raw_len = 0;
    size_t body_len;
    size_t i;
    uint16_t crc;
    uint16_t wire;
    int rc;
    if (src == NULL || msg_id_out == NULL || seq_out == NULL || body_out == NULL ||
        body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (src_len == 0 || src[src_len - 1] != ARLO_FRAME_DELIMITER) {
        return ARLO_ERR_NO_DELIMITER;
    }
    rc = arlo_cobs_decode(src, src_len - 1, raw, sizeof raw, &raw_len);
    if (rc != ARLO_OK) {
        return rc;
    }
    if (raw_len < 4) {
        return ARLO_ERR_TRUNCATED;
    }
    crc = arlo_crc16_ccitt_false(raw, raw_len - 2);
    wire = (uint16_t)(raw[raw_len - 2] | ((uint16_t)raw[raw_len - 1] << 8));
    if (crc != wire) {
        return ARLO_ERR_BAD_CRC;
    }
    if (!arlo_msg_id_is_known(raw[0])) {
        return ARLO_ERR_UNKNOWN_MSG;
    }
    body_len = raw_len - 4;
    if (body_len > body_cap) {
        return ARLO_ERR_NO_SPACE;
    }
    for (i = 0; i < body_len; i++) {
        body_out[i] = raw[2 + i];
    }
    *msg_id_out = raw[0];
    *seq_out = raw[1];
    *body_len_out = body_len;
    return ARLO_OK;
}

/* Little-endian byte assembly (§1 byte order). f32 assumes the pinned
 * IEEE-754 float32 (frame.float_format) via union type-punning. */
static void arlo_put_u16(uint8_t *dst, uint16_t v) {
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)(v >> 8);
}

static uint16_t arlo_get_u16(const uint8_t *src) {
    return (uint16_t)(src[0] | ((uint16_t)src[1] << 8));
}

static void arlo_put_u32(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)(v >> 24);
}

static uint32_t arlo_get_u32(const uint8_t *src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static void arlo_put_i16(uint8_t *dst, int16_t v) {
    arlo_put_u16(dst, (uint16_t)v);
}

static int16_t arlo_get_i16(const uint8_t *src) {
    return (int16_t)arlo_get_u16(src);
}

static void arlo_put_i32(uint8_t *dst, int32_t v) {
    arlo_put_u32(dst, (uint32_t)v);
}

static int32_t arlo_get_i32(const uint8_t *src) {
    return (int32_t)arlo_get_u32(src);
}

static void arlo_put_f32(uint8_t *dst, float v) {
    union {
        float f;
        uint32_t u;
    } bits;
    bits.f = v;
    arlo_put_u32(dst, bits.u);
}

static float arlo_get_f32(const uint8_t *src) {
    union {
        float f;
        uint32_t u;
    } bits;
    bits.u = arlo_get_u32(src);
    return bits.f;
}

int arlo_hello_encode(const arlo_hello_fields_t *fields, uint8_t *body, size_t body_cap,
                      size_t *body_len_out) {
    size_t i;

    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_HELLO_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    body[0] = fields->major;
    body[1] = fields->minor;
    for (i = 0; i < 16; i++) {
        body[2 + i] = (uint8_t)fields->host_id[i];
    }
    *body_len_out = ARLO_HELLO_BODY_BYTES;
    return ARLO_OK;
}

int arlo_hello_decode(const uint8_t *body, size_t body_len, arlo_hello_fields_t *fields_out) {
    size_t i;

    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_HELLO_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_HELLO_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->major = body[0];
    fields_out->minor = body[1];
    for (i = 0; i < 16; i++) {
        fields_out->host_id[i] = (char)body[2 + i];
    }
    return ARLO_OK;
}

int arlo_hello_ack_encode(const arlo_hello_ack_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out) {
    size_t i;

    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_HELLO_ACK_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    body[0] = fields->major;
    body[1] = fields->minor;
    body[2] = fields->fw_maj;
    body[3] = fields->fw_min;
    body[4] = fields->fw_patch;
    arlo_put_u32(body + 5, fields->board_id);
    arlo_put_u16(body + 9, fields->caps);
    body[11] = fields->max_sample_hz;
    for (i = 0; i < 8; i++) {
        body[12 + i] = (uint8_t)fields->git_hash[i];
    }
    arlo_put_u32(body + 20, fields->build_date);
    *body_len_out = ARLO_HELLO_ACK_BODY_BYTES;
    return ARLO_OK;
}

int arlo_hello_ack_decode(const uint8_t *body, size_t body_len,
                          arlo_hello_ack_fields_t *fields_out) {
    size_t i;

    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_HELLO_ACK_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_HELLO_ACK_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->major = body[0];
    fields_out->minor = body[1];
    fields_out->fw_maj = body[2];
    fields_out->fw_min = body[3];
    fields_out->fw_patch = body[4];
    fields_out->board_id = arlo_get_u32(body + 5);
    fields_out->caps = arlo_get_u16(body + 9);
    fields_out->max_sample_hz = body[11];
    for (i = 0; i < 8; i++) {
        fields_out->git_hash[i] = (char)body[12 + i];
    }
    fields_out->build_date = arlo_get_u32(body + 20);
    return ARLO_OK;
}

int arlo_ping_encode(const arlo_ping_fields_t *fields, uint8_t *body, size_t body_cap,
                     size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_PING_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u32(body, fields->t_ms);
    *body_len_out = ARLO_PING_BODY_BYTES;
    return ARLO_OK;
}

int arlo_ping_decode(const uint8_t *body, size_t body_len, arlo_ping_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_PING_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_PING_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->t_ms = arlo_get_u32(body);
    return ARLO_OK;
}

int arlo_pong_encode(const arlo_pong_fields_t *fields, uint8_t *body, size_t body_cap,
                     size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_PONG_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u32(body, fields->t_ms);
    *body_len_out = ARLO_PONG_BODY_BYTES;
    return ARLO_OK;
}

int arlo_pong_decode(const uint8_t *body, size_t body_len, arlo_pong_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_PONG_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_PONG_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->t_ms = arlo_get_u32(body);
    return ARLO_OK;
}

int arlo_ack_encode(const arlo_ack_fields_t *fields, uint8_t *body, size_t body_cap,
                    size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_ACK_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    body[0] = fields->ref_id;
    body[1] = fields->ref_seq;
    *body_len_out = ARLO_ACK_BODY_BYTES;
    return ARLO_OK;
}

int arlo_ack_decode(const uint8_t *body, size_t body_len, arlo_ack_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_ACK_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_ACK_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->ref_id = body[0];
    fields_out->ref_seq = body[1];
    return ARLO_OK;
}

int arlo_nack_encode(const arlo_nack_fields_t *fields, uint8_t *body, size_t body_cap,
                     size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_NACK_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    body[0] = fields->ref_id;
    body[1] = fields->ref_seq;
    body[2] = fields->err_code;
    *body_len_out = ARLO_NACK_BODY_BYTES;
    return ARLO_OK;
}

int arlo_nack_decode(const uint8_t *body, size_t body_len, arlo_nack_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_NACK_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_NACK_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->ref_id = body[0];
    fields_out->ref_seq = body[1];
    fields_out->err_code = body[2];
    return ARLO_OK;
}

int arlo_reset_encode(const arlo_reset_fields_t *fields, uint8_t *body, size_t body_cap,
                      size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_RESET_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u32(body, fields->magic);
    *body_len_out = ARLO_RESET_BODY_BYTES;
    return ARLO_OK;
}

int arlo_reset_decode(const uint8_t *body, size_t body_len, arlo_reset_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_RESET_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_RESET_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->magic = arlo_get_u32(body);
    return ARLO_OK;
}

int arlo_nvm_erase_encode(const arlo_nvm_erase_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_NVM_ERASE_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u32(body, fields->magic);
    *body_len_out = ARLO_NVM_ERASE_BODY_BYTES;
    return ARLO_OK;
}

int arlo_nvm_erase_decode(const uint8_t *body, size_t body_len,
                          arlo_nvm_erase_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_NVM_ERASE_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_NVM_ERASE_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->magic = arlo_get_u32(body);
    return ARLO_OK;
}

int arlo_cmd_vel_encode(const arlo_cmd_vel_fields_t *fields, uint8_t *body, size_t body_cap,
                        size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_CMD_VEL_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_f32(body, fields->v_m_s);
    arlo_put_f32(body + 4, fields->w_rad_s);
    *body_len_out = ARLO_CMD_VEL_BODY_BYTES;
    return ARLO_OK;
}

int arlo_cmd_vel_decode(const uint8_t *body, size_t body_len, arlo_cmd_vel_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_CMD_VEL_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_CMD_VEL_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->v_m_s = arlo_get_f32(body);
    fields_out->w_rad_s = arlo_get_f32(body + 4);
    return ARLO_OK;
}

int arlo_set_mode_encode(const arlo_set_mode_fields_t *fields, uint8_t *body, size_t body_cap,
                         size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_SET_MODE_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    body[0] = fields->mode;
    *body_len_out = ARLO_SET_MODE_BODY_BYTES;
    return ARLO_OK;
}

int arlo_set_mode_decode(const uint8_t *body, size_t body_len, arlo_set_mode_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_SET_MODE_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_SET_MODE_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->mode = body[0];
    return ARLO_OK;
}

int arlo_estop_encode(const arlo_estop_fields_t *fields, uint8_t *body, size_t body_cap,
                      size_t *body_len_out) {
    (void)body_cap;
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    *body_len_out = 0;
    return ARLO_OK;
}

int arlo_estop_decode(const uint8_t *body, size_t body_len, arlo_estop_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len > ARLO_ESTOP_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    return ARLO_OK;
}

int arlo_estop_clear_encode(const arlo_estop_clear_fields_t *fields, uint8_t *body, size_t body_cap,
                            size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_ESTOP_CLEAR_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u32(body, fields->magic);
    *body_len_out = ARLO_ESTOP_CLEAR_BODY_BYTES;
    return ARLO_OK;
}

int arlo_estop_clear_decode(const uint8_t *body, size_t body_len,
                            arlo_estop_clear_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_ESTOP_CLEAR_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_ESTOP_CLEAR_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->magic = arlo_get_u32(body);
    return ARLO_OK;
}

int arlo_odom_clear_encode(const arlo_odom_clear_fields_t *fields, uint8_t *body, size_t body_cap,
                           size_t *body_len_out) {
    (void)body_cap;
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    *body_len_out = 0;
    return ARLO_OK;
}

int arlo_odom_clear_decode(const uint8_t *body, size_t body_len,
                           arlo_odom_clear_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len > ARLO_ODOM_CLEAR_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    return ARLO_OK;
}

int arlo_enc_clear_encode(const arlo_enc_clear_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out) {
    (void)body_cap;
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    *body_len_out = 0;
    return ARLO_OK;
}

int arlo_enc_clear_decode(const uint8_t *body, size_t body_len,
                          arlo_enc_clear_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len > ARLO_ENC_CLEAR_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    return ARLO_OK;
}

int arlo_status_encode(const arlo_status_fields_t *fields, uint8_t *body, size_t body_cap,
                       size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_STATUS_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    body[0] = fields->mode;
    arlo_put_u16(body + 1, fields->flags);
    arlo_put_u16(body + 3, fields->cmd_age_ms);
    arlo_put_f32(body + 5, fields->v_cmd);
    arlo_put_f32(body + 9, fields->w_cmd);
    arlo_put_f32(body + 13, fields->v_meas);
    arlo_put_f32(body + 17, fields->w_meas);
    arlo_put_u32(body + 21, fields->uptime_ms);
    arlo_put_u16(body + 25, fields->packet_number);
    arlo_put_u16(body + 27, fields->resync_count);
    *body_len_out = ARLO_STATUS_BODY_BYTES;
    return ARLO_OK;
}

int arlo_status_decode(const uint8_t *body, size_t body_len, arlo_status_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_STATUS_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_STATUS_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->mode = body[0];
    fields_out->flags = arlo_get_u16(body + 1);
    fields_out->cmd_age_ms = arlo_get_u16(body + 3);
    fields_out->v_cmd = arlo_get_f32(body + 5);
    fields_out->w_cmd = arlo_get_f32(body + 9);
    fields_out->v_meas = arlo_get_f32(body + 13);
    fields_out->w_meas = arlo_get_f32(body + 17);
    fields_out->uptime_ms = arlo_get_u32(body + 21);
    fields_out->packet_number = arlo_get_u16(body + 25);
    fields_out->resync_count = arlo_get_u16(body + 27);
    return ARLO_OK;
}

int arlo_odom_encode(const arlo_odom_fields_t *fields, uint8_t *body, size_t body_cap,
                     size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_ODOM_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_f32(body, fields->x);
    arlo_put_f32(body + 4, fields->y);
    arlo_put_f32(body + 8, fields->theta);
    arlo_put_f32(body + 12, fields->v);
    arlo_put_f32(body + 16, fields->w);
    arlo_put_i32(body + 20, fields->enc_l);
    arlo_put_i32(body + 24, fields->enc_r);
    arlo_put_u32(body + 28, fields->t_ms);
    *body_len_out = ARLO_ODOM_BODY_BYTES;
    return ARLO_OK;
}

int arlo_odom_decode(const uint8_t *body, size_t body_len, arlo_odom_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_ODOM_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_ODOM_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->x = arlo_get_f32(body);
    fields_out->y = arlo_get_f32(body + 4);
    fields_out->theta = arlo_get_f32(body + 8);
    fields_out->v = arlo_get_f32(body + 12);
    fields_out->w = arlo_get_f32(body + 16);
    fields_out->enc_l = arlo_get_i32(body + 20);
    fields_out->enc_r = arlo_get_i32(body + 24);
    fields_out->t_ms = arlo_get_u32(body + 28);
    return ARLO_OK;
}

int arlo_encoders_encode(const arlo_encoders_fields_t *fields, uint8_t *body, size_t body_cap,
                         size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_ENCODERS_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_i32(body, fields->enc_l);
    arlo_put_i32(body + 4, fields->enc_r);
    arlo_put_i32(body + 8, fields->cps_l);
    arlo_put_i32(body + 12, fields->cps_r);
    arlo_put_u32(body + 16, fields->t_ms);
    *body_len_out = ARLO_ENCODERS_BODY_BYTES;
    return ARLO_OK;
}

int arlo_encoders_decode(const uint8_t *body, size_t body_len, arlo_encoders_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_ENCODERS_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_ENCODERS_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->enc_l = arlo_get_i32(body);
    fields_out->enc_r = arlo_get_i32(body + 4);
    fields_out->cps_l = arlo_get_i32(body + 8);
    fields_out->cps_r = arlo_get_i32(body + 12);
    fields_out->t_ms = arlo_get_u32(body + 16);
    return ARLO_OK;
}

int arlo_sample_encode(const arlo_sample_fields_t *fields, uint8_t *body, size_t body_cap,
                       size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_SAMPLE_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u32(body, fields->t_ms);
    arlo_put_i16(body + 4, fields->pwm_l_us);
    arlo_put_i16(body + 6, fields->pwm_r_us);
    arlo_put_i16(body + 8, fields->cps_l);
    arlo_put_i16(body + 10, fields->cps_r);
    arlo_put_i16(body + 12, fields->tgt_cps_l);
    arlo_put_i16(body + 14, fields->tgt_cps_r);
    *body_len_out = ARLO_SAMPLE_BODY_BYTES;
    return ARLO_OK;
}

int arlo_sample_decode(const uint8_t *body, size_t body_len, arlo_sample_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_SAMPLE_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_SAMPLE_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->t_ms = arlo_get_u32(body);
    fields_out->pwm_l_us = arlo_get_i16(body + 4);
    fields_out->pwm_r_us = arlo_get_i16(body + 6);
    fields_out->cps_l = arlo_get_i16(body + 8);
    fields_out->cps_r = arlo_get_i16(body + 10);
    fields_out->tgt_cps_l = arlo_get_i16(body + 12);
    fields_out->tgt_cps_r = arlo_get_i16(body + 14);
    return ARLO_OK;
}

int arlo_cal_get_table_encode(const arlo_cal_get_table_fields_t *fields, uint8_t *body,
                              size_t body_cap, size_t *body_len_out) {
    (void)body_cap;
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    *body_len_out = 0;
    return ARLO_OK;
}

int arlo_cal_get_table_decode(const uint8_t *body, size_t body_len,
                              arlo_cal_get_table_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len > ARLO_CAL_GET_TABLE_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    return ARLO_OK;
}

int arlo_cal_table_encode(const arlo_cal_table_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out) {
    size_t i;

    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_CAL_TABLE_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    body[0] = fields->n_left;
    body[1] = fields->n_right;
    for (i = 0; i < 2; i++) {
        body[2 + i] = fields->reserved[i];
    }
    for (i = 0; i < 16; i++) {
        arlo_put_i16(body + 4 + i * 2, fields->pwm_l_us[i]);
    }
    for (i = 0; i < 16; i++) {
        arlo_put_i16(body + 36 + i * 2, fields->cps_l[i]);
    }
    for (i = 0; i < 16; i++) {
        arlo_put_i16(body + 68 + i * 2, fields->pwm_r_us[i]);
    }
    for (i = 0; i < 16; i++) {
        arlo_put_i16(body + 100 + i * 2, fields->cps_r[i]);
    }
    arlo_put_u16(body + 132, fields->table_crc);
    *body_len_out = ARLO_CAL_TABLE_BODY_BYTES;
    return ARLO_OK;
}

int arlo_cal_table_decode(const uint8_t *body, size_t body_len,
                          arlo_cal_table_fields_t *fields_out) {
    size_t i;

    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_CAL_TABLE_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_CAL_TABLE_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->n_left = body[0];
    fields_out->n_right = body[1];
    for (i = 0; i < 2; i++) {
        fields_out->reserved[i] = body[2 + i];
    }
    for (i = 0; i < 16; i++) {
        fields_out->pwm_l_us[i] = arlo_get_i16(body + 4 + i * 2);
    }
    for (i = 0; i < 16; i++) {
        fields_out->cps_l[i] = arlo_get_i16(body + 36 + i * 2);
    }
    for (i = 0; i < 16; i++) {
        fields_out->pwm_r_us[i] = arlo_get_i16(body + 68 + i * 2);
    }
    for (i = 0; i < 16; i++) {
        fields_out->cps_r[i] = arlo_get_i16(body + 100 + i * 2);
    }
    fields_out->table_crc = arlo_get_u16(body + 132);
    return ARLO_OK;
}

int arlo_cal_write_table_encode(const arlo_cal_write_table_fields_t *fields, uint8_t *body,
                                size_t body_cap, size_t *body_len_out) {
    size_t i;

    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_CAL_WRITE_TABLE_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    body[0] = fields->n_left;
    body[1] = fields->n_right;
    for (i = 0; i < 2; i++) {
        body[2 + i] = fields->reserved[i];
    }
    for (i = 0; i < 16; i++) {
        arlo_put_i16(body + 4 + i * 2, fields->pwm_l_us[i]);
    }
    for (i = 0; i < 16; i++) {
        arlo_put_i16(body + 36 + i * 2, fields->cps_l[i]);
    }
    for (i = 0; i < 16; i++) {
        arlo_put_i16(body + 68 + i * 2, fields->pwm_r_us[i]);
    }
    for (i = 0; i < 16; i++) {
        arlo_put_i16(body + 100 + i * 2, fields->cps_r[i]);
    }
    arlo_put_u16(body + 132, fields->table_crc);
    *body_len_out = ARLO_CAL_WRITE_TABLE_BODY_BYTES;
    return ARLO_OK;
}

int arlo_cal_write_table_decode(const uint8_t *body, size_t body_len,
                                arlo_cal_write_table_fields_t *fields_out) {
    size_t i;

    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_CAL_WRITE_TABLE_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_CAL_WRITE_TABLE_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->n_left = body[0];
    fields_out->n_right = body[1];
    for (i = 0; i < 2; i++) {
        fields_out->reserved[i] = body[2 + i];
    }
    for (i = 0; i < 16; i++) {
        fields_out->pwm_l_us[i] = arlo_get_i16(body + 4 + i * 2);
    }
    for (i = 0; i < 16; i++) {
        fields_out->cps_l[i] = arlo_get_i16(body + 36 + i * 2);
    }
    for (i = 0; i < 16; i++) {
        fields_out->pwm_r_us[i] = arlo_get_i16(body + 68 + i * 2);
    }
    for (i = 0; i < 16; i++) {
        fields_out->cps_r[i] = arlo_get_i16(body + 100 + i * 2);
    }
    fields_out->table_crc = arlo_get_u16(body + 132);
    return ARLO_OK;
}

int arlo_cal_clear_encode(const arlo_cal_clear_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_CAL_CLEAR_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u32(body, fields->magic);
    *body_len_out = ARLO_CAL_CLEAR_BODY_BYTES;
    return ARLO_OK;
}

int arlo_cal_clear_decode(const uint8_t *body, size_t body_len,
                          arlo_cal_clear_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_CAL_CLEAR_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_CAL_CLEAR_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->magic = arlo_get_u32(body);
    return ARLO_OK;
}

int arlo_raw_motor_encode(const arlo_raw_motor_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_RAW_MOTOR_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_i16(body, fields->pwm_l_us);
    arlo_put_i16(body + 2, fields->pwm_r_us);
    *body_len_out = ARLO_RAW_MOTOR_BODY_BYTES;
    return ARLO_OK;
}

int arlo_raw_motor_decode(const uint8_t *body, size_t body_len,
                          arlo_raw_motor_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_RAW_MOTOR_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_RAW_MOTOR_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->pwm_l_us = arlo_get_i16(body);
    fields_out->pwm_r_us = arlo_get_i16(body + 2);
    return ARLO_OK;
}

int arlo_cfg_get_encode(const arlo_cfg_get_fields_t *fields, uint8_t *body, size_t body_cap,
                        size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_CFG_GET_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u16(body, fields->key);
    *body_len_out = ARLO_CFG_GET_BODY_BYTES;
    return ARLO_OK;
}

int arlo_cfg_get_decode(const uint8_t *body, size_t body_len, arlo_cfg_get_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_CFG_GET_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_CFG_GET_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->key = arlo_get_u16(body);
    return ARLO_OK;
}

int arlo_cfg_snapshot_encode(const arlo_cfg_snapshot_fields_t *fields, uint8_t *body,
                             size_t body_cap, size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_CFG_SNAPSHOT_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u16(body, fields->key);
    arlo_put_f32(body + 2, fields->value);
    *body_len_out = ARLO_CFG_SNAPSHOT_BODY_BYTES;
    return ARLO_OK;
}

int arlo_cfg_snapshot_decode(const uint8_t *body, size_t body_len,
                             arlo_cfg_snapshot_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_CFG_SNAPSHOT_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_CFG_SNAPSHOT_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->key = arlo_get_u16(body);
    fields_out->value = arlo_get_f32(body + 2);
    return ARLO_OK;
}

int arlo_cfg_set_encode(const arlo_cfg_set_fields_t *fields, uint8_t *body, size_t body_cap,
                        size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_CFG_SET_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u16(body, fields->key);
    arlo_put_f32(body + 2, fields->value);
    *body_len_out = ARLO_CFG_SET_BODY_BYTES;
    return ARLO_OK;
}

int arlo_cfg_set_decode(const uint8_t *body, size_t body_len, arlo_cfg_set_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_CFG_SET_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_CFG_SET_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->key = arlo_get_u16(body);
    fields_out->value = arlo_get_f32(body + 2);
    return ARLO_OK;
}

int arlo_cfg_save_encode(const arlo_cfg_save_fields_t *fields, uint8_t *body, size_t body_cap,
                         size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_CFG_SAVE_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u32(body, fields->magic);
    *body_len_out = ARLO_CFG_SAVE_BODY_BYTES;
    return ARLO_OK;
}

int arlo_cfg_save_decode(const uint8_t *body, size_t body_len, arlo_cfg_save_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_CFG_SAVE_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_CFG_SAVE_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->magic = arlo_get_u32(body);
    return ARLO_OK;
}

int arlo_cfg_load_encode(const arlo_cfg_load_fields_t *fields, uint8_t *body, size_t body_cap,
                         size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_CFG_LOAD_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u32(body, fields->magic);
    *body_len_out = ARLO_CFG_LOAD_BODY_BYTES;
    return ARLO_OK;
}

int arlo_cfg_load_decode(const uint8_t *body, size_t body_len, arlo_cfg_load_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_CFG_LOAD_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_CFG_LOAD_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->magic = arlo_get_u32(body);
    return ARLO_OK;
}

int arlo_cfg_clear_encode(const arlo_cfg_clear_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_CFG_CLEAR_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u32(body, fields->magic);
    *body_len_out = ARLO_CFG_CLEAR_BODY_BYTES;
    return ARLO_OK;
}

int arlo_cfg_clear_decode(const uint8_t *body, size_t body_len,
                          arlo_cfg_clear_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_CFG_CLEAR_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_CFG_CLEAR_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->magic = arlo_get_u32(body);
    return ARLO_OK;
}

int arlo_fault_encode(const arlo_fault_fields_t *fields, uint8_t *body, size_t body_cap,
                      size_t *body_len_out) {
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_cap < ARLO_FAULT_BODY_BYTES) {
        return ARLO_ERR_NO_SPACE;
    }
    arlo_put_u16(body, fields->active_mask);
    arlo_put_u16(body + 2, fields->latched_mask);
    arlo_put_u16(body + 4, fields->event_count);
    arlo_put_u16(body + 6, fields->near_miss_count);
    arlo_put_u16(body + 8, fields->enc_spike_count);
    arlo_put_u16(body + 10, fields->cmd_reject_count);
    arlo_put_u32(body + 12, fields->t_ms);
    *body_len_out = ARLO_FAULT_BODY_BYTES;
    return ARLO_OK;
}

int arlo_fault_decode(const uint8_t *body, size_t body_len, arlo_fault_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len < ARLO_FAULT_BODY_BYTES) {
        return ARLO_ERR_TRUNCATED;
    }
    if (body_len > ARLO_FAULT_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    fields_out->active_mask = arlo_get_u16(body);
    fields_out->latched_mask = arlo_get_u16(body + 2);
    fields_out->event_count = arlo_get_u16(body + 4);
    fields_out->near_miss_count = arlo_get_u16(body + 6);
    fields_out->enc_spike_count = arlo_get_u16(body + 8);
    fields_out->cmd_reject_count = arlo_get_u16(body + 10);
    fields_out->t_ms = arlo_get_u32(body + 12);
    return ARLO_OK;
}

int arlo_fault_get_encode(const arlo_fault_get_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out) {
    (void)body_cap;
    if (fields == NULL || body == NULL || body_len_out == NULL) {
        return ARLO_ERR_NULL;
    }
    *body_len_out = 0;
    return ARLO_OK;
}

int arlo_fault_get_decode(const uint8_t *body, size_t body_len,
                          arlo_fault_get_fields_t *fields_out) {
    if (body == NULL || fields_out == NULL) {
        return ARLO_ERR_NULL;
    }
    if (body_len > ARLO_FAULT_GET_BODY_BYTES) {
        return ARLO_ERR_TOO_LONG;
    }
    return ARLO_OK;
}
