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
    if (src == NULL || dst == NULL) {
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
