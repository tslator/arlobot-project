/* arlobot_codec.h — GENERATED FILE — DO NOT EDIT.
 *
 * Generated from protocol/spec.yaml by arlobot_codegen (repo-plan-v0 §4).
 * Frozen authority: docs/specs/arlobot-protocol-v0.md and
 * docs/specs/safety-v0.md; spec.yaml is their re-expression.
 *
 * C99 only: stdint.h/stddef.h, no malloc, no VLAs, caller-provided buffers.
 */
#ifndef ARLOBOT_CODEC_H
#define ARLOBOT_CODEC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Frame & envelope constants (protocol §1.1/§1.2). */
#define ARLO_FRAME_DELIMITER 0x00U
#define ARLO_FRAME_MAX_PAYLOAD_BYTES 160U
/* Pre-COBS payload = msg_id u8 | seq u8 | body | crc16 u16 (§1.2). */
#define ARLO_FRAME_MAX_BODY_BYTES (160U - 4U)
#define ARLO_FRAME_SEQ_WIDTH_BITS 8U

/* CRC-16 (CRC-16/CCITT-FALSE, protocol §1.4, pinned by amendment v0.3):
 * poly 0x1021 MSB-first, init 0xFFFF, xorout 0x0000.
 * Known answer: "123456789" -> 0x29B1. */
#define ARLO_CRC16_INIT 0xFFFFU
#define ARLO_CRC16_XOROUT 0x0000U

/* CRC-16 over data[0..len), table-driven, byte-at-a-time. */
uint16_t arlo_crc16_ccitt_false(const uint8_t *data, size_t len);

/* Codec status codes: 0 = ok, negative = error. */
typedef enum {
    ARLO_OK = 0,                /* success */
    ARLO_ERR_NULL = -1,         /* null pointer argument */
    ARLO_ERR_TOO_LONG = -2,     /* body exceeds ARLO_FRAME_MAX_BODY_BYTES */
    ARLO_ERR_NO_SPACE = -3,     /* caller buffer too small */
    ARLO_ERR_NO_DELIMITER = -4, /* frame does not end with 0x00 (§1.1) */
    ARLO_ERR_TRUNCATED = -5,    /* frame shorter than the minimum envelope */
    ARLO_ERR_BAD_COBS = -6,     /* COBS block contains a 0x00 byte */
    ARLO_ERR_BAD_CRC = -7,      /* crc16 mismatch (§1.2) */
    ARLO_ERR_UNKNOWN_MSG = -8,  /* msg_id not in the §4 message map */
} arlo_status;

/* Message ids — protocol §4 message map (dir H host->MCU, M MCU->host). */
enum arlo_msg_id {
    ARLO_MSG_HELLO = 0x01,         /* H acked */
    ARLO_MSG_HELLO_ACK = 0x02,     /* M not acked */
    ARLO_MSG_PING = 0x03,          /* both not acked — answered by PONG (§4) */
    ARLO_MSG_PONG = 0x04,          /* both not acked — echo of PING t_ms (§4) */
    ARLO_MSG_ACK = 0x06,           /* M not acked */
    ARLO_MSG_NACK = 0x07,          /* M not acked */
    ARLO_MSG_RESET = 0x08,         /* H acked — ACK, then reboot (§4) */
    ARLO_MSG_NVM_ERASE = 0x09,     /* H acked — ACK, erase cal + config blobs, reboot (§4) */
    ARLO_MSG_CMD_VEL = 0x10,       /* H acked — PID mode only; refreshes cmd timeout (§4) */
    ARLO_MSG_SET_MODE = 0x11,      /* H acked */
    ARLO_MSG_ESTOP = 0x12,         /* H acked */
    ARLO_MSG_ESTOP_CLEAR = 0x13,   /* H acked */
    ARLO_MSG_ODOM_CLEAR = 0x14,    /* H acked */
    ARLO_MSG_ENC_CLEAR = 0x15,     /* H acked */
    ARLO_MSG_STATUS = 0x20,        /* M not acked — body per §5.1, total 29 bytes */
    ARLO_MSG_ODOM = 0x21,          /* M not acked */
    ARLO_MSG_ENCODERS = 0x22,      /* M not acked */
    ARLO_MSG_SAMPLE = 0x23,        /* M not acked */
    ARLO_MSG_CAL_GET_TABLE = 0x30, /* H acked — MCU replies 0x31 (§4) */
    /* M not acked — §6 layout (134-byte body incl. header + CRC) */
    ARLO_MSG_CAL_TABLE = 0x31,
    ARLO_MSG_CAL_WRITE_TABLE = 0x32, /* H acked — §6 layout (same as 0x31, embedded CRC) */
    ARLO_MSG_CAL_CLEAR = 0x33,       /* H acked — identity fallback tables (§4) */
    /* H not acked — RAW mode only; also feeds the RAW watchdog (§4) */
    ARLO_MSG_RAW_MOTOR = 0x34,
    ARLO_MSG_CFG_GET = 0x40, /* H acked */
    /* M not acked — one frame per key; snapshot ends with a frame with key = 0xFFFF (§4) */
    ARLO_MSG_CFG_SNAPSHOT = 0x41,
    ARLO_MSG_CFG_SET = 0x42,   /* H acked — applies live, does not persist (§4) */
    ARLO_MSG_CFG_SAVE = 0x43,  /* H acked */
    ARLO_MSG_CFG_LOAD = 0x44,  /* H acked */
    ARLO_MSG_CFG_CLEAR = 0x45, /* H acked */
    /* M not acked — Event-driven + on-query send policy (v0.2): pushed whenever the active or
     * latched mask changes; counters accumulate since boot. Mask codes are the safety-v0.md §5
     * fault taxonomy. */
    ARLO_MSG_FAULT = 0x50,
    ARLO_MSG_FAULT_GET = 0x51, /* H not acked */
};

/* Nonzero iff msg_id is assigned in the §4 message map. */
int arlo_msg_id_is_known(uint8_t msg_id);

/* NACK error codes — protocol §5.3. */
enum arlo_nack_code {
    ARLO_NACK_UNKNOWN_MSG = 1,      /* UNKNOWN_MSG */
    ARLO_NACK_BAD_PAYLOAD = 2,      /* BAD_PAYLOAD */
    ARLO_NACK_WRONG_MODE = 3,       /* WRONG_MODE */
    ARLO_NACK_ESTOP_ACTIVE = 4,     /* ESTOP_ACTIVE */
    ARLO_NACK_NOT_CALIBRATED = 5,   /* NOT_CALIBRATED */
    ARLO_NACK_NVM_ERROR = 6,        /* NVM_ERROR */
    ARLO_NACK_BUSY = 7,             /* BUSY */
    ARLO_NACK_RATE_LIMIT = 8,       /* RATE_LIMIT */
    ARLO_NACK_VERSION_MISMATCH = 9, /* HELLO major mismatch (§2) */
    ARLO_NACK_NOT_READY = 10,       /* pre-HELLO */
    /* v0.2: latched firmware-health fault (safety-v0.md §5); blocks PID/RAW mode entry (§5.2) */
    ARLO_NACK_FW_FAULT = 11,
};

/* HELLO_ACK caps bit masks — protocol §4. */
enum arlo_cap_bit {
    ARLO_CAP_SIM = 0x0001,                /* SIM */
    ARLO_CAP_CAL_TABLES_PRESENT = 0x0002, /* CAL_TABLES_PRESENT */
    ARLO_CAP_HIGH_RATE_SAMPLE = 0x0004,   /* HIGH_RATE_SAMPLE */
};

/* STATUS.flags bit masks — protocol §5.1 (u16). */
enum arlo_status_flag {
    ARLO_STATUS_ESTOP_LATCHED = 0x0001,      /* estop_latched */
    ARLO_STATUS_CMD_TIMEOUT_ACTIVE = 0x0002, /* cmd_timeout_active */
    ARLO_STATUS_CAL_VALID = 0x0004,          /* cal_valid */
    ARLO_STATUS_NVM_ERROR = 0x0008,          /* nvm_error */
    ARLO_STATUS_MOTOR_RELAY_ON = 0x0010,     /* motor_relay_on */
    ARLO_STATUS_PID_ENABLED = 0x0020,        /* pid_enabled */
    ARLO_STATUS_NEW_CMD_PENDING = 0x0040,    /* new_cmd_pending */
    ARLO_STATUS_SIM_ACTIVE = 0x0080,         /* sim_active */
    ARLO_STATUS_RESYNCED = 0x0100,           /* resynced */
    /* v0.2, safety-v0.md §5: latched firmware-health fault */
    ARLO_STATUS_FW_FAULT = 0x0200,
};

/* Mode values — protocol §5.2 (SET_MODE arg, STATUS.mode). */
enum arlo_mode {
    ARLO_MODE_IDLE = 0, /* relay off, PWM centered 1500 µs */
    /* relay on, closed-loop rate tracking; CMD_VEL 2 s timeout → ramp to zero */
    ARLO_MODE_PID = 1,
    /* relay on, PID bypassed; two-step arm; 200 ms watchdog → zero motors → IDLE */
    ARLO_MODE_RAW = 2,
};

/* Config keys — protocol §7 (19 x f32), ROM bounds
 * from safety-v0.md §7 (inclusive). Violation action per key below. */
enum arlo_cfg_key {
    ARLO_CFG_PID_KP_L = 0x0100,            /* BAD_PAYLOAD on violation */
    ARLO_CFG_PID_KI_L = 0x0101,            /* BAD_PAYLOAD on violation */
    ARLO_CFG_PID_KD_L = 0x0102,            /* BAD_PAYLOAD on violation */
    ARLO_CFG_PID_KP_R = 0x0103,            /* BAD_PAYLOAD on violation */
    ARLO_CFG_PID_KI_R = 0x0104,            /* BAD_PAYLOAD on violation */
    ARLO_CFG_PID_KD_R = 0x0105,            /* BAD_PAYLOAD on violation */
    ARLO_CFG_KIN_WHEEL_RADIUS = 0x0200,    /* BAD_PAYLOAD on violation */
    ARLO_CFG_KIN_TRACK_WIDTH = 0x0201,     /* BAD_PAYLOAD on violation */
    ARLO_CFG_KIN_CPR = 0x0202,             /* BAD_PAYLOAD on violation */
    ARLO_CFG_LIM_V_MAX = 0x0300,           /* BAD_PAYLOAD on violation */
    ARLO_CFG_LIM_W_MAX = 0x0301,           /* BAD_PAYLOAD on violation */
    ARLO_CFG_LIM_ACCEL = 0x0302,           /* BAD_PAYLOAD on violation */
    ARLO_CFG_LIM_ACCEL_W = 0x0303,         /* BAD_PAYLOAD on violation */
    ARLO_CFG_TMO_CMD_S = 0x0400,           /* BAD_PAYLOAD on violation */
    ARLO_CFG_TMO_RAW_WATCHDOG_MS = 0x0401, /* BAD_PAYLOAD on violation */
    ARLO_CFG_TELEM_STATUS_HZ = 0x0500,     /* RATE_LIMIT on violation */
    ARLO_CFG_TELEM_ODOM_HZ = 0x0501,       /* RATE_LIMIT on violation */
    ARLO_CFG_TELEM_ENC_HZ = 0x0502,        /* RATE_LIMIT on violation */
    ARLO_CFG_TELEM_SAMPLE_HZ = 0x0503,     /* RATE_LIMIT on violation */
};

#define ARLO_CFG_SNAPSHOT_KEY 0xFFFFU
#define ARLO_CFG_KEY_COUNT 19U

/* One §7 config key with its frozen default and safety-v0 §7 ROM bounds. */
typedef struct arlo_config_key {
    uint16_t key;
    float default_value;
    float min_value;
    float max_value;
} arlo_config_key_t;

extern const arlo_config_key_t arlo_config_keys[19U];

/* Timing constants — protocol §9 timing summary. */
#define ARLO_TIMING_ACK_EXPECTED_MS 100U
#define ARLO_TIMING_ACK_EXPECTED_SLOW_MS 500U
/* ack_slow_messages: CFG_SAVE, CAL_WRITE_TABLE */
#define ARLO_TIMING_COMMAND_RETRIES 3U
#define ARLO_TIMING_RAW_WATCHDOG_MS 200U
#define ARLO_TIMING_PID_CMD_TIMEOUT_S 2.0f
#define ARLO_TIMING_DECODER_BYTE_GAP_FLUSH_MS 50U
#define ARLO_TIMING_HOST_LINK_LOSS_MS 500U
extern const float arlo_timing_reconnect_backoff_s[3]; /* 0.5f, 1.0f, 2.0f */
#define ARLO_TIMING_RECONNECT_BACKOFF_CAP_S 5.0f
/* telemetry_t_ms: u32 ms since boot, wrap-safe delta math */

/* COBS encode src[0..src_len) into dst (§1.1). Returns the encoded
 * length, or 0 if dst_cap is too small. */
size_t arlo_cobs_encode(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap);

/* COBS decode src[0..src_len) into dst. Returns arlo_status. */
int arlo_cobs_decode(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap,
                     size_t *out_len);

/* Encode one frame: COBS(msg_id | seq | body | crc16 LE) + 0x00
 * delimiter (§1.1/§1.2). Writes dst[0..*out_len); returns arlo_status. */
int arlo_frame_encode(uint8_t *dst, size_t dst_cap, size_t *out_len, uint8_t msg_id, uint8_t seq,
                      const uint8_t *body, size_t body_len);

/* Decode one delimited frame (src must end with the 0x00 delimiter).
 * Checks CRC, rejects unknown msg ids and truncated frames; copies
 * the body into body_out[0..body_cap). Returns arlo_status. */
int arlo_frame_decode(const uint8_t *src, size_t src_len, uint8_t *msg_id_out, uint8_t *seq_out,
                      uint8_t *body_out, size_t body_cap, size_t *body_len_out);

/* Per-message body codec — one fields struct plus encode/decode
 * between the struct and the exact §1 little-endian body bytes
 * (§4 message map, §5.1/§6 field layouts; no envelope bytes).
 * encode: ARLO_ERR_NULL on null args, ARLO_ERR_NO_SPACE if body_cap
 * is below ARLO_<MSG>_BODY_BYTES; writes exactly that many bytes.
 * decode: ARLO_ERR_TRUNCATED if body_len is short, ARLO_ERR_TOO_LONG
 * if long; fills the struct only on the exact length. */

/* HELLO (0x01) — body is 18 byte(s). */
#define ARLO_HELLO_BODY_BYTES 18U
typedef struct arlo_hello_fields {
    uint8_t major;
    uint8_t minor;
    char host_id[16];
} arlo_hello_fields_t;
int arlo_hello_encode(const arlo_hello_fields_t *fields, uint8_t *body, size_t body_cap,
                      size_t *body_len_out);
int arlo_hello_decode(const uint8_t *body, size_t body_len, arlo_hello_fields_t *fields_out);

/* HELLO_ACK (0x02) — body is 24 byte(s). */
#define ARLO_HELLO_ACK_BODY_BYTES 24U
typedef struct arlo_hello_ack_fields {
    uint8_t major;
    uint8_t minor;
    uint8_t fw_maj;
    uint8_t fw_min;
    uint8_t fw_patch;
    uint32_t board_id;
    uint16_t caps;
    uint8_t max_sample_hz;
    char git_hash[8];
    uint32_t build_date;
} arlo_hello_ack_fields_t;
int arlo_hello_ack_encode(const arlo_hello_ack_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out);
int arlo_hello_ack_decode(const uint8_t *body, size_t body_len,
                          arlo_hello_ack_fields_t *fields_out);

/* PING (0x03) — body is 4 byte(s). */
#define ARLO_PING_BODY_BYTES 4U
typedef struct arlo_ping_fields {
    uint32_t t_ms;
} arlo_ping_fields_t;
int arlo_ping_encode(const arlo_ping_fields_t *fields, uint8_t *body, size_t body_cap,
                     size_t *body_len_out);
int arlo_ping_decode(const uint8_t *body, size_t body_len, arlo_ping_fields_t *fields_out);

/* PONG (0x04) — body is 4 byte(s). */
#define ARLO_PONG_BODY_BYTES 4U
typedef struct arlo_pong_fields {
    uint32_t t_ms;
} arlo_pong_fields_t;
int arlo_pong_encode(const arlo_pong_fields_t *fields, uint8_t *body, size_t body_cap,
                     size_t *body_len_out);
int arlo_pong_decode(const uint8_t *body, size_t body_len, arlo_pong_fields_t *fields_out);

/* ACK (0x06) — body is 2 byte(s). */
#define ARLO_ACK_BODY_BYTES 2U
typedef struct arlo_ack_fields {
    uint8_t ref_id;
    uint8_t ref_seq;
} arlo_ack_fields_t;
int arlo_ack_encode(const arlo_ack_fields_t *fields, uint8_t *body, size_t body_cap,
                    size_t *body_len_out);
int arlo_ack_decode(const uint8_t *body, size_t body_len, arlo_ack_fields_t *fields_out);

/* NACK (0x07) — body is 3 byte(s). */
#define ARLO_NACK_BODY_BYTES 3U
typedef struct arlo_nack_fields {
    uint8_t ref_id;
    uint8_t ref_seq;
    uint8_t err_code;
} arlo_nack_fields_t;
int arlo_nack_encode(const arlo_nack_fields_t *fields, uint8_t *body, size_t body_cap,
                     size_t *body_len_out);
int arlo_nack_decode(const uint8_t *body, size_t body_len, arlo_nack_fields_t *fields_out);

/* RESET (0x08) — body is 4 byte(s). */
#define ARLO_RESET_BODY_BYTES 4U
#define ARLO_RESET_MAGIC 0xDEADBEEFU
typedef struct arlo_reset_fields {
    uint32_t magic;
} arlo_reset_fields_t;
int arlo_reset_encode(const arlo_reset_fields_t *fields, uint8_t *body, size_t body_cap,
                      size_t *body_len_out);
int arlo_reset_decode(const uint8_t *body, size_t body_len, arlo_reset_fields_t *fields_out);

/* NVM_ERASE (0x09) — body is 4 byte(s). */
#define ARLO_NVM_ERASE_BODY_BYTES 4U
#define ARLO_NVM_ERASE_MAGIC 0xC0FFEE00U
typedef struct arlo_nvm_erase_fields {
    uint32_t magic;
} arlo_nvm_erase_fields_t;
int arlo_nvm_erase_encode(const arlo_nvm_erase_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out);
int arlo_nvm_erase_decode(const uint8_t *body, size_t body_len,
                          arlo_nvm_erase_fields_t *fields_out);

/* CMD_VEL (0x10) — body is 8 byte(s). */
#define ARLO_CMD_VEL_BODY_BYTES 8U
typedef struct arlo_cmd_vel_fields {
    float v_m_s;
    float w_rad_s;
} arlo_cmd_vel_fields_t;
int arlo_cmd_vel_encode(const arlo_cmd_vel_fields_t *fields, uint8_t *body, size_t body_cap,
                        size_t *body_len_out);
int arlo_cmd_vel_decode(const uint8_t *body, size_t body_len, arlo_cmd_vel_fields_t *fields_out);

/* SET_MODE (0x11) — body is 1 byte(s). */
#define ARLO_SET_MODE_BODY_BYTES 1U
typedef struct arlo_set_mode_fields {
    uint8_t mode;
} arlo_set_mode_fields_t;
int arlo_set_mode_encode(const arlo_set_mode_fields_t *fields, uint8_t *body, size_t body_cap,
                         size_t *body_len_out);
int arlo_set_mode_decode(const uint8_t *body, size_t body_len, arlo_set_mode_fields_t *fields_out);

/* ESTOP (0x12) — body is 0 byte(s). */
#define ARLO_ESTOP_BODY_BYTES 0U
typedef struct arlo_estop_fields {
    uint8_t _unused; /* no payload fields (§4: —); C requires at least one member */
} arlo_estop_fields_t;
int arlo_estop_encode(const arlo_estop_fields_t *fields, uint8_t *body, size_t body_cap,
                      size_t *body_len_out);
int arlo_estop_decode(const uint8_t *body, size_t body_len, arlo_estop_fields_t *fields_out);

/* ESTOP_CLEAR (0x13) — body is 4 byte(s). */
#define ARLO_ESTOP_CLEAR_BODY_BYTES 4U
#define ARLO_ESTOP_CLEAR_MAGIC 0x53544F50U
typedef struct arlo_estop_clear_fields {
    uint32_t magic;
} arlo_estop_clear_fields_t;
int arlo_estop_clear_encode(const arlo_estop_clear_fields_t *fields, uint8_t *body, size_t body_cap,
                            size_t *body_len_out);
int arlo_estop_clear_decode(const uint8_t *body, size_t body_len,
                            arlo_estop_clear_fields_t *fields_out);

/* ODOM_CLEAR (0x14) — body is 0 byte(s). */
#define ARLO_ODOM_CLEAR_BODY_BYTES 0U
typedef struct arlo_odom_clear_fields {
    uint8_t _unused; /* no payload fields (§4: —); C requires at least one member */
} arlo_odom_clear_fields_t;
int arlo_odom_clear_encode(const arlo_odom_clear_fields_t *fields, uint8_t *body, size_t body_cap,
                           size_t *body_len_out);
int arlo_odom_clear_decode(const uint8_t *body, size_t body_len,
                           arlo_odom_clear_fields_t *fields_out);

/* ENC_CLEAR (0x15) — body is 0 byte(s). */
#define ARLO_ENC_CLEAR_BODY_BYTES 0U
typedef struct arlo_enc_clear_fields {
    uint8_t _unused; /* no payload fields (§4: —); C requires at least one member */
} arlo_enc_clear_fields_t;
int arlo_enc_clear_encode(const arlo_enc_clear_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out);
int arlo_enc_clear_decode(const uint8_t *body, size_t body_len,
                          arlo_enc_clear_fields_t *fields_out);

/* STATUS (0x20) — body is 29 byte(s). */
#define ARLO_STATUS_BODY_BYTES 29U
typedef struct arlo_status_fields {
    uint8_t mode;
    uint16_t flags;
    uint16_t cmd_age_ms;
    float v_cmd;
    float w_cmd;
    float v_meas;
    float w_meas;
    uint32_t uptime_ms;
    uint16_t packet_number;
    uint16_t resync_count;
} arlo_status_fields_t;
int arlo_status_encode(const arlo_status_fields_t *fields, uint8_t *body, size_t body_cap,
                       size_t *body_len_out);
int arlo_status_decode(const uint8_t *body, size_t body_len, arlo_status_fields_t *fields_out);

/* ODOM (0x21) — body is 32 byte(s). */
#define ARLO_ODOM_BODY_BYTES 32U
typedef struct arlo_odom_fields {
    float x;
    float y;
    float theta;
    float v;
    float w;
    int32_t enc_l;
    int32_t enc_r;
    uint32_t t_ms;
} arlo_odom_fields_t;
int arlo_odom_encode(const arlo_odom_fields_t *fields, uint8_t *body, size_t body_cap,
                     size_t *body_len_out);
int arlo_odom_decode(const uint8_t *body, size_t body_len, arlo_odom_fields_t *fields_out);

/* ENCODERS (0x22) — body is 20 byte(s). */
#define ARLO_ENCODERS_BODY_BYTES 20U
typedef struct arlo_encoders_fields {
    int32_t enc_l;
    int32_t enc_r;
    int32_t cps_l;
    int32_t cps_r;
    uint32_t t_ms;
} arlo_encoders_fields_t;
int arlo_encoders_encode(const arlo_encoders_fields_t *fields, uint8_t *body, size_t body_cap,
                         size_t *body_len_out);
int arlo_encoders_decode(const uint8_t *body, size_t body_len, arlo_encoders_fields_t *fields_out);

/* SAMPLE (0x23) — body is 16 byte(s). */
#define ARLO_SAMPLE_BODY_BYTES 16U
typedef struct arlo_sample_fields {
    uint32_t t_ms;
    int16_t pwm_l_us;
    int16_t pwm_r_us;
    int16_t cps_l;
    int16_t cps_r;
    int16_t tgt_cps_l;
    int16_t tgt_cps_r;
} arlo_sample_fields_t;
int arlo_sample_encode(const arlo_sample_fields_t *fields, uint8_t *body, size_t body_cap,
                       size_t *body_len_out);
int arlo_sample_decode(const uint8_t *body, size_t body_len, arlo_sample_fields_t *fields_out);

/* CAL_GET_TABLE (0x30) — body is 0 byte(s). */
#define ARLO_CAL_GET_TABLE_BODY_BYTES 0U
typedef struct arlo_cal_get_table_fields {
    uint8_t _unused; /* no payload fields (§4: —); C requires at least one member */
} arlo_cal_get_table_fields_t;
int arlo_cal_get_table_encode(const arlo_cal_get_table_fields_t *fields, uint8_t *body,
                              size_t body_cap, size_t *body_len_out);
int arlo_cal_get_table_decode(const uint8_t *body, size_t body_len,
                              arlo_cal_get_table_fields_t *fields_out);

/* CAL_TABLE (0x31) — body is 134 byte(s). */
#define ARLO_CAL_TABLE_BODY_BYTES 134U
typedef struct arlo_cal_table_fields {
    uint8_t n_left;
    uint8_t n_right;
    uint8_t reserved[2];
    int16_t pwm_l_us[16];
    int16_t cps_l[16];
    int16_t pwm_r_us[16];
    int16_t cps_r[16];
    uint16_t table_crc;
} arlo_cal_table_fields_t;
int arlo_cal_table_encode(const arlo_cal_table_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out);
int arlo_cal_table_decode(const uint8_t *body, size_t body_len,
                          arlo_cal_table_fields_t *fields_out);

/* CAL_WRITE_TABLE (0x32) — body is 134 byte(s). */
#define ARLO_CAL_WRITE_TABLE_BODY_BYTES 134U
typedef struct arlo_cal_write_table_fields {
    uint8_t n_left;
    uint8_t n_right;
    uint8_t reserved[2];
    int16_t pwm_l_us[16];
    int16_t cps_l[16];
    int16_t pwm_r_us[16];
    int16_t cps_r[16];
    uint16_t table_crc;
} arlo_cal_write_table_fields_t;
int arlo_cal_write_table_encode(const arlo_cal_write_table_fields_t *fields, uint8_t *body,
                                size_t body_cap, size_t *body_len_out);
int arlo_cal_write_table_decode(const uint8_t *body, size_t body_len,
                                arlo_cal_write_table_fields_t *fields_out);

/* CAL_CLEAR (0x33) — body is 4 byte(s). */
#define ARLO_CAL_CLEAR_BODY_BYTES 4U
#define ARLO_CAL_CLEAR_MAGIC 0x43414C30U
typedef struct arlo_cal_clear_fields {
    uint32_t magic;
} arlo_cal_clear_fields_t;
int arlo_cal_clear_encode(const arlo_cal_clear_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out);
int arlo_cal_clear_decode(const uint8_t *body, size_t body_len,
                          arlo_cal_clear_fields_t *fields_out);

/* RAW_MOTOR (0x34) — body is 4 byte(s). */
#define ARLO_RAW_MOTOR_BODY_BYTES 4U
typedef struct arlo_raw_motor_fields {
    int16_t pwm_l_us;
    int16_t pwm_r_us;
} arlo_raw_motor_fields_t;
int arlo_raw_motor_encode(const arlo_raw_motor_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out);
int arlo_raw_motor_decode(const uint8_t *body, size_t body_len,
                          arlo_raw_motor_fields_t *fields_out);

/* CFG_GET (0x40) — body is 2 byte(s). */
#define ARLO_CFG_GET_BODY_BYTES 2U
typedef struct arlo_cfg_get_fields {
    uint16_t key;
} arlo_cfg_get_fields_t;
int arlo_cfg_get_encode(const arlo_cfg_get_fields_t *fields, uint8_t *body, size_t body_cap,
                        size_t *body_len_out);
int arlo_cfg_get_decode(const uint8_t *body, size_t body_len, arlo_cfg_get_fields_t *fields_out);

/* CFG_SNAPSHOT (0x41) — body is 6 byte(s). */
#define ARLO_CFG_SNAPSHOT_BODY_BYTES 6U
typedef struct arlo_cfg_snapshot_fields {
    uint16_t key;
    float value;
} arlo_cfg_snapshot_fields_t;
int arlo_cfg_snapshot_encode(const arlo_cfg_snapshot_fields_t *fields, uint8_t *body,
                             size_t body_cap, size_t *body_len_out);
int arlo_cfg_snapshot_decode(const uint8_t *body, size_t body_len,
                             arlo_cfg_snapshot_fields_t *fields_out);

/* CFG_SET (0x42) — body is 6 byte(s). */
#define ARLO_CFG_SET_BODY_BYTES 6U
typedef struct arlo_cfg_set_fields {
    uint16_t key;
    float value;
} arlo_cfg_set_fields_t;
int arlo_cfg_set_encode(const arlo_cfg_set_fields_t *fields, uint8_t *body, size_t body_cap,
                        size_t *body_len_out);
int arlo_cfg_set_decode(const uint8_t *body, size_t body_len, arlo_cfg_set_fields_t *fields_out);

/* CFG_SAVE (0x43) — body is 4 byte(s). */
#define ARLO_CFG_SAVE_BODY_BYTES 4U
#define ARLO_CFG_SAVE_MAGIC 0x43464753U
typedef struct arlo_cfg_save_fields {
    uint32_t magic;
} arlo_cfg_save_fields_t;
int arlo_cfg_save_encode(const arlo_cfg_save_fields_t *fields, uint8_t *body, size_t body_cap,
                         size_t *body_len_out);
int arlo_cfg_save_decode(const uint8_t *body, size_t body_len, arlo_cfg_save_fields_t *fields_out);

/* CFG_LOAD (0x44) — body is 4 byte(s). */
#define ARLO_CFG_LOAD_BODY_BYTES 4U
#define ARLO_CFG_LOAD_MAGIC 0x4346474CU
typedef struct arlo_cfg_load_fields {
    uint32_t magic;
} arlo_cfg_load_fields_t;
int arlo_cfg_load_encode(const arlo_cfg_load_fields_t *fields, uint8_t *body, size_t body_cap,
                         size_t *body_len_out);
int arlo_cfg_load_decode(const uint8_t *body, size_t body_len, arlo_cfg_load_fields_t *fields_out);

/* CFG_CLEAR (0x45) — body is 4 byte(s). */
#define ARLO_CFG_CLEAR_BODY_BYTES 4U
#define ARLO_CFG_CLEAR_MAGIC 0x43464743U
typedef struct arlo_cfg_clear_fields {
    uint32_t magic;
} arlo_cfg_clear_fields_t;
int arlo_cfg_clear_encode(const arlo_cfg_clear_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out);
int arlo_cfg_clear_decode(const uint8_t *body, size_t body_len,
                          arlo_cfg_clear_fields_t *fields_out);

/* FAULT (0x50) — body is 16 byte(s). */
#define ARLO_FAULT_BODY_BYTES 16U
typedef struct arlo_fault_fields {
    uint16_t active_mask;
    uint16_t latched_mask;
    uint16_t event_count;
    uint16_t near_miss_count;
    uint16_t enc_spike_count;
    uint16_t cmd_reject_count;
    uint32_t t_ms;
} arlo_fault_fields_t;
int arlo_fault_encode(const arlo_fault_fields_t *fields, uint8_t *body, size_t body_cap,
                      size_t *body_len_out);
int arlo_fault_decode(const uint8_t *body, size_t body_len, arlo_fault_fields_t *fields_out);

/* FAULT_GET (0x51) — body is 0 byte(s). */
#define ARLO_FAULT_GET_BODY_BYTES 0U
typedef struct arlo_fault_get_fields {
    uint8_t _unused; /* no payload fields (§4: —); C requires at least one member */
} arlo_fault_get_fields_t;
int arlo_fault_get_encode(const arlo_fault_get_fields_t *fields, uint8_t *body, size_t body_cap,
                          size_t *body_len_out);
int arlo_fault_get_decode(const uint8_t *body, size_t body_len,
                          arlo_fault_get_fields_t *fields_out);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_CODEC_H */
