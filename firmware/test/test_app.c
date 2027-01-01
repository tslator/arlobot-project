/* test_app.c — Unity suite for the extracted superloop policy (core/app.c,
 * bead arlobot-8yy). The app is driven entirely through the frozen port
 * contracts with fakes: a controllable monotonic clock, a RAM nvm medium
 * behind the ports/nvm.h globals (with injectable per-commit time cost and
 * write failure), a byte-capture link, and settable encoder counts. The
 * suite pins the loop-policy contracts the sim smoke cases cannot see
 * cheaply: dispatch reply ordering behind the framing sink, the fixed-dt
 * skipped-tick rule across a blocking commit (no burst replay), the
 * suspend/resume pairing around every CFG_SAVE commit outcome, the reboot
 * handshake (step → take_reboot → boot), and the boot-fault report rule
 * (FAULT on the wire only while a link is open, safety-v0 §3).
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "app.h"
#include "arlobot_codec.h"
#include "dbc.h"
#include "dbc_test_handler.h"
#include "encoder.h"
#include "fault.h"
#include "motor.h"
#include "nvm.h"
#include "time.h"
#include "unity.h"

/* Compile the app TU directly into this suite (the linker then never pulls
 * core/app.o out of arlobot_core: every symbol it exports is already
 * defined here). The reason is the write_motor_outputs preconditions
 * ("app" labels 16/17): they guard a core defect that is unreachable
 * through the wire paths — RAW offsets saturate to ±500 at modectl ingest
 * (clamp_raw_pwm_us), the PID stage can only produce [1000, 2000] µs
 * (caltab validator domain + identity clamp), and the control tick only
 * computes non-zero offsets while the relay is on. So the violation tests
 * call the static write_motor_outputs directly with the bad arguments,
 * and a clean case proves normal ticks never fire the handler. */
#include "../core/app.c"

/* ---- fake ports ----------------------------------------------------------
 * The app binds nvm_ops = NULL, so nvmcore's default binding routes every
 * medium access through the ports/nvm.h globals implemented right here:
 * a flat RAM medium with two injection knobs (per-write_rows time cost —
 * the blocking-commit model — and a sticky write failure for the
 * NVM_ERROR path). */
#define FAKE_NVM_SIZE 2048U
#define FAKE_CAP 16384U

static uint8_t g_medium[FAKE_NVM_SIZE];
static uint32_t g_now;
static uint32_t g_commit_cost_ms;
static int g_nvm_fail_write;
static int g_nvm_fail_erase;
static int g_wdt_feeds;

/* Ordered actuator/erase/frame event log: every motor-port write, every
 * erase-row call, and every emitted wire frame appends an entry, so a
 * test can pin the physical output state AT the first erase row — the
 * last-value fakes alone cannot see ordering across the two seams — and
 * pin ACK-before-act ordering between a reply and the safe write that
 * follows it. kind: 'L'/'R' = pwm write (value is the center offset),
 * 'K' = relay write, 'E' = erase-row call, 'W' = row-write call (the
 * blocking-commit rows, for the mid-commit LVD ordering), 'T' = emitted
 * frame (value is the frame's msg id). */
#define EVT_CAP 1024U
static struct {
    char kind;
    int value;
} g_evt[EVT_CAP];
static size_t g_nevt;

static void evt_push(char kind, int value) {
    if (g_nevt < EVT_CAP) {
        g_evt[g_nevt].kind = kind;
        g_evt[g_nevt].value = value;
        g_nevt++;
    }
}

bool nvm_read(uint16_t off, uint8_t *buf, uint16_t len) {
    if ((uint32_t)off + len > FAKE_NVM_SIZE) {
        return false;
    }
    memcpy(buf, &g_medium[off], len);
    return true;
}

bool nvm_write_rows(uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    uint32_t bytes = (uint32_t)n_rows * NVM_ROW_SIZE;
    if (g_nvm_fail_write) {
        return false;
    }
    if ((uint32_t)off + bytes > FAKE_NVM_SIZE) {
        return false;
    }
    evt_push('W', (int)off); /* row-write call, ordered like 'E' (LVD mid-commit) */
    memcpy(&g_medium[off], buf, bytes);
    g_now += g_commit_cost_ms; /* the blocking-commit time model */
    return true;
}

bool nvm_erase_rows(uint16_t off, uint16_t n_rows) {
    uint32_t bytes = (uint32_t)n_rows * NVM_ROW_SIZE;
    evt_push('E', (int)off); /* records the attempt, incl. injected failures */
    if (g_nvm_fail_erase) {
        return false;
    }
    if ((uint32_t)off + bytes > FAKE_NVM_SIZE) {
        return false;
    }
    memset(&g_medium[off], 0, bytes);
    return true;
}

/* ports/nvm.h feed called by nvmcore's default-ops binding between rows
 * (the app binds nvm_ops = NULL). This suite's WDT model is the tick feed
 * counter g_wdt_feeds (fault.h seam), not this seam, so it is a sink: the
 * inter-row feed placement itself is pinned by test_nvm_boot. */
void nvm_wdt_feed(void) {}

/* ports/fault.h low-voltage port (arlobot-thlj.3): a one-shot latch the
 * tests arm with g_lvd_pending; the first poll after arming consumes it
 * (the PSoC sticky-bit semantics), so a run sees at most one event. */
static int g_lvd_pending;
bool fault_lvd_event(void) {
    int pending = g_lvd_pending;
    g_lvd_pending = 0;
    return pending != 0;
}

uint32_t time_ms(void) {
    return g_now;
}
void fault_wdt_feed(void) {
    g_wdt_feeds++;
}

static int g_pwm_l;
static int g_pwm_r;
static int g_relay;
void motor_set_pwm(motor_t wheel, int16_t pwm_us) {
    int offset = (int)pwm_us - MOTOR_PWM_CENTER_US;
    evt_push(wheel == MOTOR_LEFT ? 'L' : 'R', offset);
    if (wheel == MOTOR_LEFT) {
        g_pwm_l = offset;
    } else {
        g_pwm_r = offset;
    }
}
void motor_set_relay(bool enable) {
    evt_push('K', enable ? 1 : 0);
    g_relay = enable ? 1 : 0;
}

static int32_t g_enc_l;
static int32_t g_enc_r;
static int g_enc_clears;
int32_t encoder_get_counts(encoder_t which) {
    return which == ENCODER_LEFT ? g_enc_l : g_enc_r;
}
void encoder_clear(encoder_t which) {
    (void)which;
    g_enc_clears++;
    g_enc_l = 0;
    g_enc_r = 0;
}

/* Link fake: the shell feeds g_in before a step; every link_write_all is
 * captured into g_out (or fails, when g_link_fail). */
static uint8_t g_in[FAKE_CAP];
static size_t g_in_len;
static size_t g_in_pos;
static uint8_t g_out[FAKE_CAP];
static size_t g_out_len;
static int g_link_fail;
/* When nonzero, link_write_all returns DROPPED (backpressure: frame lost,
 * link alive) instead of writing. */
static int g_link_drop;
/* When nonzero, the FIRST link_read of a drain returns exactly this many
 * bytes (later reads return everything left), so a test can stage several
 * frames yet force them into separate reads (0 = one read returns
 * everything staged). */
static size_t g_first_read_len;
/* Sustained-producer knobs (arlobot-4jd6.10): g_read_chunk_bytes caps the
 * bytes one link_read hands over (models a link that delivers limited
 * chunks), and g_read_cost_ms advances the fake clock by that much on
 * every read that returns bytes (models the wall time a read + dispatch
 * costs on the wire). Together they stage a bounded burst whose full drain
 * burns real control periods — the starvation scenario the drain bound in
 * arlo_app_step() must defuse. Both 0 = the historical fake. */
static size_t g_read_chunk_bytes;
static uint32_t g_read_cost_ms;

uint16_t link_read(uint8_t *buf, uint16_t cap) {
    size_t avail = g_in_len - g_in_pos;
    size_t n = avail < (size_t)cap ? avail : (size_t)cap;
    if (g_read_chunk_bytes != 0U && n > g_read_chunk_bytes) {
        n = g_read_chunk_bytes;
    }
    if (g_first_read_len != 0U && g_in_pos == 0U && n > g_first_read_len) {
        n = g_first_read_len;
    }
    if (n == 0U) {
        return 0U;
    }
    memcpy(buf, &g_in[g_in_pos], n);
    g_in_pos += n;
    g_now += g_read_cost_ms; /* the per-read wall-clock cost model */
    return (uint16_t)n;
}

arlo_link_tx_t link_write_all(const uint8_t *data, uint16_t len, arlo_link_tx_class_t cls) {
    /* Record the emit on the shared event timeline (value = msg id) so a
     * test can pin frame-vs-motor-write ordering (ACK-before-act). */
    uint8_t id = 0U;
    uint8_t seq = 0U;
    uint8_t body[64];
    size_t blen = 0U;
    (void)cls;
    if (arlo_frame_decode(data, len, &id, &seq, body, sizeof body, &blen) == ARLO_OK) {
        evt_push('T', (int)id);
    }
    if (g_link_fail) {
        return ARLO_LINK_TX_DEAD;
    }
    if (g_link_drop) {
        return ARLO_LINK_TX_DROPPED;
    }
    memcpy(&g_out[g_out_len], data, len);
    g_out_len += len;
    return ARLO_LINK_TX_OK;
}

void link_flush(void) {}

/* ---- app under test + wire helpers --------------------------------------- */

static arlo_app_t app;
static uint8_t g_seq;

/* Stage one encoded frame in the link fake's read buffer; returns the
 * number of bytes appended (so a test can size a g_first_read_len chunk). */
static size_t send_msg(uint8_t id, const uint8_t *body, size_t blen) {
    uint8_t frame[ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK,
                          arlo_frame_encode(frame, sizeof frame, &n, id, ++g_seq, body, blen));
    TEST_ASSERT_TRUE(g_in_len + n <= FAKE_CAP);
    memcpy(&g_in[g_in_len], frame, n);
    g_in_len += n;
    return n;
}

static void send_hello(void) {
    arlo_hello_fields_t h;
    uint8_t body[ARLO_HELLO_BODY_BYTES];
    size_t n = 0;
    memset(&h, 0, sizeof h);
    h.major = 0U; /* the whole v0.x line */
    h.minor = 0U;
    memcpy(h.host_id, "test", 5);
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_hello_encode(&h, body, sizeof body, &n));
    send_msg(ARLO_MSG_HELLO, body, n);
}

static void send_cfg_save(uint32_t magic) {
    arlo_cfg_save_fields_t f = {magic};
    uint8_t body[ARLO_CFG_SAVE_BODY_BYTES];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_save_encode(&f, body, sizeof body, &n));
    send_msg(ARLO_MSG_CFG_SAVE, body, n);
}

static void send_cfg_set(uint16_t key, float value) {
    arlo_cfg_set_fields_t f = {key, value};
    uint8_t body[ARLO_CFG_SET_BODY_BYTES];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_set_encode(&f, body, sizeof body, &n));
    send_msg(ARLO_MSG_CFG_SET, body, n);
}

static void send_cfg_get(uint16_t key) {
    arlo_cfg_get_fields_t f = {key};
    uint8_t body[ARLO_CFG_GET_BODY_BYTES];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_get_encode(&f, body, sizeof body, &n));
    send_msg(ARLO_MSG_CFG_GET, body, n);
}

static void send_cfg_clear(uint32_t magic) {
    arlo_cfg_clear_fields_t f = {magic};
    uint8_t body[ARLO_CFG_CLEAR_BODY_BYTES];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_clear_encode(&f, body, sizeof body, &n));
    send_msg(ARLO_MSG_CFG_CLEAR, body, n);
}

static void send_cfg_load(uint32_t magic) {
    arlo_cfg_load_fields_t f = {magic};
    uint8_t body[ARLO_CFG_LOAD_BODY_BYTES];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_load_encode(&f, body, sizeof body, &n));
    send_msg(ARLO_MSG_CFG_LOAD, body, n);
}

/* Decoded view of everything the app wrote since the last parse. */
#define MAX_REPLIES 64U
#define REPLY_BODY 128U
typedef struct {
    uint8_t id;
    uint8_t seq;
    uint8_t body[REPLY_BODY];
    size_t blen;
} reply_t;
static reply_t g_replies[MAX_REPLIES];
static size_t g_nreplies;

static bool collect_replies(void) {
    size_t start = 0;
    g_nreplies = 0;
    for (size_t i = 0; i < g_out_len; i++) {
        if (g_out[i] != 0x00U) {
            continue;
        }
        reply_t r = {0};
        if (arlo_frame_decode(&g_out[start], i - start + 1U, &r.id, &r.seq, r.body, REPLY_BODY,
                              &r.blen) == ARLO_OK) {
            if (g_nreplies >= MAX_REPLIES) {
                return false;
            }
            g_replies[g_nreplies++] = r;
        }
        start = i + 1U;
    }
    return true;
}

static void parse_replies(void) {
    TEST_ASSERT_TRUE_MESSAGE(collect_replies(), "reply capture exceeds MAX_REPLIES");
}

/* Number of captured replies with msg id `id`. */
static int count_reply(uint8_t id) {
    int n = 0;
    for (size_t i = 0; i < g_nreplies; i++) {
        if (g_replies[i].id == id) {
            n++;
        }
    }
    return n;
}

static int step(void) {
    int rc = arlo_app_step(&app);
    parse_replies();
    return rc;
}

/* The f32 value of the last captured CFG_SNAPSHOT (the reply to a
 * single-key CFG_GET). Fails the test when no snapshot was captured. */
static float last_cfg_snapshot_value(void) {
    arlo_cfg_snapshot_fields_t s;
    for (size_t i = g_nreplies; i-- > 0U;) {
        if (g_replies[i].id == ARLO_MSG_CFG_SNAPSHOT) {
            int rc = arlo_cfg_snapshot_decode(g_replies[i].body, g_replies[i].blen, &s);
            TEST_ASSERT_EQUAL_INT(ARLO_OK, rc);
            return s.value;
        }
    }
    TEST_FAIL_MESSAGE("no CFG_SNAPSHOT reply captured");
    return 0.0f;
}

void setUp(void) {
    arlo_dbc_test_reset();
    memset(g_medium, 0, sizeof g_medium);
    memset(&g_in, 0, sizeof g_in);
    memset(&g_out, 0, sizeof g_out);
    g_in_len = g_in_pos = g_out_len = 0U;
    g_now = 1000U; /* the clock is never 0 at boot */
    g_commit_cost_ms = 0U;
    g_nvm_fail_write = 0;
    g_nvm_fail_erase = 0;
    g_link_fail = 0;
    g_link_drop = 0;
    g_first_read_len = 0U;
    g_read_chunk_bytes = 0U;
    g_read_cost_ms = 0U;
    g_wdt_feeds = 0;
    g_lvd_pending = 0;
    g_nevt = 0;
    g_pwm_l = g_pwm_r = g_relay = 0;
    g_enc_l = g_enc_r = 0;
    g_enc_clears = 0;
    g_seq = 0;

    /* kp-only cps-domain seed: with the harness kinematics (r=0.035,
     * cpr=1000 -> k ~ 4547 cps per m/s) a 0.3 m/s command yields a
     * ~1364 cps setpoint and a ~2728 cps output; the table-as-
     * feedforward stage (arlobot-tfc4.10) looks the identity fallback
     * (§6 v0.10: 4100 cps -> +500 us) up at setpoint + clamp(out,
     * +-1000) = ~2364 cps -> ~+288 us. Small commands (0.05 m/s ->
     * 227 cps setpoint, out 454 cps inside the trim band) map to
     * ~+83 us. */
    static const arlo_pid_params_t pid_params = {
        2.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.16f, 0.035f, 1000.0f,
    };
    static const arlo_pid_limits_t pid_limits = {0.5f, 2.0f, 1.0f, 4.0f};
    static const arlo_odom_params_t odom_params = {0.035f, 0.16f, 1000.0f};
    arlo_app_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.board_id = 0x51C70001U;
    cfg.git_hash = "test";
    cfg.caps = 0U;
    cfg.max_sample_hz = 100U;
    cfg.nvm_ops = NULL; /* the fake medium through the ports/nvm.h globals */
    cfg.pid_params = &pid_params;
    cfg.pid_limits = &pid_limits;
    cfg.odom_params = &odom_params;
    arlo_app_init(&app, &cfg);
    arlo_app_link_up(&app);
}

void tearDown(void) {}

/* ---- tests ---------------------------------------------------------------- */

static void append_reply(uint8_t seq) {
    size_t n = 0;
    int rc = arlo_frame_encode(&g_out[g_out_len], sizeof g_out - g_out_len, &n, ARLO_MSG_PONG, seq,
                               NULL, 0U);
    TEST_ASSERT_EQUAL_INT(ARLO_OK, rc);
    g_out_len += n;
}

static void test_reply_capture_capacity(void) {
    parse_replies();
    TEST_ASSERT_EQUAL_UINT(0U, g_nreplies);
    for (size_t i = 0; i < MAX_REPLIES; i++) {
        append_reply((uint8_t)i);
    }
    g_out[g_out_len++] = 0U; /* An invalid segment does not consume a reply slot. */
    parse_replies();
    TEST_ASSERT_EQUAL_UINT(MAX_REPLIES, g_nreplies);
    for (size_t i = 0; i < MAX_REPLIES; i++) {
        TEST_ASSERT_EQUAL_UINT(ARLO_MSG_PONG, g_replies[i].id);
        TEST_ASSERT_EQUAL_UINT(i, g_replies[i].seq);
    }

    append_reply(0U);
    TEST_ASSERT_FALSE(collect_replies());
    TEST_ASSERT_EQUAL_UINT(MAX_REPLIES, g_nreplies);
}

/* HELLO completes the handshake and the loop is READY; the boot ran the
 * encoder-clear pair (the plant standstill seam) exactly once per side. */
static void test_hello_ready(void) {
    send_hello();
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_SESSION_READY, app.session.state);
    TEST_ASSERT_EQUAL_UINT(1, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_HELLO_ACK, g_replies[0].id);
    TEST_ASSERT_EQUAL_INT(2, g_enc_clears); /* the boot standstill pair */
    TEST_ASSERT_EQUAL_UINT(0U, app.uptime_ms);
}

static void test_rejected_hello_preserves_active_pid_command(void) {
    arlo_set_mode_fields_t mode = {ARLO_MODE_PID};
    arlo_cmd_vel_fields_t cmd = {0.3f, 0.1f};
    arlo_hello_fields_t bad_hello;
    arlo_nack_fields_t nack;
    uint8_t body[ARLO_HELLO_BODY_BYTES];
    size_t n = 0;
    uint8_t bad_seq;
    uint32_t last_cmd_ms;

    send_hello();
    step();
    g_out_len = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_set_mode_encode(&mode, body, sizeof body, &n));
    send_msg(ARLO_MSG_SET_MODE, body, n);
    step();
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);

    g_out_len = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cmd_vel_encode(&cmd, body, sizeof body, &n));
    send_msg(ARLO_MSG_CMD_VEL, body, n);
    step();
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_PID, app.modectl.mode);
    TEST_ASSERT_TRUE(app.modectl.pid_cmd_active);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, cmd.v_m_s, app.pid.target_v);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, cmd.w_rad_s, app.pid.target_w);
    last_cmd_ms = app.modectl.pid_last_cmd_ms;

    memset(&bad_hello, 0, sizeof bad_hello);
    bad_hello.major = 1U;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_hello_encode(&bad_hello, body, sizeof body, &n));
    g_out_len = 0;
    send_msg(ARLO_MSG_HELLO, body, n);
    bad_seq = g_seq;
    step();
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_NACK, g_replies[0].id);
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_nack_decode(g_replies[0].body, g_replies[0].blen, &nack));
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_HELLO, nack.ref_id);
    TEST_ASSERT_EQUAL_UINT(bad_seq, nack.ref_seq);
    TEST_ASSERT_EQUAL_UINT(ARLO_NACK_VERSION_MISMATCH, nack.err_code);
    TEST_ASSERT_EQUAL_UINT(ARLO_SESSION_READY, app.session.state);
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_PID, app.modectl.mode);
    TEST_ASSERT_TRUE(app.modectl.pid_cmd_active);
    TEST_ASSERT_EQUAL_UINT32(last_cmd_ms, app.modectl.pid_last_cmd_ms);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, cmd.v_m_s, app.pid.target_v);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, cmd.w_rad_s, app.pid.target_w);
}

/* Reply order inside one drain: every frame handled in link order, each
 * answered before the next is touched (PONG echo, then the CFG_GET
 * snapshot + ACK). */
static void test_reply_order_within_drain(void) {
    arlo_ping_fields_t ping = {1234U};
    arlo_cfg_get_fields_t get = {ARLO_CFG_KIN_CPR};
    uint8_t body[16];
    size_t n = 0;

    send_hello();
    step();
    g_out_len = 0;

    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ping_encode(&ping, body, sizeof body, &n));
    send_msg(ARLO_MSG_PING, body, n);
    n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_get_encode(&get, body, sizeof body, &n));
    send_msg(ARLO_MSG_CFG_GET, body, n);
    step();

    TEST_ASSERT_EQUAL_UINT(3, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_PONG, g_replies[0].id);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_CFG_SNAPSHOT, g_replies[1].id);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[2].id);
    /* The PONG echoes the PING's t_ms unchanged. */
    arlo_pong_fields_t pong;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_pong_decode(g_replies[0].body, g_replies[0].blen, &pong));
    TEST_ASSERT_EQUAL_UINT(1234U, pong.t_ms);
}

static void test_cfg_get_full_snapshot_is_ordered_and_acked(void) {
    arlo_cfg_snapshot_fields_t snapshot;
    arlo_ack_fields_t ack;

    send_hello();
    step();
    g_out_len = 0;
    send_cfg_get(ARLO_CFG_SNAPSHOT_KEY);
    uint8_t seq = g_seq;
    step();

    TEST_ASSERT_EQUAL_UINT(ARLO_CFG_KEY_COUNT + 2U, g_nreplies);
    for (size_t i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        TEST_ASSERT_EQUAL_UINT(ARLO_MSG_CFG_SNAPSHOT, g_replies[i].id);
        TEST_ASSERT_EQUAL_INT(
            ARLO_OK, arlo_cfg_snapshot_decode(g_replies[i].body, g_replies[i].blen, &snapshot));
        TEST_ASSERT_EQUAL_UINT(arlo_config_keys[i].key, snapshot.key);
        TEST_ASSERT_FLOAT_WITHIN(0.0001f, app.cfg.values[i], snapshot.value);
    }
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_CFG_SNAPSHOT, g_replies[ARLO_CFG_KEY_COUNT].id);
    TEST_ASSERT_EQUAL_INT(ARLO_OK,
                          arlo_cfg_snapshot_decode(g_replies[ARLO_CFG_KEY_COUNT].body,
                                                   g_replies[ARLO_CFG_KEY_COUNT].blen, &snapshot));
    TEST_ASSERT_EQUAL_UINT(ARLO_CFG_SNAPSHOT_KEY, snapshot.key);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.0f, snapshot.value);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[ARLO_CFG_KEY_COUNT + 1U].id);
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ack_decode(g_replies[ARLO_CFG_KEY_COUNT + 1U].body,
                                                   g_replies[ARLO_CFG_KEY_COUNT + 1U].blen, &ack));
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_CFG_GET, ack.ref_id);
    TEST_ASSERT_EQUAL_UINT(seq, ack.ref_seq);
}

/* Fixed-dt rule across a blocking commit (E4/B10): a CFG_SAVE whose row
 * writes burn 120 ms of wall clock must cost the loop exactly ONE control
 * tick — the overdue ticks are dropped by the re-prime, never burst-
 * replayed — and the WDT feed count moves with the ticks, not the clock. */
static void test_blocking_commit_skips_missed_ticks(void) {
    send_hello();
    step();
    TEST_ASSERT_EQUAL_UINT(0U, app.uptime_ms);

    g_commit_cost_ms = 120U; /* 6 missed ticks' worth of wall time */
    send_cfg_save(ARLO_CFG_SAVE_MAGIC);
    step();

    TEST_ASSERT_EQUAL_UINT(20U, app.uptime_ms); /* exactly one tick ran */
    TEST_ASSERT_EQUAL_INT(1, g_wdt_feeds);      /* one feed per control tick */
    /* The commit completed and was ACKed inside the same pass. */
    int acked = 0;
    for (size_t i = 0; i < g_nreplies; i++) {
        if (g_replies[i].id == ARLO_MSG_ACK) {
            acked = 1;
        }
    }
    TEST_ASSERT_TRUE(acked);

    /* The re-primed clock resumes on a fresh period: no catch-up burst
     * while the clock stands still, and the next tick lands one full
     * period later. */
    step();
    TEST_ASSERT_EQUAL_UINT(20U, app.uptime_ms);
    g_now += 20U;
    step();
    TEST_ASSERT_EQUAL_UINT(40U, app.uptime_ms);
}

/* The sanctioned-blocker window must bracket the commit on EVERY result
 * path (safety-v0 §4): after a CFG_SAVE — accepted, payload-rejected, or
 * medium-failed — the overrun detector is back to unsuspended. */
static void test_suspend_resets_on_ok_commit(void) {
    send_hello();
    step();
    send_cfg_save(ARLO_CFG_SAVE_MAGIC);
    step();
    TEST_ASSERT_EQUAL_UINT(0U, app.safety.suspended);
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&app.nvm));
}

static void test_suspend_resets_on_bad_payload(void) {
    send_hello();
    step();
    send_cfg_save(0U); /* wrong magic: NACK(BAD_PAYLOAD), no commit */
    step();
    TEST_ASSERT_EQUAL_UINT(0U, app.safety.suspended);
    int nacked = 0;
    for (size_t i = 0; i < g_nreplies; i++) {
        if (g_replies[i].id == ARLO_MSG_NACK) {
            arlo_nack_fields_t nk;
            TEST_ASSERT_EQUAL_INT(ARLO_OK,
                                  arlo_nack_decode(g_replies[i].body, g_replies[i].blen, &nk));
            TEST_ASSERT_EQUAL_UINT(ARLO_NACK_BAD_PAYLOAD, nk.err_code);
            nacked = 1;
        }
    }
    TEST_ASSERT_TRUE(nacked);
}

static void test_suspend_resets_on_nvm_error(void) {
    send_hello();
    step();
    g_nvm_fail_write = 1;
    send_cfg_save(ARLO_CFG_SAVE_MAGIC);
    step();
    TEST_ASSERT_EQUAL_UINT(0U, app.safety.suspended);
    int nacked = 0;
    for (size_t i = 0; i < g_nreplies; i++) {
        if (g_replies[i].id == ARLO_MSG_NACK) {
            arlo_nack_fields_t nk;
            TEST_ASSERT_EQUAL_INT(ARLO_OK,
                                  arlo_nack_decode(g_replies[i].body, g_replies[i].blen, &nk));
            TEST_ASSERT_EQUAL_UINT(ARLO_NACK_NVM_ERROR, nk.err_code);
            nacked = 1;
        }
    }
    TEST_ASSERT_TRUE(nacked);
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&app.nvm));
}

/* Reboot handshake (protocol §4, ADR-0033): RESET is ACKed and step()
 * reports the request; the boot with a fault cause runs while the link is
 * open and pushes its FAULT frame on the wire BEFORE the adapter severs
 * (safety-v0 §3), latching the fault and mirroring it into modectl. */
static void test_reboot_handshake_and_boot_fault_report(void) {
    arlo_reset_fields_t rst = {ARLO_RESET_MAGIC};
    uint8_t body[ARLO_RESET_BODY_BYTES];
    size_t n = 0;

    send_hello();
    step();
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_reset_encode(&rst, body, sizeof body, &n));
    send_msg(ARLO_MSG_RESET, body, n);
    TEST_ASSERT_EQUAL_INT(1, step());

    uint16_t code = 0xFFFFU;
    TEST_ASSERT_EQUAL_INT(1, arlo_app_take_reboot(&app, &code));
    TEST_ASSERT_EQUAL_UINT(0U, code); /* clean command boot */
    TEST_ASSERT_EQUAL_INT(0, arlo_app_take_reboot(&app, NULL));

    g_out_len = 0;
    arlo_app_boot(&app, ARLO_FAULT_WDT_RESET);
    parse_replies();
    int faulted = 0;
    for (size_t i = 0; i < g_nreplies; i++) {
        if (g_replies[i].id == ARLO_MSG_FAULT) {
            faulted = 1;
        }
    }
    TEST_ASSERT_TRUE(faulted);
    TEST_ASSERT_NOT_EQUAL(0U, app.safety.latched_mask);
    TEST_ASSERT_EQUAL_UINT(1U, app.modectl.fw_fault);
    TEST_ASSERT_EQUAL_UINT(0U, app.uptime_ms); /* boot table */
}

/* ---- NVM_ERASE safe-output ordering (safety-v0 S18) ---------------------- */

/* Index of the first erase-row event in the log, or -1 when none reached
 * the medium. */
static int first_erase_evt(void) {
    for (size_t i = 0; i < g_nevt; i++) {
        if (g_evt[i].kind == 'E') {
            return (int)i;
        }
    }
    return -1;
}

/* Value of the last event of `kind` strictly before index `limit`, or
 * 0x7FFF when no such write happened — a missing safe write must never
 * alias into a passing 0. */
static int last_evt_before(char kind, int limit) {
    for (int i = limit - 1; i >= 0; i--) {
        if (g_evt[i].kind == kind) {
            return g_evt[i].value;
        }
    }
    return 0x7FFF;
}

/* Index of the nth (0-based) event of `kind`, or -1 when fewer exist. */
static int nth_evt_idx(char kind, int n) {
    for (size_t i = 0; i < g_nevt; i++) {
        if (g_evt[i].kind == kind) {
            if (n == 0) {
                return (int)i;
            }
            n--;
        }
    }
    return -1;
}

/* Index of the last event of `kind` strictly before `limit`, or -1 when no
 * such event exists (index form of last_evt_before: -1 can never alias a
 * real position). */
static int idx_last_evt_before(char kind, int limit) {
    for (int i = limit - 1; i >= 0; i--) {
        if (g_evt[i].kind == kind) {
            return i;
        }
    }
    return -1;
}

/* Index of the first event of `kind` carrying `value`, or -1 when none. */
static int idx_first_evt(char kind, int value) {
    for (size_t i = 0; i < g_nevt; i++) {
        if (g_evt[i].kind == kind && g_evt[i].value == value) {
            return (int)i;
        }
    }
    return -1;
}

/* Index of the last event of `kind` carrying `value`, or -1 when none. */
static int idx_last_evt(char kind, int value) {
    for (int i = (int)g_nevt - 1; i >= 0; i--) {
        if (g_evt[i].kind == kind && g_evt[i].value == value) {
            return i;
        }
    }
    return -1;
}

/* Drive the loop into RAW with the relay energized and an off-center PWM
 * actually applied to the ports. Entry arms the 500 ms settle hold, so
 * the RAW request only lands once the window elapses; the PINGs feed the
 * 200 ms RAW watchdog (safety-v0 §3.2) while the clock advances. */
static void enter_raw_with_motion(void) {
    arlo_set_mode_fields_t mode = {ARLO_MODE_RAW};
    arlo_raw_motor_fields_t raw = {120, -80};
    arlo_ping_fields_t ping = {7U};
    uint8_t body[16];
    size_t n = 0;

    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_set_mode_encode(&mode, body, sizeof body, &n));
    send_msg(ARLO_MSG_SET_MODE, body, n);
    step();
    n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_raw_motor_encode(&raw, body, sizeof body, &n));
    send_msg(ARLO_MSG_RAW_MOTOR, body, n);
    step();
    for (int i = 0; i < 26; i++) { /* 520 ms of live ticks */
        g_now += 20U;
        n = 0;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ping_encode(&ping, body, sizeof body, &n));
        send_msg(ARLO_MSG_PING, body, n);
        step();
    }
    /* The setup must be live: relay on, off-center PWM on the ports. */
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_RAW, app.modectl.mode);
    TEST_ASSERT_EQUAL_INT(1, g_relay);
    TEST_ASSERT_EQUAL_INT(120, g_pwm_l);
    TEST_ASSERT_EQUAL_INT(-80, g_pwm_r);
}

/* NVM_ERASE ordering (safety-v0 S18, ADR-0033): ACK out, THEN the safe
 * physical outputs (centered PWM, relay off), THEN the first erase row.
 * The erase blocks the loop until the reboot, so whatever is on the ports
 * when the first row is touched stays applied for the whole erase. */
static void test_nvm_erase_safe_outputs_before_first_erase_row(void) {
    arlo_nvm_erase_fields_t erase = {ARLO_NVM_ERASE_MAGIC};
    uint8_t body[ARLO_NVM_ERASE_BODY_BYTES];
    size_t n = 0;

    send_hello();
    step();
    enter_raw_with_motion();

    g_out_len = 0;
    g_nevt = 0; /* pin only the erase window */
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_nvm_erase_encode(&erase, body, sizeof body, &n));
    send_msg(ARLO_MSG_NVM_ERASE, body, n);
    TEST_ASSERT_EQUAL_INT(1, step()); /* reboot pending either way */

    /* ACK-then-act (C21): the ACK is the whole reply. */
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);

    int e = first_erase_evt();
    TEST_ASSERT_TRUE_MESSAGE(e >= 0, "no erase-row call reached the medium");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('L', e),
                                  "left PWM not centered before the first erase row");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('R', e),
                                  "right PWM not centered before the first erase row");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('K', e),
                                  "relay not off before the first erase row");

    uint16_t code = 0xFFFFU;
    TEST_ASSERT_EQUAL_INT(1, arlo_app_take_reboot(&app, &code));
    TEST_ASSERT_EQUAL_UINT(0U, code); /* clean erase: command reboot */
}

/* The failure path is covered by construction: the outputs go safe before
 * the erase starts, so a failed erase — which still reboots, with the
 * taxonomy code — can never have run with the old PWM/relay applied. */
static void test_nvm_erase_failure_path_keeps_safe_outputs_first(void) {
    arlo_nvm_erase_fields_t erase = {ARLO_NVM_ERASE_MAGIC};
    uint8_t body[ARLO_NVM_ERASE_BODY_BYTES];
    size_t n = 0;

    send_hello();
    step();
    enter_raw_with_motion();

    g_out_len = 0;
    g_nevt = 0;
    g_nvm_fail_erase = 1;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_nvm_erase_encode(&erase, body, sizeof body, &n));
    send_msg(ARLO_MSG_NVM_ERASE, body, n);
    TEST_ASSERT_EQUAL_INT(1, step());

    int e = first_erase_evt();
    TEST_ASSERT_TRUE_MESSAGE(e >= 0, "no erase-row attempt reached the medium");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('L', e),
                                  "left PWM not centered before the first erase row");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('R', e),
                                  "right PWM not centered before the first erase row");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('K', e),
                                  "relay not off before the first erase row");

    uint16_t code = 0xFFFFU;
    TEST_ASSERT_EQUAL_INT(1, arlo_app_take_reboot(&app, &code));
    TEST_ASSERT_EQUAL_UINT(ARLO_FAULT_NVM_ERASE_FAILED, code);
}

/* ---- trailing frames after a reboot request (arlobot-thlj.9) ------------
 * One link read can carry [reboot request][further commands], and
 * arlo_framing_feed dispatches EVERY complete frame in that buffer. Once
 * a reboot is requested the link is dead until the boot handshake, so the
 * sink must silently drop any later frame in the same drain: no state
 * change, no response, before the reboot. */

/* RESET + trailing SET_MODE(PID) in one read: the RESET ACK is the last
 * frame on the wire and the mode never leaves IDLE. */
static void test_reset_drops_trailing_frame_in_same_read(void) {
    arlo_reset_fields_t rst = {ARLO_RESET_MAGIC};
    arlo_set_mode_fields_t mode = {ARLO_MODE_PID};
    uint8_t body[ARLO_RESET_BODY_BYTES];
    size_t n = 0;

    send_hello();
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);

    g_out_len = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_reset_encode(&rst, body, sizeof body, &n));
    send_msg(ARLO_MSG_RESET, body, n);
    n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_set_mode_encode(&mode, body, sizeof body, &n));
    send_msg(ARLO_MSG_SET_MODE, body, n);
    TEST_ASSERT_EQUAL_INT(1, step()); /* reboot pending */

    /* The RESET ACK is the LAST emitted frame: the trailing SET_MODE
     * neither responded nor moved the FSM. */
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);
    arlo_ack_fields_t ack;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ack_decode(g_replies[0].body, g_replies[0].blen, &ack));
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_RESET, ack.ref_id);
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);
}

/* NVM_ERASE + trailing CFG_SET in one read: the erase is applied, the
 * NVM_ERASE ACK is the last frame, and the trailing CFG_SET changed
 * neither the live config nor the wire. */
static void test_nvm_erase_drops_trailing_frame_in_same_read(void) {
    arlo_nvm_erase_fields_t erase = {ARLO_NVM_ERASE_MAGIC};
    uint8_t body[ARLO_NVM_ERASE_BODY_BYTES];
    size_t n = 0;
    float before = 0.0f;
    float after = 0.0f;

    send_hello();
    step();
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_get(&app.cfg, ARLO_CFG_KIN_CPR, &before));

    g_out_len = 0;
    g_nevt = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_nvm_erase_encode(&erase, body, sizeof body, &n));
    send_msg(ARLO_MSG_NVM_ERASE, body, n);
    send_cfg_set(ARLO_CFG_KIN_CPR, 2000.0f);
    TEST_ASSERT_EQUAL_INT(1, step()); /* reboot pending either way */

    /* The erase itself happened: rows reached the medium, clean command
     * reboot. */
    TEST_ASSERT_TRUE_MESSAGE(first_erase_evt() >= 0, "no erase-row call reached the medium");
    uint16_t code = 0xFFFFU;
    TEST_ASSERT_EQUAL_INT(1, arlo_app_take_reboot(&app, &code));
    TEST_ASSERT_EQUAL_UINT(0U, code);

    /* The trailing CFG_SET neither responded nor changed the config. */
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);
    arlo_ack_fields_t ack;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ack_decode(g_replies[0].body, g_replies[0].blen, &ack));
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_NVM_ERASE, ack.ref_id);
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_get(&app.cfg, ARLO_CFG_KIN_CPR, &after));
    TEST_ASSERT_EQUAL_FLOAT(before, after);
}

/* Ordering preserved: CFG_SET + RESET in one read — the CFG_SET is
 * applied and ACKed FIRST, then the RESET ACK, then the reboot request
 * (ACK-then-act and preceding-frame ordering intact). */
static void test_frame_before_reset_is_applied_and_acked_first(void) {
    arlo_reset_fields_t rst = {ARLO_RESET_MAGIC};
    uint8_t body[ARLO_RESET_BODY_BYTES];
    size_t n = 0;

    send_hello();
    step();
    g_out_len = 0;
    send_cfg_set(ARLO_CFG_KIN_CPR, 2000.0f);
    uint8_t cfg_seq = g_seq;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_reset_encode(&rst, body, sizeof body, &n));
    send_msg(ARLO_MSG_RESET, body, n);
    TEST_ASSERT_EQUAL_INT(1, step());

    TEST_ASSERT_EQUAL_UINT(2U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[1].id);
    /* The ACK bodies pin the order: CFG_SET's ACK first, RESET's second. */
    arlo_ack_fields_t a0;
    arlo_ack_fields_t a1;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ack_decode(g_replies[0].body, g_replies[0].blen, &a0));
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ack_decode(g_replies[1].body, g_replies[1].blen, &a1));
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_CFG_SET, a0.ref_id);
    TEST_ASSERT_EQUAL_UINT(cfg_seq, a0.ref_seq);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_RESET, a1.ref_id);
    /* The preceding CFG_SET really applied (live kin value). */
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 2000.0f, app.odom_params.cpr);
}

/* Reboot request arriving in a SECOND read of the same step, with a
 * trailing frame behind it in that read: the sink guard drops the
 * trailing frame (the loop break only stops later reads). */
static void test_reboot_in_second_read_drops_trailing_frame(void) {
    arlo_cfg_get_fields_t get = {ARLO_CFG_KIN_CPR};
    arlo_reset_fields_t rst = {ARLO_RESET_MAGIC};
    arlo_set_mode_fields_t mode = {ARLO_MODE_PID};
    uint8_t body[ARLO_RESET_BODY_BYTES];
    size_t n = 0;

    send_hello();
    step();
    g_out_len = 0;
    /* Stage three frames, but the first read returns only the CFG_GET:
     * read 1 = [CFG_GET], read 2 = [RESET][SET_MODE] in one buffer. */
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_get_encode(&get, body, sizeof body, &n));
    size_t first_len = send_msg(ARLO_MSG_CFG_GET, body, n);
    n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_reset_encode(&rst, body, sizeof body, &n));
    send_msg(ARLO_MSG_RESET, body, n);
    n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_set_mode_encode(&mode, body, sizeof body, &n));
    send_msg(ARLO_MSG_SET_MODE, body, n);
    g_first_read_len = first_len;
    TEST_ASSERT_EQUAL_INT(1, step());

    /* Read 1 answered the CFG_GET (snapshot + ACK); read 2 emitted only
     * the RESET ACK — the trailing SET_MODE was dropped silently. */
    TEST_ASSERT_EQUAL_UINT(3U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_CFG_SNAPSHOT, g_replies[0].id);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[1].id);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[2].id);
    arlo_ack_fields_t ack;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ack_decode(g_replies[2].body, g_replies[2].blen, &ack));
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_RESET, ack.ref_id); /* last frame: the RESET ACK */
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);
}

/* ---- low-voltage → safe motor shutdown (arlobot-thlj.3) -------------------
 * safety-v0 §2: a low-voltage event must force IDLE (relay off)
 * immediately. The consumer polls fault_lvd_event() in the control tick
 * and the core polls it at the inter-row sites of the two blocking loops,
 * so no blocking window can delay the relay drop past one row. */

/* LVD while driving in RAW: the tick that sees the event must end with
 * safe physical outputs (centered PWM, relay off) and an IDLE FSM — the
 * relay drops in the SAME tick, before any further live output. */
static void test_lvd_while_driving_forces_safe_outputs_same_tick(void) {
    send_hello();
    step();
    enter_raw_with_motion();

    g_nevt = 0; /* pin only the LVD tick */
    g_lvd_pending = 1;
    g_now += 20U;
    step();

    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('L', (int)g_nevt),
                                  "left PWM not centered on the LVD tick");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('R', (int)g_nevt),
                                  "right PWM not centered on the LVD tick");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('K', (int)g_nevt),
                                  "relay not off on the LVD tick");
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);

    /* The latch is one-shot (sticky-bit semantics): the next tick must
     * not re-fire, and IDLE stays IDLE (no motion resumes on its own). */
    g_now += 20U;
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);
    TEST_ASSERT_EQUAL_INT(0, last_evt_before('L', (int)g_nevt));
}

/* LVD mid-NVM_ERASE: the erase handler already parks the outputs before
 * the first row, so a safe write AFTER the first erase row can only come
 * from the core's inter-row LVD hook — proving the blocking loop itself
 * responds (safety-v0 §2 "immediately", including during blocking ops). */
static void test_lvd_mid_erase_writes_safe_outputs_between_rows(void) {
    arlo_nvm_erase_fields_t erase = {ARLO_NVM_ERASE_MAGIC};
    uint8_t body[ARLO_NVM_ERASE_BODY_BYTES];
    size_t n = 0;

    send_hello();
    step();
    enter_raw_with_motion();

    g_nevt = 0;
    g_lvd_pending = 1;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_nvm_erase_encode(&erase, body, sizeof body, &n));
    send_msg(ARLO_MSG_NVM_ERASE, body, n);
    step(); /* the erase blocks inside the drain; reboot pending */

    int e1 = nth_evt_idx('E', 0);
    int e2 = nth_evt_idx('E', 1);
    TEST_ASSERT_TRUE(e1 >= 0);
    TEST_ASSERT_TRUE_MESSAGE(e2 > e1, "erase did not reach a second row");
    int li = idx_last_evt_before('L', e2);
    TEST_ASSERT_TRUE_MESSAGE(li > e1, "no safe PWM write between erase rows");
    TEST_ASSERT_EQUAL_INT(0, g_evt[li].value);
    TEST_ASSERT_EQUAL_INT(0, last_evt_before('K', e2));
}

/* LVD mid-CFG_SAVE commit: unlike the erase, the commit handler leaves
 * the RAW outputs live (a save does not stop the machine), so the ONLY
 * safe write in the row window comes from the core's inter-row hook. */
static void test_lvd_mid_commit_writes_safe_outputs_between_rows(void) {
    send_hello();
    step();
    enter_raw_with_motion();

    g_nevt = 0;
    g_lvd_pending = 1;
    send_cfg_save(ARLO_CFG_SAVE_MAGIC);
    step();

    int w1 = nth_evt_idx('W', 0);
    TEST_ASSERT_TRUE_MESSAGE(w1 >= 0, "commit wrote no rows");
    int wlast = w1;
    for (int k = 1; nth_evt_idx('W', k) >= 0; k++) {
        wlast = nth_evt_idx('W', k);
    }
    TEST_ASSERT_TRUE_MESSAGE(wlast > w1, "commit wrote a single row");
    int li = idx_last_evt_before('L', wlast);
    TEST_ASSERT_TRUE_MESSAGE(li > w1, "no safe PWM write between commit rows");
    TEST_ASSERT_EQUAL_INT(0, g_evt[li].value);
}

/* Guard: with no LVD event, nothing extra parks the outputs — the tick
 * keeps writing the live RAW pair, and a commit writes no safe outputs
 * between its rows. */
static void test_no_lvd_event_never_writes_safe_outputs(void) {
    send_hello();
    step();
    enter_raw_with_motion();

    g_now += 20U;
    step();
    g_now += 20U;
    step();
    TEST_ASSERT_EQUAL_INT(120, last_evt_before('L', (int)g_nevt));
    TEST_ASSERT_EQUAL_INT(-80, last_evt_before('R', (int)g_nevt));
    TEST_ASSERT_EQUAL_INT(1, last_evt_before('K', (int)g_nevt));

    g_nevt = 0;
    send_cfg_save(ARLO_CFG_SAVE_MAGIC);
    step();
    int w1 = nth_evt_idx('W', 0);
    TEST_ASSERT_TRUE(w1 >= 0);
    int wlast = w1;
    for (int k = 1; nth_evt_idx('W', k) >= 0; k++) {
        wlast = nth_evt_idx('W', k);
    }
    TEST_ASSERT_TRUE(wlast > w1);
    TEST_ASSERT_TRUE_MESSAGE(idx_last_evt_before('L', wlast) < w1,
                             "safe write appeared between commit rows without LVD");
}

/* Post-LVD subsequent behavior: the LVD latch is one-shot (ports/fault.h —
 * "one true per event") and the safety-v0 §5 persistent fault latching does
 * NOT apply to LVD (§2 only forces IDLE; no fw_fault code is raised), so
 * after the LVD tick forced IDLE, an explicit new mode entry must be
 * accepted again and drive live outputs. The four tests above pin only the
 * safe side of the event; without this one, a hypothetical "LVD latches
 * forever and blocks all mode entry" regression would pass them all. */
static void test_after_lvd_new_mode_entry_is_accepted_and_drives(void) {
    send_hello();
    step();
    enter_raw_with_motion();

    /* The LVD tick: forces IDLE with safe outputs (pinned in detail by
     * test_lvd_while_driving_forces_safe_outputs_same_tick). */
    g_lvd_pending = 1;
    g_now += 20U;
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);
    TEST_ASSERT_EQUAL_INT(0, last_evt_before('K', (int)g_nevt));

    /* Explicit new entry after the event: RAW re-entry + motion must be
     * accepted (no residual LVD latch blocks mode entry), and once the
     * settle window elapses the ports must show live motion again. The
     * event log is reset first so the live writes are pinned inside this
     * post-LVD window, not as stale values from before the event; the
     * helper itself pins mode RAW with the relay on at the end. The reply
     * capture is cleared too: the second full entry would overflow
     * MAX_REPLIES with the first entry's PONGs still staged. */
    g_out_len = 0;
    g_nevt = 0;
    enter_raw_with_motion();
    TEST_ASSERT_EQUAL_INT(120, last_evt_before('L', (int)g_nevt));
    TEST_ASSERT_EQUAL_INT(-80, last_evt_before('R', (int)g_nevt));
    TEST_ASSERT_EQUAL_INT(1, last_evt_before('K', (int)g_nevt));
}

/* ---- ESTOP / runtime-fault safe outputs (arlobot-thlj.4) ------------------
 * The required maximum shutdown latency, pinned at the motor-port seam:
 *  - ESTOP: safe physical outputs (centered PWM, relay off) land in the
 *    SAME step that consumes the frame — zero extra control ticks — even
 *    while the inbound queue is busy, and only after the ACK (the
 *    documented ACK-before-act ordering, protocol §3).
 *  - runtime fault: the tick in which the fault latches ends with safe
 *    physical outputs (the latched-fault → force-IDLE mirror runs
 *    before the tick's PWM write-out), including with a busy drain.
 * The WDT feed cadence (one feed per control tick) is unchanged. */

/* ESTOP while driving in RAW, clock frozen: no control tick can run in
 * the consuming step, so the safe writes on the ports can only come from
 * the synchronous push in the frame sink. */
static void test_estop_pushes_safe_outputs_in_the_consuming_step(void) {
    send_hello();
    step();
    enter_raw_with_motion();

    g_nevt = 0;
    g_out_len = 0;
    int feeds_before = g_wdt_feeds;
    uint32_t uptime_before = app.uptime_ms;
    send_msg(ARLO_MSG_ESTOP, NULL, 0);
    step(); /* clock does not advance: link drain only */

    /* Exactly the ACK came back, and it was the FIRST emitted frame:
     * the act (safe write) follows the ACK, never precedes it. */
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);
    TEST_ASSERT_EQUAL_CHAR_MESSAGE('T', g_evt[0].kind, "first event is not an emitted frame");
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MSG_ACK, g_evt[0].value,
                                  "ESTOP ACK is not the first emitted frame");

    /* The safe physical outputs landed in this same step... */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('L', (int)g_nevt),
                                  "left PWM not centered on the ESTOP step");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('R', (int)g_nevt),
                                  "right PWM not centered on the ESTOP step");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('K', (int)g_nevt),
                                  "relay not off on the ESTOP step");
    TEST_ASSERT_TRUE_MESSAGE(idx_last_evt_before('K', (int)g_nevt) > 0,
                             "no relay write after the ESTOP ACK");

    /* ...with no control tick: the safe write is the sink's, not the
     * tick's, and the watchdog feed cadence is untouched. */
    TEST_ASSERT_EQUAL_UINT(uptime_before, app.uptime_ms);
    TEST_ASSERT_EQUAL_INT(feeds_before, g_wdt_feeds);

    /* The latch took: FSM IDLE + estop_latched (re-entry blocked). */
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);
    TEST_ASSERT_EQUAL_UINT(1U, app.modectl.estop_latched);
}

/* Sustained incoming traffic around the ESTOP in one drain: the safe
 * writes must still land between the ACK and the frames handled after
 * the ESTOP — the drop is not deferred past the busy drain to the next
 * tick — and the reply order (PONGs, ACK, PONGs) is unchanged. */
static void test_estop_safe_outputs_hold_under_busy_inbound_queue(void) {
    arlo_ping_fields_t ping = {9U};
    uint8_t body[16];
    size_t n = 0;

    send_hello();
    step();
    enter_raw_with_motion();

    g_nevt = 0;
    g_out_len = 0;
    for (int i = 0; i < 5; i++) { /* traffic before the ESTOP */
        n = 0;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ping_encode(&ping, body, sizeof body, &n));
        send_msg(ARLO_MSG_PING, body, n);
    }
    send_msg(ARLO_MSG_ESTOP, NULL, 0);
    for (int i = 0; i < 5; i++) { /* traffic keeps coming after it */
        n = 0;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ping_encode(&ping, body, sizeof body, &n));
        send_msg(ARLO_MSG_PING, body, n);
    }
    step(); /* clock frozen: drain only, no tick */

    /* Documented ACK ordering preserved: five PONGs, the ESTOP ACK, five
     * PONGs — one reply per frame, in arrival order. */
    TEST_ASSERT_EQUAL_UINT(11U, g_nreplies);
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL_UINT(ARLO_MSG_PONG, g_replies[i].id);
        TEST_ASSERT_EQUAL_UINT(ARLO_MSG_PONG, g_replies[6 + i].id);
    }
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[5].id);

    /* The safe writes sit after the ACK and before the last post-ESTOP
     * PONG: the ports went safe inside the drain, not after it. */
    int acki = idx_first_evt('T', ARLO_MSG_ACK);
    int lastpong = idx_last_evt('T', ARLO_MSG_PONG);
    int li = idx_last_evt_before('L', (int)g_nevt);
    TEST_ASSERT_TRUE_MESSAGE(acki >= 0, "no ACK frame on the event timeline");
    TEST_ASSERT_TRUE_MESSAGE(li > acki, "safe PWM write not after the ESTOP ACK");
    TEST_ASSERT_EQUAL_INT(0, g_evt[li].value);
    TEST_ASSERT_EQUAL_INT(0, last_evt_before('R', (int)g_nevt));
    TEST_ASSERT_EQUAL_INT(0, last_evt_before('K', (int)g_nevt));
    TEST_ASSERT_TRUE_MESSAGE(idx_last_evt_before('K', (int)g_nevt) < lastpong,
                             "safe relay write deferred past the busy drain");
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);
}

/* Runtime fault (loop_overrun: 5 consecutive missed ticks, safety-v0 §4):
 * the latching tick itself must end with safe physical outputs, not stale
 * motion that persists until the NEXT tick. */
static void test_runtime_fault_latching_tick_writes_safe_outputs(void) {
    send_hello();
    step();
    enter_raw_with_motion();

    /* Starve the loop: 25 ms tick gaps build the missed-tick streak; the
     * fault latches on the 5th consecutive missed tick. */
    for (int i = 0; i < 4; i++) {
        g_now += 25U;
        step();
    }
    /* Still driving: no fault latched yet, the RAW pair is live. */
    TEST_ASSERT_EQUAL_UINT(0U, app.safety.latched_mask);
    TEST_ASSERT_EQUAL_INT(1, g_relay);
    TEST_ASSERT_EQUAL_INT(120, g_pwm_l);

    g_nevt = 0;
    g_out_len = 0;
    int feeds_before = g_wdt_feeds;
    g_now += 25U;
    step(); /* the latching tick */

    TEST_ASSERT_NOT_EQUAL_MESSAGE(0U,
                                  app.safety.latched_mask & ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN),
                                  "loop_overrun did not latch");
    TEST_ASSERT_EQUAL_UINT(1U, app.modectl.fw_fault);
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);
    /* The latching tick's final port state is safe (the mirror ran
     * before the tick's write-out, so zeros were written this tick). */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('L', (int)g_nevt),
                                  "left PWM still off-center on the latching tick");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('R', (int)g_nevt),
                                  "right PWM still off-center on the latching tick");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('K', (int)g_nevt),
                                  "relay still on after the latching tick");
    /* The event-driven FAULT push went out in the same tick, and the
     * watchdog feed is exactly the one feed this tick owes. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, count_reply(ARLO_MSG_FAULT),
                                  "no FAULT push on the latch tick");
    TEST_ASSERT_EQUAL_INT(feeds_before + 1, g_wdt_feeds);
}

/* Same latch with a busy inbound queue drained ahead of the tick in the
 * latching step: every PONG comes back in order (liveness/ACK ordering
 * unchanged) and the tick still ends with the ports safe. */
static void test_runtime_fault_safe_outputs_with_busy_inbound_queue(void) {
    arlo_ping_fields_t ping = {11U};
    uint8_t body[16];
    size_t n = 0;

    send_hello();
    step();
    enter_raw_with_motion();
    for (int i = 0; i < 4; i++) {
        g_now += 25U;
        step();
    }
    TEST_ASSERT_EQUAL_UINT(0U, app.safety.latched_mask);

    g_nevt = 0;
    g_out_len = 0;
    for (int i = 0; i < 20; i++) { /* sustained traffic into the latch step */
        n = 0;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ping_encode(&ping, body, sizeof body, &n));
        send_msg(ARLO_MSG_PING, body, n);
    }
    g_now += 25U;
    step(); /* the drain runs first, then the latching tick */

    TEST_ASSERT_NOT_EQUAL(0U, app.safety.latched_mask & ARLO_FAULT_BIT(ARLO_FAULT_LOOP_OVERRUN));
    /* All 20 PONGs came back (the busy drain was not cut short), then the
     * tick's FAULT push. */
    TEST_ASSERT_EQUAL_INT(20, count_reply(ARLO_MSG_PONG));
    TEST_ASSERT_EQUAL_INT(1, count_reply(ARLO_MSG_FAULT));
    /* The last motor writes of the step are the safe set. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('L', (int)g_nevt),
                                  "left PWM still off-center on the latching tick");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('R', (int)g_nevt),
                                  "right PWM still off-center on the latching tick");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, last_evt_before('K', (int)g_nevt),
                                  "relay still on after the latching tick");
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);
}

/* ---- bounded link drain under sustained input (arlobot-4jd6.10) ---------
 * The drain loop in arlo_app_step() must not starve the control tick:
 * the modectl RAW (200 ms) / CMD_VEL (2 s) watchdogs, the safety §4
 * loop-health feed and the WDT feed all run inside arlo_app_control_tick,
 * so a drain that never yields lets sustained input push those deadlines
 * out without bound. The fakes model a bounded producer that keeps input
 * available: a staged burst delivered in small chunks, each read burning
 * wall-clock time. */

/* A RAW run under a sustained PING burst (each PING refreshes the RAW
 * watchdog and echoes back, so protocol traffic itself stays live): the
 * full drain costs ~380 ms of link time — longer than the 200 ms RAW
 * watchdog and 19 control periods. Pre-fix (unbounded drain) ONE step
 * consumed the whole burst: zero ticks during ~380 ms of wall clock, one
 * WDT feed for the whole burst, and a control-tick gap of ~380 ms (the
 * loop-health detector sees a >20 ms tick delta, safety-v0 §4). Post-fix
 * the drain yields when the tick deadline arrives, so every tick lands
 * within one period plus a single bounded read, and every frame is still
 * answered exactly once in arrival order. */
static void test_sustained_input_holds_control_deadline(void) {
    const int N_PINGS = 60;
    arlo_ping_fields_t ping;
    uint8_t body[16];
    size_t n = 0;

    send_hello();
    step();
    enter_raw_with_motion();

    g_read_chunk_bytes = 16U; /* ~1.6 PING frames per read */
    g_read_cost_ms = 10U;     /* each read costs 10 ms of wall clock */
    g_out_len = 0U;
    g_nevt = 0U;
    for (int i = 0; i < N_PINGS; i++) {
        ping.t_ms = (uint32_t)i; /* arrival-order witness for the PONG */
        n = 0;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ping_encode(&ping, body, sizeof body, &n));
        send_msg(ARLO_MSG_PING, body, n);
    }

    uint32_t last_tick = g_now; /* time of the most recent control tick */
    uint32_t max_gap = 0U;
    int pongs = 0;
    int steps = 0;
    while (g_in_pos < g_in_len) {
        g_out_len = 0U; /* keep only this step's replies */
        int feeds0 = g_wdt_feeds;
        step();
        TEST_ASSERT_TRUE_MESSAGE(++steps < 500, "drain made no progress");
        /* Every PONG echoes the next staged PING: exactly-once dispatch,
         * in arrival order, across the (possibly split) drains. */
        for (size_t i = 0; i < g_nreplies; i++) {
            if (g_replies[i].id == ARLO_MSG_PONG) {
                arlo_pong_fields_t pong;
                TEST_ASSERT_EQUAL_INT(
                    ARLO_OK, arlo_pong_decode(g_replies[i].body, g_replies[i].blen, &pong));
                TEST_ASSERT_EQUAL_UINT((uint32_t)pongs, pong.t_ms);
                pongs++;
            }
        }
        if (g_wdt_feeds > feeds0) { /* a control tick ran this step */
            uint32_t gap = g_now - last_tick;
            if (gap > max_gap) {
                max_gap = gap;
            }
            last_tick = g_now;
        }
    }

    TEST_ASSERT_EQUAL_INT(N_PINGS, pongs); /* all traffic answered, in order */
    /* The documented control deadline held: one 20 ms period plus at most
     * one bounded read (10 ms), with margin — far inside the 200 ms RAW
     * watchdog the starved loop was measured to overshoot ~19x. */
    TEST_ASSERT_TRUE_MESSAGE(max_gap <= 40U, "control tick starved under sustained input");
    /* The run stayed live: the RAW watchdog kept refreshing, nothing
     * latched, and the RAW motion is still applied to the ports. */
    TEST_ASSERT_EQUAL_UINT(0U, app.safety.latched_mask);
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_RAW, app.modectl.mode);
    TEST_ASSERT_EQUAL_INT(1, g_relay);
    TEST_ASSERT_EQUAL_INT(120, g_pwm_l);
}

/* The hard per-step read cap: with the clock frozen the tick-deadline
 * break can never fire, so only the fixed max-reads bound can cut the
 * drain. One step must not consume a burst larger than the cap; the
 * remainder stays dispatchable on the next passes, in order. */
static void test_drain_read_cap_bounds_one_step(void) {
    const int N_PINGS = 60; /* ~600 B: ~38 reads of 16 B, above the cap */
    arlo_ping_fields_t ping = {5U};
    uint8_t body[16];
    size_t n = 0;

    send_hello();
    step();

    g_read_chunk_bytes = 16U;
    for (int i = 0; i < N_PINGS; i++) {
        n = 0;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ping_encode(&ping, body, sizeof body, &n));
        send_msg(ARLO_MSG_PING, body, n);
    }
    g_out_len = 0U;
    step(); /* clock frozen: only the read cap can bound this drain */

    int total = count_reply(ARLO_MSG_PONG);
    TEST_ASSERT_TRUE_MESSAGE(total > 0, "first step drained nothing");
    TEST_ASSERT_TRUE_MESSAGE(total < N_PINGS, "one step drained the whole burst (no read cap)");

    int steps = 1;
    while (g_in_pos < g_in_len) {
        g_out_len = 0U;
        step();
        TEST_ASSERT_TRUE_MESSAGE(++steps < 500, "drain made no progress");
        total += count_reply(ARLO_MSG_PONG);
    }
    TEST_ASSERT_EQUAL_INT(N_PINGS, total); /* nothing dropped across the split */
}

/* Physical-reset boot contract (PSoC adapter): the RESET act is a real
 * chip reset (fault_wdt_reboot → CySoftwareReset), so the rebooted
 * firmware runs the natural boot with code 0 — the §5 RESET-only latch
 * clear. A fault latched before the reset is gone (no IDLE-block), the
 * outputs stay safe across the reboot, and a newcomer must HELLO again
 * before anything moves. */
static void test_clean_reboot_clears_latch_and_forces_rehello(void) {
    arlo_reset_fields_t rst = {ARLO_RESET_MAGIC};
    arlo_set_mode_fields_t mode = {ARLO_MODE_RAW};
    arlo_raw_motor_fields_t raw = {100, 100};
    arlo_nack_fields_t nack;
    uint8_t body[ARLO_RESET_BODY_BYTES];
    size_t n = 0;

    send_hello();
    step();
    enter_raw_with_motion();
    /* Drop the accumulated PONG/telemetry capture (the reply buffer is
     * cumulative until zeroed — see the runtime-fault tests) so the
     * latch/reset replies stay inside MAX_REPLIES. */
    g_out_len = 0;
    /* Latch a runtime fault (loop_overrun, 5 consecutive missed ticks)
     * so the clear is observable: the app is now IDLE-blocked with the
     * fault mirrored into modectl. */
    for (int i = 0; i < 5; i++) {
        g_now += 25U;
        step();
    }
    TEST_ASSERT_NOT_EQUAL(0U, app.safety.latched_mask);
    TEST_ASSERT_EQUAL_UINT(1U, app.modectl.fw_fault);

    /* RESET commits: ACK out, clean reboot code for the adapter to act
     * on with the physical reset. */
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_reset_encode(&rst, body, sizeof body, &n));
    send_msg(ARLO_MSG_RESET, body, n);
    TEST_ASSERT_EQUAL_INT(1, step());
    uint16_t code = 0xFFFFU;
    TEST_ASSERT_EQUAL_INT(1, arlo_app_take_reboot(&app, &code));
    TEST_ASSERT_EQUAL_UINT(0U, code);

    /* Model the natural boot after the physical reset: the same
     * boot_core(0) the boot table runs. A clean boot pushes no FAULT
     * frame, clears the latch, and lands IDLE with the mirror off. */
    g_out_len = 0;
    arlo_app_boot(&app, 0U);
    parse_replies();
    TEST_ASSERT_EQUAL_INT(0, count_reply(ARLO_MSG_FAULT));
    TEST_ASSERT_EQUAL_UINT(0U, app.safety.latched_mask);
    TEST_ASSERT_EQUAL_UINT(0U, app.modectl.fw_fault);
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);

    /* Output safety across the reboot: pre-HELLO commands cannot move
     * the motors — RAW is NACKed NOT_READY and no motor-port write
     * happens; the safe state the latching tick wrote holds. */
    g_nevt = 0;
    g_out_len = 0;
    n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_raw_motor_encode(&raw, body, sizeof body, &n));
    send_msg(ARLO_MSG_RAW_MOTOR, body, n);
    step();
    int nacked = 0;
    for (size_t i = 0; i < g_nreplies; i++) {
        if (g_replies[i].id == ARLO_MSG_NACK &&
            arlo_nack_decode(g_replies[i].body, g_replies[i].blen, &nack) == ARLO_OK &&
            nack.err_code == ARLO_NACK_NOT_READY) {
            nacked = 1;
        }
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, nacked, "pre-HELLO RAW after reboot was not NACKed NOT_READY");
    for (size_t i = 0; i < g_nevt; i++) {
        TEST_ASSERT_MESSAGE(g_evt[i].kind != 'L' && g_evt[i].kind != 'R' && g_evt[i].kind != 'K',
                            "motor port written pre-HELLO after the reboot");
    }
    TEST_ASSERT_EQUAL_INT(0, g_relay);
    TEST_ASSERT_EQUAL_INT(0, g_pwm_l);
    TEST_ASSERT_EQUAL_INT(0, g_pwm_r);

    /* Re-HELLO: the session starts over, and once HELLO is done the
     * IDLE-block is gone — mode entry is accepted again (this is what
     * distinguishes the clean reboot from a fault boot). */
    send_hello();
    step();
    TEST_ASSERT_EQUAL_INT(ARLO_SESSION_READY, app.session.state);
    n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_set_mode_encode(&mode, body, sizeof body, &n));
    send_msg(ARLO_MSG_SET_MODE, body, n);
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_RAW, app.modectl.mode);
}

/* With no link to report on, a fault boot latches silently (the report
 * belongs to the boot, but there is no wire): the S6 marker pattern. */
static void test_boot_fault_without_link_is_silent(void) {
    arlo_app_link_down(&app);
    g_out_len = 0;
    arlo_app_boot(&app, ARLO_FAULT_WDT_RESET);
    parse_replies();
    TEST_ASSERT_EQUAL_UINT(0U, g_out_len);
    TEST_ASSERT_NOT_EQUAL(0U, app.safety.latched_mask);
    TEST_ASSERT_EQUAL_UINT(1U, app.modectl.fw_fault);
}

/* A failed link write sets the sticky tx_error the adapter consumes once;
 * the session keeps flowing after the shell drops the client. */
static void test_tx_error_is_sticky_and_consumed(void) {
    send_hello();
    step();
    g_link_fail = 1;
    arlo_app_push_fault(&app);
    TEST_ASSERT_EQUAL_INT(1, arlo_app_take_tx_error(&app));
    TEST_ASSERT_EQUAL_INT(0, arlo_app_take_tx_error(&app));
}

/* A DROPPED (backpressure) write loses the frame and counts a drop but
 * never latches tx_error: the session stays READY and later writes flow
 * (protocol §1 drop-oldest policy, arlobot-y531.2). */
static void test_tx_drop_counts_and_keeps_session(void) {
    send_hello();
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_SESSION_READY, app.session.state);
    g_link_drop = 1;
    arlo_app_push_fault(&app); /* refused: frame lost, link alive */
    TEST_ASSERT_EQUAL_INT(0, arlo_app_take_tx_error(&app));
    TEST_ASSERT_EQUAL_UINT32(1U, arlo_app_tx_drop_count(&app));
    g_link_drop = 0;
    size_t before = g_out_len;
    arlo_app_push_fault(&app); /* same path writes through once drained */
    TEST_ASSERT_TRUE(g_out_len > before);
    TEST_ASSERT_EQUAL_INT(0, arlo_app_take_tx_error(&app));
    TEST_ASSERT_EQUAL_UINT32(1U, arlo_app_tx_drop_count(&app));
    TEST_ASSERT_EQUAL_UINT(ARLO_SESSION_READY, app.session.state);
}

/* The poll timeout stays inside [1, 100] ms: tight ahead of the next tick,
 * clamped when the loop fell far behind (the tick rule re-primes on the
 * next step, but poll must never sleep past the ceiling). */
static void test_timeout_clamp(void) {
    TEST_ASSERT_TRUE(arlo_app_timeout_ms(&app) >= 1U);
    TEST_ASSERT_TRUE(arlo_app_timeout_ms(&app) <= ARLO_APP_POLL_MAX_MS);
    g_now += 100000U;
    TEST_ASSERT_EQUAL_UINT(1U, arlo_app_timeout_ms(&app));
}

/* ---- persisted/live config application (protocol §7, arlobot-thlj.5) ---- */

/* Advance exactly one 20 ms control tick with the given encoder step and
 * return the v/w of the emitted ODOM frame (telem.odom_hz must already be
 * non-zero and the session READY). */
static void tick_with_counts(int32_t dl, int32_t dr, float *v, float *w) {
    arlo_odom_fields_t f;
    g_enc_l += dl;
    g_enc_r += dr;
    g_out_len = 0;
    g_now += 20U;
    step();
    for (size_t i = 0; i < g_nreplies; i++) {
        if (g_replies[i].id == ARLO_MSG_ODOM) {
            TEST_ASSERT_EQUAL_INT(ARLO_OK,
                                  arlo_odom_decode(g_replies[i].body, g_replies[i].blen, &f));
            *v = f.v;
            *w = f.w;
            return;
        }
    }
    TEST_FAIL_MESSAGE("no ODOM frame emitted");
}

/* Boot with a persisted blob: the saved pid.* and lim.* values reach the
 * live PID (the repro: live params must match CFG_GET after a reboot),
 * while keys the operator never changed keep the adapter seeds — the
 * blob's ROM-default entries for them are not operator intent (the sim
 * plant's seeds deliberately differ from the protocol defaults). */
static void test_boot_applies_persisted_pid_and_limits(void) {
    send_hello();
    step();
    g_out_len = 0;
    send_cfg_set(ARLO_CFG_PID_KP_L, 5.5f);
    send_cfg_set(ARLO_CFG_PID_KI_L, 6.5f);
    send_cfg_set(ARLO_CFG_PID_KD_L, 0.25f);
    send_cfg_set(ARLO_CFG_PID_KP_R, 5.0f);
    send_cfg_set(ARLO_CFG_PID_KI_R, 6.0f);
    send_cfg_set(ARLO_CFG_PID_KD_R, 0.3f);
    send_cfg_set(ARLO_CFG_LIM_V_MAX, 1.5f);
    send_cfg_set(ARLO_CFG_LIM_ACCEL, 2.0f);
    send_cfg_save(ARLO_CFG_SAVE_MAGIC);
    step();
    TEST_ASSERT_EQUAL_UINT(9U, g_nreplies); /* 8 CFG_SET ACKs + CFG_SAVE ACK */

    arlo_app_boot(&app, 0U); /* simulated reboot over the same medium */
    send_hello();
    step();
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 5.5f, app.pid.params.kp_l);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 6.5f, app.pid.params.ki_l);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.25f, app.pid.params.kd_l);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 5.0f, app.pid.params.kp_r);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 6.0f, app.pid.params.ki_r);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.3f, app.pid.params.kd_r);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 1.5f, app.pid.limits.v_max);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 2.0f, app.pid.limits.accel);
    /* lim.w_max / lim.accel_w were never set: the seed (2.0 / 4.0) wins
     * over the blob's ROM defaults (3.0 / 3.0). */
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 2.0f, app.pid.limits.w_max);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 4.0f, app.pid.limits.accel_w);
    /* kin.* were never set either: the sim kinematic seed survives. */
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.035f, app.odom_params.r);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.16f, app.odom_params.L);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 1000.0f, app.odom_params.cpr);

    /* The live PID matches what CFG_GET reports (the repro check). */
    g_out_len = 0;
    send_cfg_get(ARLO_CFG_PID_KP_L);
    step();
    TEST_ASSERT_EQUAL_UINT(2U, g_nreplies); /* CFG_SNAPSHOT + ACK */
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_CFG_SNAPSHOT, g_replies[0].id);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, last_cfg_snapshot_value(), app.pid.params.kp_l);
}

/* A persisted kin.* change survives the reboot: the changed values reach
 * app.odom_params and the session integrator; the untouched track_width
 * keeps the adapter seed. */
static void test_boot_applies_persisted_kin(void) {
    send_hello();
    step();
    g_out_len = 0;
    send_cfg_set(ARLO_CFG_KIN_CPR, 4000.0f);
    send_cfg_set(ARLO_CFG_KIN_WHEEL_RADIUS, 0.05f);
    send_cfg_save(ARLO_CFG_SAVE_MAGIC);
    step();
    TEST_ASSERT_EQUAL_UINT(3U, g_nreplies);

    arlo_app_boot(&app, 0U);
    send_hello();
    step();
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 4000.0f, app.odom_params.cpr);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.05f, app.odom_params.r);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.16f, app.odom_params.L); /* seed: never set */
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 4000.0f, app.session.odom.params.cpr);

    g_out_len = 0;
    send_cfg_get(ARLO_CFG_KIN_CPR);
    step();
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 4000.0f, last_cfg_snapshot_value());
}

/* CFG_SET of each kin key applies live: the ODOM telemetry v/w move with
 * the new kinematics on the very next tick (seed {r=0.035, L=0.16,
 * cpr=1000}; 20 counts per 20 ms tick = 1000 cps per wheel). */
static void test_cfg_set_kin_live_applies_to_odometry(void) {
    float v;
    float w;
    send_hello();
    step();
    send_cfg_set(ARLO_CFG_TELEM_ODOM_HZ, 100.0f);
    step();

    tick_with_counts(20, 20, &v, &w);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.2199f, v); /* 0.035 * 2π * 1000/1000 */
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.0f, w);

    /* kin.cpr: doubling cpr halves v on the next tick. */
    g_out_len = 0;
    send_cfg_set(ARLO_CFG_KIN_CPR, 2000.0f);
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 2000.0f, app.odom_params.cpr);
    tick_with_counts(20, 20, &v, &w);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.10996f, v);

    /* kin.wheel_radius: doubling r doubles v again. */
    g_out_len = 0;
    send_cfg_set(ARLO_CFG_KIN_WHEEL_RADIUS, 0.07f);
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);
    tick_with_counts(20, 20, &v, &w);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.2199f, v);

    /* kin.track_width: left wheel only (40 counts) → w = -r*ω/L;
     * doubling L halves |w|. */
    g_out_len = 0;
    send_cfg_set(ARLO_CFG_KIN_TRACK_WIDTH, 0.32f);
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);
    tick_with_counts(40, 0, &v, &w);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, -1.3744f, w); /* 0.07 * 2π / 0.32 */
    g_out_len = 0;
    send_cfg_set(ARLO_CFG_KIN_TRACK_WIDTH, 0.16f);
    step();
    tick_with_counts(40, 0, &v, &w);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, -2.7489f, w);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.16f, app.session.odom.params.L);
}

/* CFG_CLEAR applies the documented default set live on both consumers
 * (explicit operator intent — the ROM kin defaults overwrite the
 * adapter seeds here, unlike at boot); CFG_LOAD reloads the persisted
 * blob and re-applies it. */
static void test_cfg_clear_and_load_restore_live_values(void) {
    send_hello();
    step();
    g_out_len = 0;
    send_cfg_set(ARLO_CFG_KIN_CPR, 4000.0f);
    send_cfg_set(ARLO_CFG_PID_KP_L, 5.5f);
    send_cfg_save(ARLO_CFG_SAVE_MAGIC);
    step();
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 4000.0f, app.odom_params.cpr);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 5.5f, app.pid.params.kp_l);

    g_out_len = 0;
    send_cfg_clear(ARLO_CFG_CLEAR_MAGIC);
    step();
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 2000.0f, app.odom_params.cpr); /* ROM default */
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.0775f, app.odom_params.r);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 2000.0f, app.session.odom.params.cpr);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 2.95f, app.pid.params.kp_l); /* ROM default */

    g_out_len = 0;
    send_cfg_load(ARLO_CFG_LOAD_MAGIC);
    step();
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ACK, g_replies[0].id);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 4000.0f, app.odom_params.cpr); /* persisted value back */
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 5.5f, app.pid.params.kp_l);

    g_out_len = 0;
    send_cfg_get(ARLO_CFG_KIN_CPR);
    step();
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 4000.0f, last_cfg_snapshot_value());
}

/* Out-of-bounds / non-finite kin values are rejected at the store
 * (ROM bounds, atomic reject): the live odometry keeps the adapter
 * seeds and CFG_GET still reports the ROM default. */
static void test_cfg_set_kin_out_of_bounds_rejected(void) {
    arlo_nack_fields_t nack;
    send_hello();
    step();
    g_out_len = 0;
    send_cfg_set(ARLO_CFG_KIN_CPR, 50.0f);         /* below min 100 */
    send_cfg_set(ARLO_CFG_KIN_WHEEL_RADIUS, 0.0f); /* below min 0.01 */
    send_cfg_set(ARLO_CFG_KIN_TRACK_WIDTH, NAN);   /* NaN fails the range test */
    step();
    TEST_ASSERT_EQUAL_UINT(3U, g_nreplies);
    for (size_t i = 0; i < 3U; i++) {
        TEST_ASSERT_EQUAL_UINT(ARLO_MSG_NACK, g_replies[i].id);
        TEST_ASSERT_EQUAL_INT(ARLO_OK,
                              arlo_nack_decode(g_replies[i].body, g_replies[i].blen, &nack));
        TEST_ASSERT_EQUAL_UINT(ARLO_NACK_BAD_PAYLOAD, nack.err_code);
    }
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.035f, app.odom_params.r);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.16f, app.odom_params.L);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 1000.0f, app.odom_params.cpr);
    g_out_len = 0;
    send_cfg_get(ARLO_CFG_KIN_CPR);
    step();
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 2000.0f, last_cfg_snapshot_value());
}

/* ---- ENC_CLEAR / ODOM_CLEAR dispatch (arlobot-thlj.6) --------------------
 * The clear effects live in the dispatcher and run only after the §5.2 mode
 * gate ACCEPTS the command: an accepted ENC_CLEAR atomically resets the
 * physical port counts, the loop's baselines, and the odometer's dN
 * counters while preserving the pose (no fake step on the next tick); an
 * accepted ODOM_CLEAR zeroes the pose and keeps every counter; a clear
 * sent in IDLE is NACK'd WRONG_MODE and leaves every observable
 * untouched. */

/* Every clear-relevant observable, for the "rejected command changed
 * nothing" assertions. */
typedef struct {
    int32_t enc_l; /* physical port counts */
    int32_t enc_r;
    int32_t mirror_l; /* app last-read mirror */
    int32_t mirror_r;
    int32_t prev_l; /* wrap-safe delta baselines */
    int32_t prev_r;
    int32_t virt_l; /* virtual counts fed to the odometer */
    int32_t virt_r;
    float acc_l; /* fractional count accumulators */
    float acc_r;
    int32_t odom_l; /* odometer dN baselines */
    int32_t odom_r;
    float x;
    float y;
    float theta;
    float v;
    float w;
    int enc_clears; /* encoder_clear port calls */
} clear_state_t;

static clear_state_t snapshot_clear_state(void) {
    clear_state_t s;
    s.enc_l = encoder_get_counts(ENCODER_LEFT);
    s.enc_r = encoder_get_counts(ENCODER_RIGHT);
    s.mirror_l = app.enc_l;
    s.mirror_r = app.enc_r;
    s.prev_l = app.prev_enc_l;
    s.prev_r = app.prev_enc_r;
    s.virt_l = app.virt_enc_l;
    s.virt_r = app.virt_enc_r;
    s.acc_l = app.odom_acc_l;
    s.acc_r = app.odom_acc_r;
    s.odom_l = app.session.odom.enc_l;
    s.odom_r = app.session.odom.enc_r;
    s.x = app.session.odom.x;
    s.y = app.session.odom.y;
    s.theta = app.session.odom.theta;
    s.v = app.session.odom.v;
    s.w = app.session.odom.w;
    s.enc_clears = g_enc_clears;
    return s;
}

static void assert_clear_state_equal(const clear_state_t *a, const char *msg) {
    clear_state_t b = snapshot_clear_state();
    TEST_ASSERT_EQUAL_INT32_MESSAGE(a->enc_l, b.enc_l, msg);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(a->enc_r, b.enc_r, msg);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(a->mirror_l, b.mirror_l, msg);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(a->mirror_r, b.mirror_r, msg);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(a->prev_l, b.prev_l, msg);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(a->prev_r, b.prev_r, msg);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(a->virt_l, b.virt_l, msg);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(a->virt_r, b.virt_r, msg);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(a->acc_l, b.acc_l, msg);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(a->acc_r, b.acc_r, msg);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(a->odom_l, b.odom_l, msg);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(a->odom_r, b.odom_r, msg);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(a->x, b.x, msg);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(a->y, b.y, msg);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(a->theta, b.theta, msg);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(a->v, b.v, msg);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(a->w, b.w, msg);
    TEST_ASSERT_EQUAL_INT_MESSAGE(a->enc_clears, b.enc_clears, msg);
}

/* HELLO + PID mode + ODOM telemetry on: the §5.2 gate accepts the clears
 * and ticks report v/w. Returns nothing; fails on any bad reply. */
static void enter_pid_with_odom(void) {
    arlo_set_mode_fields_t mode = {ARLO_MODE_PID};
    uint8_t body[ARLO_SET_MODE_BODY_BYTES];
    size_t n = 0;
    send_hello();
    step();
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_set_mode_encode(&mode, body, sizeof body, &n));
    send_msg(ARLO_MSG_SET_MODE, body, n);
    send_cfg_set(ARLO_CFG_TELEM_ODOM_HZ, 100.0f);
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_PID, app.modectl.mode);
    g_out_len = 0;
}

/* Accepted ENC_CLEAR at nonzero counts: physical counts, the loop's
 * mirror/baselines, the virtual counts + fractions, and the odometer's dN
 * baselines all zero together, the pose is preserved, and the next tick
 * integrates a normal step (identical to the pre-clear step size) instead
 * of a fake jump from the stale baseline. */
static void test_enc_clear_accepted_resets_baselines_keeps_pose(void) {
    float v, w;
    enter_pid_with_odom();

    /* Drive ten +20-count ticks: nonzero physical counts, virtual counts,
     * dN baselines, and a forward pose. */
    float x_prev = app.session.odom.x;
    for (int i = 0; i < 10; i++) {
        x_prev = app.session.odom.x;
        tick_with_counts(20, 20, &v, &w);
    }
    TEST_ASSERT_EQUAL_INT32(200, g_enc_l);
    TEST_ASSERT_EQUAL_INT32(200, app.virt_enc_l);
    TEST_ASSERT_TRUE(app.session.odom.x > 0.0f);
    const float normal_dx = app.session.odom.x - x_prev; /* one clean tick */
    const float x_before = app.session.odom.x;
    const float y_before = app.session.odom.y;
    const float theta_before = app.session.odom.theta;

    g_out_len = 0;
    send_msg(ARLO_MSG_ENC_CLEAR, NULL, 0);
    step();
    TEST_ASSERT_EQUAL_UINT(1U, count_reply(ARLO_MSG_ACK));
    TEST_ASSERT_EQUAL_UINT(0U, count_reply(ARLO_MSG_NACK));

    /* One atomic reset: port counts, mirror, baselines, virtual counts,
     * fractions, and the odometer's dN baselines are all zero. */
    TEST_ASSERT_EQUAL_INT32(0, g_enc_l);
    TEST_ASSERT_EQUAL_INT32(0, g_enc_r);
    TEST_ASSERT_EQUAL_INT32(0, app.enc_l);
    TEST_ASSERT_EQUAL_INT32(0, app.enc_r);
    TEST_ASSERT_EQUAL_INT32(0, app.prev_enc_l);
    TEST_ASSERT_EQUAL_INT32(0, app.prev_enc_r);
    TEST_ASSERT_EQUAL_INT32(0, app.virt_enc_l);
    TEST_ASSERT_EQUAL_INT32(0, app.virt_enc_r);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, app.odom_acc_l);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, app.odom_acc_r);
    TEST_ASSERT_EQUAL_INT32(0, app.session.odom.enc_l);
    TEST_ASSERT_EQUAL_INT32(0, app.session.odom.enc_r);
    /* Pose preserved. */
    TEST_ASSERT_EQUAL_FLOAT(x_before, app.session.odom.x);
    TEST_ASSERT_EQUAL_FLOAT(y_before, app.session.odom.y);
    TEST_ASSERT_EQUAL_FLOAT(theta_before, app.session.odom.theta);

    /* The next tick restarts the baseline at zero: a +20-count tick
     * measures the same v as before the clear and advances x by exactly
     * the normal step (no artificial odometry jump). */
    tick_with_counts(20, 20, &v, &w);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.2199f, v); /* 0.035 * 2π * 1000/1000 */
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, normal_dx, app.session.odom.x - x_before);
}

/* Accepted ODOM_CLEAR at nonzero counts: pose (x, y, theta, v, w) zeroes,
 * every counter/baseline is untouched, and the next tick integrates
 * normally from the fresh origin. */
static void test_odom_clear_accepted_zeroes_pose_keeps_counters(void) {
    float v, w;
    enter_pid_with_odom();

    float x_prev = app.session.odom.x;
    for (int i = 0; i < 10; i++) {
        x_prev = app.session.odom.x;
        tick_with_counts(20, 20, &v, &w);
    }
    TEST_ASSERT_TRUE(app.session.odom.x > 0.0f);
    const float normal_dx = app.session.odom.x - x_prev;
    const clear_state_t before = snapshot_clear_state();

    g_out_len = 0;
    send_msg(ARLO_MSG_ODOM_CLEAR, NULL, 0);
    step();
    TEST_ASSERT_EQUAL_UINT(1U, count_reply(ARLO_MSG_ACK));
    TEST_ASSERT_EQUAL_UINT(0U, count_reply(ARLO_MSG_NACK));

    /* Pose zeroed... */
    TEST_ASSERT_EQUAL_FLOAT(0.0f, app.session.odom.x);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, app.session.odom.y);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, app.session.odom.theta);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, app.session.odom.v);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, app.session.odom.w);
    /* ...counters kept: everything except the pose is untouched. */
    TEST_ASSERT_EQUAL_INT32(before.enc_l, encoder_get_counts(ENCODER_LEFT));
    TEST_ASSERT_EQUAL_INT32(before.enc_r, encoder_get_counts(ENCODER_RIGHT));
    TEST_ASSERT_EQUAL_INT32(before.mirror_l, app.enc_l);
    TEST_ASSERT_EQUAL_INT32(before.mirror_r, app.enc_r);
    TEST_ASSERT_EQUAL_INT32(before.prev_l, app.prev_enc_l);
    TEST_ASSERT_EQUAL_INT32(before.prev_r, app.prev_enc_r);
    TEST_ASSERT_EQUAL_INT32(before.virt_l, app.virt_enc_l);
    TEST_ASSERT_EQUAL_INT32(before.virt_r, app.virt_enc_r);
    TEST_ASSERT_EQUAL_FLOAT(before.acc_l, app.odom_acc_l);
    TEST_ASSERT_EQUAL_FLOAT(before.acc_r, app.odom_acc_r);
    TEST_ASSERT_EQUAL_INT32(before.odom_l, app.session.odom.enc_l);
    TEST_ASSERT_EQUAL_INT32(before.odom_r, app.session.odom.enc_r);
    TEST_ASSERT_EQUAL_INT(before.enc_clears, g_enc_clears);

    /* Next tick: normal step from the new origin (the odometer keeps
     * integrating from the preserved counters, no jump). */
    tick_with_counts(20, 20, &v, &w);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.2199f, v);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, normal_dx, app.session.odom.x);
}

/* Both clears in IDLE (session READY): the §5.2 gate NACKs WRONG_MODE and
 * every observable — physical counts, virtual counts, baselines, pose,
 * counters — is unchanged, and the following tick is a normal one. */
static void test_clears_in_idle_rejected_leave_state_unchanged(void) {
    float v, w;
    arlo_nack_fields_t nack;

    send_hello();
    step();
    send_cfg_set(ARLO_CFG_TELEM_ODOM_HZ, 100.0f);
    step();
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_IDLE, app.modectl.mode);
    g_out_len = 0;

    for (int i = 0; i < 10; i++) {
        tick_with_counts(20, 20, &v, &w);
    }
    TEST_ASSERT_TRUE(app.session.odom.x > 0.0f);
    const clear_state_t before = snapshot_clear_state();

    g_out_len = 0;
    send_msg(ARLO_MSG_ENC_CLEAR, NULL, 0);
    step();
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_NACK, g_replies[0].id);
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_nack_decode(g_replies[0].body, g_replies[0].blen, &nack));
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ENC_CLEAR, nack.ref_id);
    TEST_ASSERT_EQUAL_UINT(ARLO_NACK_WRONG_MODE, nack.err_code);
    assert_clear_state_equal(&before, "ENC_CLEAR in IDLE must not change state");

    g_out_len = 0;
    send_msg(ARLO_MSG_ODOM_CLEAR, NULL, 0);
    step();
    TEST_ASSERT_EQUAL_UINT(1U, g_nreplies);
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_NACK, g_replies[0].id);
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_nack_decode(g_replies[0].body, g_replies[0].blen, &nack));
    TEST_ASSERT_EQUAL_UINT(ARLO_MSG_ODOM_CLEAR, nack.ref_id);
    TEST_ASSERT_EQUAL_UINT(ARLO_NACK_WRONG_MODE, nack.err_code);
    assert_clear_state_equal(&before, "ODOM_CLEAR in IDLE must not change state");

    /* The next tick is a normal one: the preserved baselines produce the
     * same step as before (no artificial jump from a half-applied clear). */
    tick_with_counts(20, 20, &v, &w);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.2199f, v);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.2199f * 0.02f, app.session.odom.x - before.x);
}

/* ---- calibration table in the control path (cal-capture §1, §6) --------- */

/* The harness kinematics (r = 0.035 m, cpr = 1000) give the PID's m/s ->
 * wheel-cps factor k = cpr/(2*pi*r) ~ 4547 cps per m/s (pid.c uses the
 * same expression and constant). */
#define TEST_K_CPS_PER_MPS (1000.0f / (6.283185307179586f * 0.035f))

/* Little-endian u16 store (the §6 array encoding). */
static void put_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)(v >> 8);
}

/* A valid §6 cal body (n = 2 per side: (1500 us, 0 cps) -> (pwm_hi,
 * cps_top)), CRC'd like the nvram suite builds one. The tops may differ
 * per side to exercise the per-side PID anti-windup bound. */
static void make_cal_body_cps(uint8_t *body, int pwm_hi, int cps_l_top, int cps_r_top) {
    arlo_cal_write_table_fields_t f;
    uint8_t arrays[128];
    size_t len = 0;
    size_t off = 0;
    unsigned i;
    memset(&f, 0, sizeof f);
    f.n_left = 2;
    f.n_right = 2;
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        f.pwm_l_us[i] = 1500;
        f.pwm_r_us[i] = 1500;
    }
    f.pwm_l_us[1] = (int16_t)pwm_hi;
    f.pwm_r_us[1] = (int16_t)pwm_hi;
    f.cps_l[1] = (int16_t)cps_l_top;
    f.cps_r[1] = (int16_t)cps_r_top;
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16_le(arrays + off, (uint16_t)f.pwm_l_us[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16_le(arrays + off, (uint16_t)f.cps_l[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16_le(arrays + off, (uint16_t)f.pwm_r_us[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16_le(arrays + off, (uint16_t)f.cps_r[i]);
        off += 2;
    }
    f.table_crc = arlo_crc16_ccitt_false(arrays, off);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_cal_write_table_encode(&f, body, 134, &len),
                                  "cal encode");
    TEST_ASSERT_EQUAL_INT_MESSAGE(134, (int)len, "cal body len");
}

/* The common case: both sides top out at the 8000 cps domain cap. */
static void make_cal_body(uint8_t *body, int pwm_hi) {
    make_cal_body_cps(body, pwm_hi, 8000, 8000);
}

static void send_cal_write(const uint8_t *body) {
    send_msg(ARLO_MSG_CAL_WRITE_TABLE, body, ARLO_CAL_WRITE_TABLE_BODY_BYTES);
}

static void send_cal_clear(void) {
    arlo_cal_clear_fields_t f = {ARLO_CAL_CLEAR_MAGIC};
    uint8_t body[ARLO_CAL_CLEAR_BODY_BYTES];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cal_clear_encode(&f, body, sizeof body, &n));
    send_msg(ARLO_MSG_CAL_CLEAR, body, n);
}

/* Enter PID mode and hold a straight-line command with the encoders at
 * zero (measured cps 0), so the kp-only loop outputs kp * setpoint every
 * tick. CMD_VEL is refreshed every tick so the 500 ms command timeout
 * never fires; >=26 ticks (520 ms) also clears the settle hold, so the
 * final tick's PWM is the steady-state PID output through the table. */
static void drive_pid_still(float v_mps, unsigned ticks) {
    arlo_set_mode_fields_t mode = {ARLO_MODE_PID};
    arlo_cmd_vel_fields_t cmd = {v_mps, 0.0f};
    uint8_t body[ARLO_CMD_VEL_BODY_BYTES];
    size_t n = 0;

    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_set_mode_encode(&mode, body, sizeof body, &n));
    send_msg(ARLO_MSG_SET_MODE, body, n);
    step();
    for (unsigned i = 0; i < ticks; i++) {
        n = 0;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cmd_vel_encode(&cmd, body, sizeof body, &n));
        send_msg(ARLO_MSG_CMD_VEL, body, n);
        g_now += 20U;
        g_out_len = 0; /* keep the reply capture window to one tick */
        step();
    }
    TEST_ASSERT_EQUAL_UINT(ARLO_MODE_PID, app.modectl.mode);
    TEST_ASSERT_EQUAL_INT(1, g_relay);
}

/* Acceptance (a): two different valid tables drive materially different
 * PWM for the same command — the control tick really consults the table
 * (before this wiring, arlo_caltab_pwm_for_cps had no production caller
 * and every table behaved like the identity fallback). */
static void test_caltab_table_changes_pid_pwm(void) {
    uint8_t body[ARLO_CAL_WRITE_TABLE_BODY_BYTES];

    send_hello();
    step();

    /* Table A: 0..8000 cps spans the full +-500 us range. The steady
     * output is kp * 0.3 * k = 2728 cps, the trim clamps to +1000, and
     * the lookup runs at setpoint + trim = 1364 + 1000 = 2364 cps ->
     * 1500 + 500*2364/8000 = 1648 (offset ~148). */
    make_cal_body(body, 2000);
    send_cal_write(body);
    step();
    drive_pid_still(0.3f, 40);
    const int pwm_a = g_pwm_l;
    TEST_ASSERT_TRUE_MESSAGE(pwm_a > 100, "table A drives a large offset");

    /* Table B: the same cps range spans only +-100 us -> ~30. */
    make_cal_body(body, 1600);
    send_cal_write(body);
    step();
    drive_pid_still(0.3f, 40);
    const int pwm_b = g_pwm_l;
    TEST_ASSERT_TRUE_MESSAGE(pwm_b > 0 && pwm_b < 100, "table B drives a small offset");
    /* Same command, 5x the slope: the difference is material. */
    TEST_ASSERT_TRUE_MESSAGE(pwm_a >= 3 * pwm_b, "tables differ materially");
}

/* Acceptance (b): mirror symmetry — the same magnitude commanded in the
 * opposite direction produces exactly the negated PWM (caltab stores
 * magnitude curves and mirrors on output: pwm(-m) = 3000 - pwm(+m)). */
static void test_caltab_mirror_symmetry(void) {
    uint8_t body[ARLO_CAL_WRITE_TABLE_BODY_BYTES];

    send_hello();
    step();
    make_cal_body(body, 1600);
    send_cal_write(body);
    step();

    drive_pid_still(0.3f, 40);
    const int fwd = g_pwm_l;
    /* Table B spans only 1500..1600 us, so any in-range command must land
     * inside +-100 us — this also catches a control path that ignores the
     * table and applies the raw cps output. */
    TEST_ASSERT_TRUE_MESSAGE(fwd > 0 && fwd < 100, "forward command inside table range");

    /* Reverse: the limiter ramps across zero to -0.3 m/s (30 ticks of
     * ramp + margin); the table lookup is exactly antisymmetric. */
    drive_pid_still(-0.3f, 60);
    TEST_ASSERT_EQUAL_INT_MESSAGE(-fwd, g_pwm_l, "mirror-symmetric lookup");
}

/* Acceptance (c): with no table committed the identity fallback drives
 * (pwm = 1500 + round(500·|cps|/4100), clamped — §6 amendment v0.10):
 * a missing calibration must never make the PID path dead, and the
 * fallback respects the actuator range. */
static void test_caltab_identity_fallback_drives(void) {
    send_hello();
    step();
    drive_pid_still(0.05f, 40);
    /* setpoint = 0.05 * k = 227 cps, out_cps = kp * 227 = 454 cps (inside
     * the trim band), so the lookup runs at setpoint + out = 682 cps ->
     * identity maps to round(682·500/4100) = +83 us. Within 1 to absorb
     * the float->int truncation path. */
    const int expect = (int)(3.0f * (0.05f * TEST_K_CPS_PER_MPS) * 500.0f / 4100.0f + 0.5f);
    const int diff = g_pwm_l - expect;
    TEST_ASSERT_TRUE_MESSAGE(g_pwm_l != 0, "identity fallback drives the motor");
    TEST_ASSERT_TRUE_MESSAGE(diff <= 1 && diff >= -1, "identity pwm = 1500 + 500·cps/4100");
    /* A command near v_max (0.46 m/s -> ~2092 cps setpoint) plus the
     * fully wound +1000 cps trim lands at f(3092) = +377 us: with the
     * table as feedforward the lookup input is the setpoint plus a
     * bounded trim, so the raw PID output (4183 cps, past the 4100
     * fallback full scale) no longer drives the lookup to the +500 us
     * band end — the trim band bounds how far off the setpoint point the
     * actuator can be pushed. */
    drive_pid_still(0.46f, 40);
    const int expect_hi = (int)((0.46f * TEST_K_CPS_PER_MPS + 1000.0f) * 500.0f / 4100.0f + 0.5f);
    const int diff_hi = g_pwm_l - expect_hi;
    TEST_ASSERT_TRUE_MESSAGE(diff_hi <= 1 && diff_hi >= -1, "identity maps setpoint + trim");
    TEST_ASSERT_TRUE_MESSAGE(g_pwm_l < 500, "bounded trim stays inside the identity band");
}

static void test_sample_reports_idle_and_pid_outputs(void) {
    arlo_sample_fields_t sample;

    send_hello();
    step();
    send_cfg_set(ARLO_CFG_TELEM_SAMPLE_HZ, 50.0f);
    step();

    g_out_len = 0;
    g_enc_l = 2;
    g_enc_r = -3;
    g_now += ARLO_APP_TICK_MS;
    step();
    TEST_ASSERT_EQUAL_INT(1, count_reply(ARLO_MSG_SAMPLE));
    for (size_t i = 0; i < g_nreplies; i++) {
        if (g_replies[i].id == ARLO_MSG_SAMPLE) {
            TEST_ASSERT_EQUAL_INT(
                ARLO_OK, arlo_sample_decode(g_replies[i].body, g_replies[i].blen, &sample));
            TEST_ASSERT_EQUAL_UINT32(app.uptime_ms, sample.t_ms);
            TEST_ASSERT_EQUAL_INT16(0, sample.pwm_l_us);
            TEST_ASSERT_EQUAL_INT16(0, sample.pwm_r_us);
            TEST_ASSERT_EQUAL_INT16(100, sample.cps_l);
            TEST_ASSERT_EQUAL_INT16(-150, sample.cps_r);
            TEST_ASSERT_EQUAL_INT16(0, sample.tgt_cps_l);
            TEST_ASSERT_EQUAL_INT16(0, sample.tgt_cps_r);
        }
    }

    drive_pid_still(0.05f, 40);
    TEST_ASSERT_EQUAL_INT(1, count_reply(ARLO_MSG_SAMPLE));
    for (size_t i = 0; i < g_nreplies; i++) {
        if (g_replies[i].id == ARLO_MSG_SAMPLE) {
            TEST_ASSERT_EQUAL_INT(
                ARLO_OK, arlo_sample_decode(g_replies[i].body, g_replies[i].blen, &sample));
            TEST_ASSERT_EQUAL_UINT32(app.uptime_ms, sample.t_ms);
            TEST_ASSERT_EQUAL_INT16(g_pwm_l, sample.pwm_l_us);
            TEST_ASSERT_EQUAL_INT16(g_pwm_r, sample.pwm_r_us);
            TEST_ASSERT_EQUAL_INT16(0, sample.cps_l);
            TEST_ASSERT_EQUAL_INT16(0, sample.cps_r);
            TEST_ASSERT_INT_WITHIN(1, 227, sample.tgt_cps_l);
            TEST_ASSERT_INT_WITHIN(1, 227, sample.tgt_cps_r);
        }
    }
}

/* Acceptance (d): CAL_WRITE_TABLE applies on the running boot, CAL_CLEAR
 * reverts to identity for the running boot, and a reboot reloads the
 * persisted table (CAL_CLEAR is RAM-only: the NVRAM image keeps it). */
static void test_caltab_write_clear_and_reboot_reload(void) {
    arlo_reset_fields_t rst = {ARLO_RESET_MAGIC};
    uint8_t body[ARLO_CAL_WRITE_TABLE_BODY_BYTES];
    uint8_t rbody[ARLO_RESET_BODY_BYTES];
    size_t n = 0;

    send_hello();
    step();

    /* No table yet: identity fallback (~83 us at 0.05 m/s). */
    drive_pid_still(0.05f, 40);
    const int identity = g_pwm_l;
    TEST_ASSERT_TRUE_MESSAGE(identity > 50, "identity fallback before any table");

    /* Commit table B: the next ticks use it immediately (no reboot). */
    make_cal_body(body, 1600);
    send_cal_write(body);
    step();
    drive_pid_still(0.05f, 40);
    TEST_ASSERT_TRUE_MESSAGE(g_pwm_l > 0 && g_pwm_l < 100, "written table applies immediately");

    /* CAL_CLEAR: identity returns for this boot. */
    send_cal_clear();
    step();
    drive_pid_still(0.05f, 40);
    TEST_ASSERT_EQUAL_INT(identity, g_pwm_l);

    /* Simulated reboot: the persisted table comes back (§10: CLEAR does
     * not erase NVRAM, only the RAM image). */
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_reset_encode(&rst, rbody, sizeof rbody, &n));
    send_msg(ARLO_MSG_RESET, rbody, n);
    TEST_ASSERT_EQUAL_INT(1, step());
    TEST_ASSERT_EQUAL_INT(1, arlo_app_take_reboot(&app, NULL));
    arlo_app_boot(&app, 0U);
    send_hello();
    step();
    drive_pid_still(0.05f, 40);
    TEST_ASSERT_TRUE_MESSAGE(g_pwm_l > 0 && g_pwm_l < 100, "persisted table reloads at boot");
}

/* With the table as feedforward the per-wheel PID anti-windup bound is
 * min(table top cps, ARLO_PID_TRIM_BAND_CPS) (pid.h contract): the PID
 * output is applied only as a trim clamped to the trim band, so winding
 * i_term beyond it could never be applied. A table top above the band
 * (4100/5200 > 1000) therefore clamps at the band, CAL_CLEAR (identity
 * fallback) keeps the band bound — no longer the 8000 domain cap — and a
 * table top *below* the band clamps tighter at the table top. */
static void test_caltab_top_bounds_pid_anti_windup(void) {
    uint8_t body[ARLO_CAL_WRITE_TABLE_BODY_BYTES];

    send_hello();
    step();
    /* The harness seeds a kp-only loop; give both wheels an integral so
     * the anti-windup clamp is exercised (CFG_SET applies live, §7). */
    send_cfg_set(ARLO_CFG_PID_KI_L, 2.0f);
    send_cfg_set(ARLO_CFG_PID_KI_R, 2.0f);
    step();

    /* Table with per-side tops, both above the trim band: left 4100,
     * right 5200 cps. */
    make_cal_body_cps(body, 2000, 4100, 5200);
    send_cal_write(body);
    step();

    /* Stuck encoders (measured 0) at full v_max (0.5 m/s harness limit):
     * the error stays ~2273 cps, so both integrals saturate at the trim
     * band (min(table top, 1000) = 1000 on each side) and the outputs
     * clamp there too. */
    drive_pid_still(0.5f, 150);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1000.0f, app.pid.left.i_term, "left i_term at the trim band");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1000.0f, app.pid.left.out_cps, "left out at the trim band");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1000.0f, app.pid.right.i_term, "right i_term at the trim band");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1000.0f, app.pid.right.out_cps, "right out at the trim band");

    /* CAL_CLEAR: identity fallback for this boot. No table top is known,
     * but the trim band still bounds the integral — it may NOT climb
     * past the band toward the 8000 domain cap, because a trim beyond
     * the band is never applied. */
    send_cal_clear();
    step();
    drive_pid_still(0.5f, 150);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1000.0f, app.pid.left.i_term,
                                    "identity bound stays at the band");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(1000.0f, app.pid.right.i_term,
                                    "identity bound stays at the band");

    /* A slow wheel whose table top sits *below* the band clamps tighter
     * at the table top: left 600, right 700 cps. */
    make_cal_body_cps(body, 2000, 600, 700);
    send_cal_write(body);
    step();
    drive_pid_still(0.5f, 40);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(600.0f, app.pid.left.i_term,
                                    "left i_term at the low table top");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(600.0f, app.pid.left.out_cps, "left out at the low table top");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(700.0f, app.pid.right.i_term,
                                    "right i_term at the low table top");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(700.0f, app.pid.right.out_cps,
                                    "right out at the low table top");
}

/* A §6 cal body with an explicit low anchor: (pwm_lo, 0) -> (pwm_hi,
 * cps_top) per side. pwm_lo > 1500 models the measured deadband knee
 * (creep-at-knee anchor, §6 v0.11). */
static void make_cal_body_knee(uint8_t *body, int pwm_lo, int pwm_hi, int cps_top) {
    arlo_cal_write_table_fields_t f;
    uint8_t arrays[128];
    size_t len = 0;
    size_t off = 0;
    unsigned i;
    memset(&f, 0, sizeof f);
    f.n_left = 2;
    f.n_right = 2;
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        f.pwm_l_us[i] = (int16_t)pwm_lo;
        f.pwm_r_us[i] = (int16_t)pwm_lo;
    }
    f.pwm_l_us[1] = (int16_t)pwm_hi;
    f.pwm_r_us[1] = (int16_t)pwm_hi;
    f.cps_l[1] = (int16_t)cps_top;
    f.cps_r[1] = (int16_t)cps_top;
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16_le(arrays + off, (uint16_t)f.pwm_l_us[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16_le(arrays + off, (uint16_t)f.cps_l[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16_le(arrays + off, (uint16_t)f.pwm_r_us[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16_le(arrays + off, (uint16_t)f.cps_r[i]);
        off += 2;
    }
    f.table_crc = arlo_crc16_ccitt_false(arrays, off);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_cal_write_table_encode(&f, body, 134, &len),
                                  "cal encode");
    TEST_ASSERT_EQUAL_INT_MESSAGE(134, (int)len, "cal body len");
}

/* tfc4.2 creep-at-knee through the feedforward path: a zero setpoint
 * (and a zero trim) looks the table up at 0 cps, which returns the
 * stored knee anchor pwm_z — not the forced neutral — so the control
 * path lands the motor at the measured deadband knee. This is what the
 * CMD_VEL timeout ramp-to-zero settles on too (pid.h ramp contract). */
static void test_ff_zero_setpoint_lands_at_knee(void) {
    uint8_t body[ARLO_CAL_WRITE_TABLE_BODY_BYTES];

    send_hello();
    step();
    make_cal_body_knee(body, 1520, 2000, 4500);
    send_cal_write(body);
    step();
    drive_pid_still(0.0f, 40);
    TEST_ASSERT_EQUAL_INT_MESSAGE(20, g_pwm_l, "zero command lands at the knee anchor");
}

/* ---- table-as-feedforward vs pure feedback on a plant replica ----------
 * (arlobot-tfc4.10 acceptance: reduced overshoot, less integral windup,
 * tracking tolerance kept).
 *
 * The app drives its own plant replica through the encoder fake, using
 * the sim plant model (adapters/sim/plant.h): first-order lag toward
 * cps_ss = 9 cps/us * pwm offset, backward Euler at the 20 ms tick with
 * tau = 100 ms. A shadow arlo_pid_t + the same table run the OLD pure-
 * feedback law (pwm = f(out_cps), bound = table top) against a second
 * replica, so both laws share identical PID math, gains, table and
 * plant — only the pwm mapping and the anti-windup bound differ. */
#define FF_CPS_PER_US 9.0f
#define FF_LAG (0.02f / (0.02f + 0.1f))

static void test_ff_reduces_overshoot_and_windup(void) {
    uint8_t body[ARLO_CAL_WRITE_TABLE_BODY_BYTES];
    arlo_set_mode_fields_t mode = {ARLO_MODE_PID};
    arlo_cmd_vel_fields_t cmd = {0.4f, 0.0f};
    uint8_t mbody[ARLO_SET_MODE_BODY_BYTES], cbody[ARLO_CMD_VEL_BODY_BYTES];
    size_t n = 0;
    static const arlo_pid_params_t old_params = {0.5f, 15.0f, 0.0f,   0.5f,   15.0f,
                                                 0.0f, 0.16f, 0.035f, 1000.0f};
    static const arlo_pid_limits_t old_limits = {0.5f, 2.0f, 20.0f, 4.0f};
    int16_t cal_pwm[ARLO_CALTAB_MAX_POINTS];
    int16_t cal_cps[ARLO_CALTAB_MAX_POINTS];
    arlo_caltab_t old_cal;
    arlo_pid_t old_pid;

    send_hello();
    step();
    /* Aggressive integral + near-instant accel limit: the regime where
     * the pure-feedback law must charge the integral to the whole
     * operating point, winds up, and rings on the step. */
    send_cfg_set(ARLO_CFG_PID_KP_L, 0.5f);
    send_cfg_set(ARLO_CFG_PID_KI_L, 15.0f);
    send_cfg_set(ARLO_CFG_PID_KP_R, 0.5f);
    send_cfg_set(ARLO_CFG_PID_KI_R, 15.0f);
    send_cfg_set(ARLO_CFG_LIM_ACCEL, 20.0f);
    step();

    /* Table = exact plant inverse: +500 us offset -> 4500 cps. */
    make_cal_body_cps(body, 2000, 4500, 4500);
    send_cal_write(body);
    step();

    /* Shadow old-law instance: same table, bound = table top (the
     * pre-tfc4.10 semantics). */
    for (unsigned i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        cal_pwm[i] = 1500;
        cal_cps[i] = 0;
    }
    cal_pwm[1] = 2000;
    cal_cps[1] = 4500;
    arlo_caltab_load(&old_cal, 2, cal_pwm, cal_cps);
    arlo_pid_init(&old_pid, &old_params, &old_limits);
    arlo_pid_set_saturation_bound(&old_pid, 4500.0f, 4500.0f);
    arlo_pid_set_target(&old_pid, 0.4f, 0.0f);

    /* Enter PID mode. */
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_set_mode_encode(&mode, mbody, sizeof mbody, &n));
    send_msg(ARLO_MSG_SET_MODE, mbody, n);
    step();

    const float sp = 0.4f * TEST_K_CPS_PER_MPS; /* ~1819 cps */
    float cps_new = 0.0f, cps_old = 0.0f;
    float enc_frac = 0.0f;
    float peak_new = 0.0f, peak_old = 0.0f;
    float max_i_new = 0.0f, max_i_old = 0.0f;
    float tail_sum = 0.0f;

    for (int i = 0; i < 150; i++) { /* 3 s at the fixed 20 ms tick */
        n = 0;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cmd_vel_encode(&cmd, cbody, sizeof cbody, &n));
        send_msg(ARLO_MSG_CMD_VEL, cbody, n);
        g_now += 20U;
        g_out_len = 0;
        step();
        /* New law: the app wrote g_pwm_l; step the replica and feed the
         * encoder fake for the next tick (counts = cps * dt * cpr/60s,
         * i.e. cps * dt with cpr = 1000 per... cps is counts/s). */
        cps_new += (FF_CPS_PER_US * (float)g_pwm_l - cps_new) * FF_LAG;
        enc_frac += cps_new * 0.02f;
        g_enc_l = (int32_t)enc_frac;
        /* Old law: shadow PID -> f(out_cps) -> second replica. Gate the
         * replica input to center while the app's settle hold is open so
         * both plants start moving on the same tick. */
        arlo_pid_update(&old_pid, cps_old, cps_old);
        const int pwm_old =
            app.modectl.settle_hold
                ? 0
                : (int)arlo_caltab_pwm_for_cps(&old_cal, (int16_t)old_pid.left.out_cps) -
                      MOTOR_PWM_CENTER_US;
        cps_old += (FF_CPS_PER_US * (float)pwm_old - cps_old) * FF_LAG;

        if (cps_new > peak_new) {
            peak_new = cps_new;
        }
        if (cps_old > peak_old) {
            peak_old = cps_old;
        }
        const float ai_new = fabsf(app.pid.left.i_term);
        const float ai_old = fabsf(old_pid.left.i_term);
        if (ai_new > max_i_new) {
            max_i_new = ai_new;
        }
        if (ai_old > max_i_old) {
            max_i_old = ai_old;
        }
        if (i >= 125) { /* settle tail: last 0.5 s mean for tracking */
            tail_sum += cps_new;
        }
    }
    const float tail_mean = tail_sum / 25.0f;

    /* (a) Overshoot on the step-up: the pure-feedback law rings past the
     * setpoint; the trim clamp bounds the feedforward peak. */
    TEST_ASSERT_TRUE_MESSAGE(peak_old > sp, "old law overshoots the step");
    TEST_ASSERT_TRUE_MESSAGE(peak_new < peak_old, "feedforward reduces overshoot");

    /* (b) Windup: the old law must charge i_term to the whole operating
     * point (~sp) to hold speed; the new law settles near zero (trim ~0
     * at the table's operating point) and never winds past the band. */
    TEST_ASSERT_TRUE_MESSAGE(max_i_old > 0.8f * sp, "old law winds i_term to the operating point");
    TEST_ASSERT_TRUE_MESSAGE(max_i_new <= 1000.0f + 1.0f, "new i_term bounded by the trim band");
    TEST_ASSERT_TRUE_MESSAGE(fabsf(app.pid.left.i_term) < 0.2f * sp,
                             "new law settles i_term near 0");
    TEST_ASSERT_TRUE_MESSAGE(fabsf(old_pid.left.i_term) > 0.8f * sp, "old law holds i_term at ~sp");

    /* (c) Tracking: the feedforward loop still lands on the setpoint
     * within the cal-capture §10 recovery tolerance max(2 %, 50 cps). */
    const float tol = 0.02f * sp > 50.0f ? 0.02f * sp : 50.0f;
    TEST_ASSERT_TRUE_MESSAGE(fabsf(tail_mean - sp) <= tol, "feedforward loop tracks the setpoint");
}

/* ---- telemetry scheduling + STATUS diagnostics (arlobot-thlj.12) -------- */

/* Advance exactly one 20 ms control tick and return how many frames with
 * the given msg id the tick emitted (the reply capture is reset first so
 * each tick's count stands alone). */
static int tick_count_id(uint8_t id) {
    g_out_len = 0U;
    g_now += 20U;
    step();
    return count_reply(id);
}

/* Advance one tick and capture both stream counts (a tick may emit on
 * two streams; tick_count_id would attribute them to separate ticks). */
static void tick_count_two(int *odom_out, int *status_out) {
    g_out_len = 0U;
    g_now += 20U;
    step();
    *odom_out = count_reply(ARLO_MSG_ODOM);
    *status_out = count_reply(ARLO_MSG_STATUS);
}

/* HELLO to reach READY, then pin telem.status_hz / telem.odom_hz. The
 * CFG_SET steps do not advance the clock, so the tick loop that follows
 * starts with a deterministic accumulator state. */
static void ready_with_telem(float status_hz, float odom_hz) {
    send_hello();
    step();
    send_cfg_set(ARLO_CFG_TELEM_STATUS_HZ, status_hz);
    step();
    send_cfg_set(ARLO_CFG_TELEM_ODOM_HZ, odom_hz);
    step();
}

/* Stage a well-formed PING frame whose payload is then corrupted, so the
 * reader's CRC check fails at the delimiter: exactly one §1.3 resync. */
static void send_corrupt_frame(void) {
    arlo_ping_fields_t p = {1234U};
    uint8_t body[ARLO_PING_BODY_BYTES];
    uint8_t frame[ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U];
    size_t n = 0;
    size_t fn = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ping_encode(&p, body, sizeof body, &n));
    TEST_ASSERT_EQUAL_INT(
        ARLO_OK, arlo_frame_encode(frame, sizeof frame, &fn, ARLO_MSG_PING, ++g_seq, body, n));
    frame[2] ^= 0xA5U; /* corrupt inside the COBS payload: CRC fails */
    TEST_ASSERT_TRUE(g_in_len + fn <= FAKE_CAP);
    memcpy(&g_in[g_in_len], frame, fn);
    g_in_len += fn;
}

/* Decode the last captured STATUS frame; fails the test if none. */
static arlo_status_fields_t last_status(void) {
    arlo_status_fields_t st;
    memset(&st, 0, sizeof st);
    for (size_t i = g_nreplies; i-- > 0U;) {
        if (g_replies[i].id == ARLO_MSG_STATUS) {
            TEST_ASSERT_EQUAL_INT(ARLO_OK,
                                  arlo_status_decode(g_replies[i].body, g_replies[i].blen, &st));
            return st;
        }
    }
    TEST_FAIL_MESSAGE("no STATUS reply captured");
    return st;
}

/* (a) Non-divisor rate: 30 Hz on the 50 Hz tick must average 30 Hz.
 * The remainder carry produces a repeating 2,2,1-tick emit pattern
 * (ticks 2,4,5 of every 5-tick group): 30 frames per 50 ticks. The
 * pre-fix accumulator (zeroed on emit) emitted every 2nd tick = 25. */
static void test_telem_nondivisor_rate_average(void) {
    static const int expected[5] = {0, 1, 0, 1, 1};
    ready_with_telem(0.0f, 30.0f);
    int total = 0;
    for (int group = 0; group < 10; group++) {
        for (int t = 0; t < 5; t++) {
            int n = tick_count_id(ARLO_MSG_ODOM);
            TEST_ASSERT_EQUAL_INT_MESSAGE(expected[t], n, "30 Hz per-tick pattern 0,1,0,1,1");
            total += n;
        }
    }
    TEST_ASSERT_EQUAL_INT(30, total);
}

/* (b) Rate 0 disables its stream (READY session, no frames at all). */
static void test_telem_zero_rate_off(void) {
    ready_with_telem(0.0f, 0.0f);
    for (int t = 0; t < 50; t++) {
        int odom = 0, status = 0;
        tick_count_two(&odom, &status);
        TEST_ASSERT_EQUAL_INT(0, odom);
        TEST_ASSERT_EQUAL_INT(0, status);
    }
}

/* (b) ROM defaults (fresh boot: no CFG_SET): telem.status_hz = 10,
 * telem.odom_hz = 50 — ODOM every tick (the tick ceiling), STATUS every
 * 5th tick. */
static void test_telem_rom_default_rates(void) {
    send_hello();
    step();
    for (int t = 1; t <= 50; t++) {
        int odom = 0, status = 0;
        tick_count_two(&odom, &status);
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, odom, "default 50 Hz ODOM emits every tick");
        TEST_ASSERT_EQUAL_INT_MESSAGE((t % 5 == 0) ? 1 : 0, status,
                                      "default 10 Hz STATUS emits every 5th tick");
    }
}

/* (c) Achievable maximum: 50 Hz (the tick) emits every tick, and an
 * above-tick rate (100, inside the ROM bound) also emits every tick —
 * the documented emission ceiling (spec §4 note, 2026-12-30). */
static void test_telem_tick_ceiling_rates(void) {
    ready_with_telem(0.0f, 50.0f);
    for (int t = 0; t < 20; t++) {
        TEST_ASSERT_EQUAL_INT(1, tick_count_id(ARLO_MSG_ODOM));
    }
    send_cfg_set(ARLO_CFG_TELEM_ODOM_HZ, 100.0f);
    step();
    for (int t = 0; t < 20; t++) {
        TEST_ASSERT_EQUAL_INT(1, tick_count_id(ARLO_MSG_ODOM));
    }
}

/* (d) STATUS cadence follows telem.status_hz: 0 suppresses the stream,
 * 4 Hz emits the 4-per-50-tick pattern (ticks 13,25,38,50), and the
 * 10 Hz default streams every 5th tick (the bridge B6 floor of 4 Hz
 * keeps healthy sessions flowing). */
static void test_status_cadence_follows_config(void) {
    ready_with_telem(0.0f, 0.0f);
    for (int t = 0; t < 50; t++) {
        TEST_ASSERT_EQUAL_INT(0, tick_count_id(ARLO_MSG_STATUS));
    }

    ready_with_telem(4.0f, 0.0f);
    int total = 0;
    for (int t = 1; t <= 50; t++) {
        int n = tick_count_id(ARLO_MSG_STATUS);
        int expected = (t == 13 || t == 25 || t == 38 || t == 50) ? 1 : 0;
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected, n, "4 Hz STATUS pattern 13,25,38,50");
        total += n;
    }
    TEST_ASSERT_EQUAL_INT(4, total);
}

/* (e) STATUS.resync_count / resynced flag: the reader's real §1.3
 * counter surfaces on the wire; the flag marks exactly the one STATUS
 * frame that first reports each resync burst, and the count stays
 * monotonic across a second resync. */
static void test_status_resync_count_and_flag(void) {
    ready_with_telem(10.0f, 0.0f);

    for (int t = 0; t < 5; t++) {
        tick_count_id(ARLO_MSG_STATUS);
    }
    arlo_status_fields_t st = last_status();
    TEST_ASSERT_EQUAL_UINT(0U, st.resync_count);
    TEST_ASSERT_EQUAL_UINT(0U, st.flags & ARLO_STATUS_RESYNCED);

    send_corrupt_frame();
    for (int t = 0; t < 5; t++) {
        tick_count_id(ARLO_MSG_STATUS);
    }
    TEST_ASSERT_EQUAL_UINT(1U, app.reader.resync_count);
    st = last_status();
    TEST_ASSERT_EQUAL_UINT(1U, st.resync_count);
    TEST_ASSERT_NOT_EQUAL(0U, st.flags & ARLO_STATUS_RESYNCED);

    /* Flag clears after being reported; the count persists. */
    for (int t = 0; t < 5; t++) {
        tick_count_id(ARLO_MSG_STATUS);
    }
    st = last_status();
    TEST_ASSERT_EQUAL_UINT(1U, st.resync_count);
    TEST_ASSERT_EQUAL_UINT(0U, st.flags & ARLO_STATUS_RESYNCED);

    /* Second resync: count keeps climbing, flag re-arms. */
    send_corrupt_frame();
    for (int t = 0; t < 5; t++) {
        tick_count_id(ARLO_MSG_STATUS);
    }
    TEST_ASSERT_EQUAL_UINT(2U, app.reader.resync_count);
    st = last_status();
    TEST_ASSERT_EQUAL_UINT(2U, st.resync_count);
    TEST_ASSERT_NOT_EQUAL(0U, st.flags & ARLO_STATUS_RESYNCED);
}

/* ---- encoder-counter wrap across the i32 boundaries (arlobot-thlj.13) ---
 * The loop's virtual odometer counts accumulate with the defined §4.1
 * two's-complement wrap across INT32_MAX / INT32_MIN: the wrap-safe
 * per-tick deltas stay continuous and correct across the crossing, and
 * the ODOM / ENCODERS telemetry reports the wrapped counts with the
 * unchanged measured rate. */

/* Wrap-safe add/delta (the §4.1 idiom the app and its consumers use). */
static int32_t enc_add(int32_t x, int32_t d) {
    return (int32_t)((uint32_t)x + (uint32_t)d);
}
static int32_t enc_delta(int32_t from, int32_t to) {
    return (int32_t)((uint32_t)to - (uint32_t)from);
}

static void last_odom(arlo_odom_fields_t *f) {
    for (size_t i = g_nreplies; i-- > 0U;) {
        if (g_replies[i].id == ARLO_MSG_ODOM) {
            TEST_ASSERT_EQUAL_INT(ARLO_OK,
                                  arlo_odom_decode(g_replies[i].body, g_replies[i].blen, f));
            return;
        }
    }
    TEST_FAIL_MESSAGE("no ODOM frame emitted");
}

static void last_encoders(arlo_encoders_fields_t *f) {
    for (size_t i = g_nreplies; i-- > 0U;) {
        if (g_replies[i].id == ARLO_MSG_ENCODERS) {
            TEST_ASSERT_EQUAL_INT(ARLO_OK,
                                  arlo_encoders_decode(g_replies[i].body, g_replies[i].blen, f));
            return;
        }
    }
    TEST_FAIL_MESSAGE("no ENCODERS frame emitted");
}

/* One control tick with a wrap-safe encoder step on the fake. */
static void tick_enc_wrap(int32_t dl, int32_t dr) {
    g_enc_l = enc_add(g_enc_l, dl);
    g_enc_r = enc_add(g_enc_r, dr);
    g_out_len = 0;
    g_now += 20U;
    step();
}

static void test_encoder_wrap_across_int32_boundaries(void) {
    arlo_odom_fields_t od;
    arlo_encoders_fields_t en;
    const int32_t seed = INT32_MAX - 10;

    send_hello();
    step();
    send_cfg_set(ARLO_CFG_TELEM_ODOM_HZ, 100.0f);
    send_cfg_set(ARLO_CFG_TELEM_ENC_HZ, 100.0f);
    step();

    /* Seed every encoder-domain ledger just under INT32_MAX: the fake
     * carries the raw counts; the app fields are the loop's own raw /
     * previous / virtual counts and the odometer's last-seen pair. */
    g_enc_l = g_enc_r = seed;
    app.enc_l = app.prev_enc_l = app.virt_enc_l = seed;
    app.enc_r = app.prev_enc_r = app.virt_enc_r = seed;
    app.session.odom.enc_l = app.session.odom.enc_r = seed;

    /* Forward: +20 counts per 20 ms tick (1000 cps, plausible) crosses
     * INT32_MAX on the first tick; the wrap-safe per-tick delta stays
     * exactly +20 across the seam. */
    for (int i = 0; i < 2; i++) {
        int32_t before = app.virt_enc_l;
        tick_enc_wrap(20, 20);
        TEST_ASSERT_EQUAL_INT32_MESSAGE(20, enc_delta(before, app.virt_enc_l),
                                        "virtual count delta not +20 across the wrap");
        TEST_ASSERT_EQUAL_INT32(app.virt_enc_l, app.enc_l);
        TEST_ASSERT_EQUAL_INT32(app.virt_enc_r, app.enc_r);
        last_odom(&od);
        TEST_ASSERT_EQUAL_INT32(app.enc_l, od.enc_l); /* reported value wrapped */
        TEST_ASSERT_EQUAL_INT32(app.enc_r, od.enc_r);
        TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.2199f, od.v); /* 1000 cps both wheels */
        TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.0f, od.w);
        last_encoders(&en);
        TEST_ASSERT_EQUAL_INT32(app.enc_l, en.enc_l);
        TEST_ASSERT_EQUAL_INT32(1000, en.cps_l);
    }
    TEST_ASSERT_TRUE_MESSAGE(app.virt_enc_l < 0, "virtual count never wrapped to the negative end");

    /* Backward: -20 per tick crosses INT32_MIN back, deltas stay -20 and
     * the reported rate is the unchanged -1000 cps. */
    for (int i = 0; i < 2; i++) {
        int32_t before = app.virt_enc_l;
        tick_enc_wrap(-20, -20);
        TEST_ASSERT_EQUAL_INT32_MESSAGE(-20, enc_delta(before, app.virt_enc_l),
                                        "virtual count delta not -20 across the wrap");
        last_odom(&od);
        TEST_ASSERT_FLOAT_WITHIN(1e-4f, -0.2199f, od.v);
        last_encoders(&en);
        TEST_ASSERT_EQUAL_INT32(app.enc_l, en.enc_l);
        TEST_ASSERT_EQUAL_INT32(-1000, en.cps_l);
    }
    /* Net of the four ticks is zero: the ledger is back at the seed, so
     * the two crossings composed to an exact round trip. */
    TEST_ASSERT_EQUAL_INT32(seed, app.virt_enc_l);
}

/* ---- arlo_app_init preconditions (DBC_REQUIRE, "app" labels 10..15) -----
 * One violation case per precondition: the fault must fire with the exact
 * (module, kind, label) triple. Every require runs before the memset, so
 * a violation call leaves the setUp-installed app untouched. */

static arlo_app_cfg_t init_cfg_template(void) {
    static const arlo_pid_params_t pid_params = {
        2.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.16f, 0.035f, 1000.0f,
    };
    static const arlo_pid_limits_t pid_limits = {0.5f, 2.0f, 1.0f, 4.0f};
    static const arlo_odom_params_t odom_params = {0.035f, 0.16f, 1000.0f};
    arlo_app_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.board_id = 0x51C70001U;
    cfg.git_hash = "test";
    cfg.max_sample_hz = 100U;
    cfg.nvm_ops = NULL;
    cfg.pid_params = &pid_params;
    cfg.pid_limits = &pid_limits;
    cfg.odom_params = &odom_params;
    return cfg;
}

/* Arm, call arlo_app_init expecting a REQUIRE fault with this label, and
 * verify the triple; resets the capture so a test can chain cases.
 * Nothing observable may follow the call inside the arm block: the
 * handler's longjmp resumes at arm's stack position, so the verdict comes
 * from arlo_dbc_test_expect (exactly one captured fault), not from a
 * post-call flag — see dbc_test_handler.h's tight-pair guidance. */
static void expect_init_require_fault(arlo_app_t *app_, const arlo_app_cfg_t *cfg_,
                                      uint16_t label) {
    if (arlo_dbc_test_arm() == 0) {
        arlo_app_init(app_, cfg_);
    }
    arlo_dbc_test_disarm();
    TEST_ASSERT_EQUAL_STRING("app", arlo_dbc_test_fault.module);
    arlo_dbc_test_expect((int)DBC_KIND_REQUIRE, label);
    arlo_dbc_test_reset();
}

static void test_init_valid_cfg_raises_no_fault(void) {
    arlo_app_cfg_t cfg = init_cfg_template();
    if (arlo_dbc_test_arm() == 0) {
        arlo_app_init(&app, &cfg);
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none();
}

static void test_init_null_app_faults(void) {
    arlo_app_cfg_t cfg = init_cfg_template();
    expect_init_require_fault(NULL, &cfg, 10U);
}

static void test_init_null_cfg_faults(void) {
    expect_init_require_fault(&app, NULL, 11U);
}

static void test_init_null_odom_params_faults(void) {
    arlo_app_cfg_t cfg = init_cfg_template();
    cfg.odom_params = NULL;
    expect_init_require_fault(&app, &cfg, 12U);
}

static void test_init_nonpositive_odom_r_faults(void) {
    arlo_app_cfg_t cfg = init_cfg_template();
    arlo_odom_params_t odom = {0.035f, 0.16f, 1000.0f};
    cfg.odom_params = &odom;
    odom.r = 0.0f;
    expect_init_require_fault(&app, &cfg, 13U);
    odom.r = -0.035f;
    expect_init_require_fault(&app, &cfg, 13U);
}

static void test_init_nonpositive_odom_L_faults(void) {
    arlo_app_cfg_t cfg = init_cfg_template();
    arlo_odom_params_t odom = {0.035f, 0.16f, 1000.0f};
    cfg.odom_params = &odom;
    odom.L = 0.0f;
    expect_init_require_fault(&app, &cfg, 14U);
    odom.L = -0.16f;
    expect_init_require_fault(&app, &cfg, 14U);
}

static void test_init_nonpositive_odom_cpr_faults(void) {
    arlo_app_cfg_t cfg = init_cfg_template();
    arlo_odom_params_t odom = {0.035f, 0.16f, 1000.0f};
    cfg.odom_params = &odom;
    odom.cpr = 0.0f;
    expect_init_require_fault(&app, &cfg, 15U);
    odom.cpr = -1000.0f;
    expect_init_require_fault(&app, &cfg, 15U);
}

/* ---- write_motor_outputs preconditions (DBC_REQUIRE, "app" labels 16..17)
 *
 * The wire paths cannot deliver a violating value (RAW ingest clamps to
 * ±500 in modectl, the caltab stage is range-bound to [1000, 2000] µs,
 * and the tick only computes non-zero offsets while the relay is on —
 * see the file-top note on the app.c include), so each case calls the
 * static write-out directly with the bad arguments and pins the exact
 * (module, kind, label) triple, the same arm/expect pattern as the init
 * preconditions above. */
static void expect_write_require_fault(int pwm_l, int pwm_r, int relay_on, uint16_t label) {
    if (arlo_dbc_test_arm() == 0) {
        write_motor_outputs(pwm_l, pwm_r, relay_on);
    }
    arlo_dbc_test_disarm();
    TEST_ASSERT_EQUAL_STRING("app", arlo_dbc_test_fault.module);
    arlo_dbc_test_expect((int)DBC_KIND_REQUIRE, label);
    arlo_dbc_test_reset();
}

static void test_write_motor_above_band_faults(void) {
    /* One step past the +500 offset edge, then a deep violation: either
     * wheel alone is enough to fault (label 16 covers both). */
    expect_write_require_fault(501, 0, 1, 16U);
    expect_write_require_fault(0, 600, 1, 16U);
    expect_write_require_fault(600, 600, 1, 16U);
}

static void test_write_motor_below_band_faults(void) {
    expect_write_require_fault(-501, 0, 1, 16U);
    expect_write_require_fault(0, -600, 1, 16U);
}

static void test_write_motor_relay_off_nonzero_faults(void) {
    /* Relay open with any off-center offset: no motion command may reach
     * the port (label 17). */
    expect_write_require_fault(1, 0, 0, 17U);
    expect_write_require_fault(0, -5, 0, 17U);
    expect_write_require_fault(120, -80, 0, 17U);
}

static void test_write_motor_legal_combinations_raise_no_fault(void) {
    /* Band edges are legal; relay-on with motion, the centered safe state,
     * and centered-with-relay-on (settle hold) are all legal. */
    if (arlo_dbc_test_arm() == 0) {
        write_motor_outputs(500, -500, 1);
        write_motor_outputs(-500, 500, 1);
        write_motor_outputs(0, 0, 0);
        write_motor_outputs(0, 0, 1);
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none();
}

static void test_normal_ticks_raise_no_motor_fault(void) {
    /* A live RAW run (relay on, off-center PWM applied across many ticks)
     * plus one more control tick: the normal write-out never trips the
     * motor-output preconditions. */
    send_hello();
    step();
    enter_raw_with_motion();
    if (arlo_dbc_test_arm() == 0) {
        g_now += 20U;
        step();
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none();
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_reply_capture_capacity);
    RUN_TEST(test_hello_ready);
    RUN_TEST(test_rejected_hello_preserves_active_pid_command);
    RUN_TEST(test_reply_order_within_drain);
    RUN_TEST(test_cfg_get_full_snapshot_is_ordered_and_acked);
    RUN_TEST(test_blocking_commit_skips_missed_ticks);
    RUN_TEST(test_suspend_resets_on_ok_commit);
    RUN_TEST(test_suspend_resets_on_bad_payload);
    RUN_TEST(test_suspend_resets_on_nvm_error);
    RUN_TEST(test_reboot_handshake_and_boot_fault_report);
    RUN_TEST(test_nvm_erase_safe_outputs_before_first_erase_row);
    RUN_TEST(test_nvm_erase_failure_path_keeps_safe_outputs_first);
    RUN_TEST(test_reset_drops_trailing_frame_in_same_read);
    RUN_TEST(test_nvm_erase_drops_trailing_frame_in_same_read);
    RUN_TEST(test_frame_before_reset_is_applied_and_acked_first);
    RUN_TEST(test_reboot_in_second_read_drops_trailing_frame);
    RUN_TEST(test_lvd_while_driving_forces_safe_outputs_same_tick);
    RUN_TEST(test_lvd_mid_erase_writes_safe_outputs_between_rows);
    RUN_TEST(test_lvd_mid_commit_writes_safe_outputs_between_rows);
    RUN_TEST(test_no_lvd_event_never_writes_safe_outputs);
    RUN_TEST(test_after_lvd_new_mode_entry_is_accepted_and_drives);
    RUN_TEST(test_estop_pushes_safe_outputs_in_the_consuming_step);
    RUN_TEST(test_estop_safe_outputs_hold_under_busy_inbound_queue);
    RUN_TEST(test_runtime_fault_latching_tick_writes_safe_outputs);
    RUN_TEST(test_runtime_fault_safe_outputs_with_busy_inbound_queue);
    RUN_TEST(test_sustained_input_holds_control_deadline);
    RUN_TEST(test_drain_read_cap_bounds_one_step);
    RUN_TEST(test_clean_reboot_clears_latch_and_forces_rehello);
    RUN_TEST(test_boot_fault_without_link_is_silent);
    RUN_TEST(test_tx_error_is_sticky_and_consumed);
    RUN_TEST(test_tx_drop_counts_and_keeps_session);
    RUN_TEST(test_timeout_clamp);
    RUN_TEST(test_boot_applies_persisted_pid_and_limits);
    RUN_TEST(test_boot_applies_persisted_kin);
    RUN_TEST(test_cfg_set_kin_live_applies_to_odometry);
    RUN_TEST(test_cfg_clear_and_load_restore_live_values);
    RUN_TEST(test_cfg_set_kin_out_of_bounds_rejected);
    RUN_TEST(test_enc_clear_accepted_resets_baselines_keeps_pose);
    RUN_TEST(test_odom_clear_accepted_zeroes_pose_keeps_counters);
    RUN_TEST(test_clears_in_idle_rejected_leave_state_unchanged);
    RUN_TEST(test_caltab_table_changes_pid_pwm);
    RUN_TEST(test_caltab_mirror_symmetry);
    RUN_TEST(test_caltab_identity_fallback_drives);
    RUN_TEST(test_sample_reports_idle_and_pid_outputs);
    RUN_TEST(test_caltab_write_clear_and_reboot_reload);
    RUN_TEST(test_caltab_top_bounds_pid_anti_windup);
    RUN_TEST(test_ff_zero_setpoint_lands_at_knee);
    RUN_TEST(test_ff_reduces_overshoot_and_windup);
    RUN_TEST(test_telem_nondivisor_rate_average);
    RUN_TEST(test_telem_zero_rate_off);
    RUN_TEST(test_telem_rom_default_rates);
    RUN_TEST(test_telem_tick_ceiling_rates);
    RUN_TEST(test_status_cadence_follows_config);
    RUN_TEST(test_status_resync_count_and_flag);
    RUN_TEST(test_encoder_wrap_across_int32_boundaries);
    RUN_TEST(test_init_valid_cfg_raises_no_fault);
    RUN_TEST(test_init_null_app_faults);
    RUN_TEST(test_init_null_cfg_faults);
    RUN_TEST(test_init_null_odom_params_faults);
    RUN_TEST(test_init_nonpositive_odom_r_faults);
    RUN_TEST(test_init_nonpositive_odom_L_faults);
    RUN_TEST(test_init_nonpositive_odom_cpr_faults);
    RUN_TEST(test_write_motor_above_band_faults);
    RUN_TEST(test_write_motor_below_band_faults);
    RUN_TEST(test_write_motor_relay_off_nonzero_faults);
    RUN_TEST(test_write_motor_legal_combinations_raise_no_fault);
    RUN_TEST(test_normal_ticks_raise_no_motor_fault);
    return UNITY_END();
}
