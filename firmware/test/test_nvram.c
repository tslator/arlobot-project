/* test_nvram.c — Unity tests for the NVRAM blob core (nvram-blob-v0 §12
 * T1-T13/T15/T17/T20).
 *
 * The rig runs the blob core over the sim file adapter (adapters/sim/
 * nvm_file.c) through an injected arlo_nvm_ops_t, so torn writes (T7),
 * verify-window corruption (T9) and re-entrant commits (T10) are injected
 * in the write hook without touching the adapter's §9 file policy. A
 * reboot is modelled by re-initialising the core over the same file.
 *
 * The message-level half mirrors the sim
 * adapter's CFG_SAVE/CFG_LOAD frame contract (magic gate + §10 ACK/NACK
 * mapping) for T10's mid-save retry and the T12 matrix; the full binary
 * path runs over TCP in test/sim_smoke.py.
 *
 * The commit-verify identity suite (test_a/b/c + the erase-aware flash
 * contract harness) pins the §4 step-5 arms added by amendment A3 /
 * ADR-0035: the read-back must be byte-identical to the intended image,
 * not merely self-consistent. The read-failure abort suite (test_d1/d2)
 * pins the §4 step-2 arms added by amendment A4 / ADR-0036: a failed
 * classification read aborts the commit before any write. The
 * seq-exhaustion suite (test_t20_*) pins the §4 step-3 pre-write rejection
 * and §5 no-boot-fault decision added by amendment A7 / ADR-0040.
 *
 * Plan/decision IDs: N1, N2
 */
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

#include "arlobot_codec.h"
#include "caltab.h"
#include "config.h"
#include "dbc.h"
#include "dbc_test_handler.h"
#include "modectl.h"
#include "nvm_file.h"
#include "nvmcore.h"
#include "unity.h"

/* Compile the blob core TU directly into this suite (the linker then never
 * pulls core/nvmcore.o out of arlobot_core: every symbol it exports is
 * already defined here — the ports/nvm.h globals its default binding
 * references come from adapters/sim/nvm_file.c, and fault_lvd_event from
 * the stub below). The reason is the commit-target contract ("nvm" label
 * 10): it guards a selection decision that cannot be violated through the
 * medium — the step-2 selection never picks the only VALID slot by
 * construction, and A4's read-failure abort closes the transient-read
 * route — so the violation triples are driven by calling the static
 * check_commit_target directly, and a clean case proves normal commits
 * never fire the handler. Same pattern as test_app.c's app.c include. */
#include "../core/nvmcore.c"

#define TEST_PATH_LEN 64
#define CFG_ROWS 6U  /* 16 B header + 76 B payload → 96 B */
#define CAL_ROWS 10U /* 16 B header + 134 B payload → 160 B */
#define ROW_BYTES 16U
#define CFG_PAYLOAD_ROWS 5U /* ceil(76 B config payload / 16 B rows) */

static arlo_nvm_t g_nvm;
static nvm_file_t g_f;
static char g_path[TEST_PATH_LEN];
static unsigned g_seq_no;

/* ---- write-hook injection knobs (reset by rig_reset) -------------------- */
static long g_budget = -1;  /* bytes accepted before a write tears (T7) */
static int g_dead;          /* device dead: every op fails (post-tear) */
static int g_corrupt_after; /* corrupt one byte after the Nth write (T9) */
static int g_corrupt_off;   /* byte offset inside that last-written row */
static uint8_t g_corrupt_val;
static int g_writes_done;
static int g_reenter_at; /* re-entrant commit after the Nth write (T10) */
static const arlo_config_t *g_reenter_cfg;
static arlo_nvm_commit_result_t g_reenter_result;
static int g_reenter_wire;             /* 1: reentry goes through the CFG_SAVE frame (T10-w) */
static int g_noop_writes;              /* write_rows returns true, discards data (test A) */
static int g_plant_bad_after;          /* B: plant a self-consistent wrong config slot
                                        * after the Nth write (config blob only) */
static int g_plant_collide_after;      /* C: plant the colliding config payload
                                        * (g_plant_payload) after the Nth write */
static const uint8_t *g_plant_payload; /* CFG_PAYLOAD_ROWS rows for C */
static int g_fail_read_off = -1;       /* D1/D2: one-shot read failure at this
                                        * medium offset (header or payload row) */
static unsigned g_write_calls;         /* total write_rows calls observed (D1/D2) */
static unsigned g_erase_calls;         /* total erase_rows calls observed (T20/A7) */
static unsigned g_feed_calls;          /* ops feed hook calls observed (ADR-0031) */
static int g_fail_erase_row = -1;      /* one-shot: the single-row erase of this
                                        * row fails once (T18 transient model) */

/* Plant helpers are defined with the medium helpers below. */
static void plant_bad_slot(uint16_t off);

static void rig_reset(void) {
    g_budget = -1;
    g_dead = 0;
    g_corrupt_after = -1;
    g_corrupt_off = 0;
    g_corrupt_val = 0;
    g_writes_done = 0;
    g_reenter_at = -1;
    g_reenter_cfg = NULL;
    g_reenter_result = ARLO_NVM_COMMIT_OK;
    g_reenter_wire = 0;
    g_noop_writes = 0;
    g_plant_bad_after = -1;
    g_plant_collide_after = -1;
    g_plant_payload = NULL;
    g_fail_read_off = -1;
    g_write_calls = 0;
    g_erase_calls = 0;
    g_feed_calls = 0;
    g_fail_erase_row = -1;
}

/* Forward: the CFG_* frame dispatcher replica (message-level contract,
 * defined with the T10-w/T12-w section below the blob-core suites). */
static void cfg_save_dispatch(const uint8_t *body, size_t body_len, uint8_t seq);

/* ---- ops rig over the nvm_file ctx API ----------------------------------- */
/* A torn write commits only the first `allow` bytes of the row window
 * (read-modify-write for the partial row), then the device goes dead for
 * the rest of the operation — power loss mid-row (§4). */
static bool rig_read(void *user, uint16_t off, uint8_t *buf, uint16_t len) {
    (void)user;
    if (g_dead) {
        return false;
    }
    if (g_fail_read_off >= 0 && (int)off == g_fail_read_off) {
        g_fail_read_off = -1; /* one-shot: this classification read fails once */
        return false;
    }
    return nvm_file_read(&g_f, off, buf, len);
}

static bool rig_write(void *user, uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    size_t room = (size_t)n_rows * ROW_BYTES;
    (void)user;
    g_write_calls++;
    if (g_dead) {
        return false;
    }
    if (g_noop_writes) {
        return true; /* nonconforming adapter: ACKs without touching the medium */
    }
    if (g_budget >= 0 && (size_t)g_budget < room) {
        size_t allow = (size_t)g_budget;
        size_t full = allow / ROW_BYTES * ROW_BYTES;
        size_t part = allow - full;
        if (full > 0) {
            nvm_file_write_rows(&g_f, off, buf, (uint16_t)(full / ROW_BYTES));
        }
        if (part > 0) {
            uint8_t row[ROW_BYTES];
            uint16_t roff = (uint16_t)(off + full);
            if (nvm_file_read(&g_f, roff, row, ROW_BYTES)) {
                memcpy(row, buf + full, part);
                nvm_file_write_rows(&g_f, roff, row, 1U);
            }
        }
        g_dead = 1;
        g_budget = -1;
        return false;
    }
    if (g_budget >= 0) {
        g_budget -= (long)room;
    }
    if (!nvm_file_write_rows(&g_f, off, buf, n_rows)) {
        return false;
    }
    g_writes_done++;
    if (g_corrupt_after >= 0 && g_writes_done == g_corrupt_after) {
        uint16_t coff = (uint16_t)(off + g_corrupt_off);
        uint16_t roff = (uint16_t)(coff / ROW_BYTES * ROW_BYTES);
        uint8_t row[ROW_BYTES];
        if (nvm_file_read(&g_f, roff, row, ROW_BYTES)) {
            row[coff % ROW_BYTES] ^= g_corrupt_val; /* XOR: always flips */
            nvm_file_write_rows(&g_f, roff, row, 1U);
        }
    }
    if (g_plant_bad_after >= 0 && g_writes_done == g_plant_bad_after) {
        plant_bad_slot(off);
    }
    if (g_plant_collide_after >= 0 && g_writes_done == g_plant_collide_after &&
        g_plant_payload != NULL) {
        uint16_t sbase = (uint16_t)(off - (off % ARLO_NVM_SLOT_SIZE));
        nvm_file_write_rows(&g_f, (uint16_t)(sbase + ARLO_NVM_HEADER_SIZE), g_plant_payload,
                            CFG_PAYLOAD_ROWS);
    }
    if (g_reenter_at >= 0 && g_writes_done == g_reenter_at && g_reenter_cfg != NULL) {
        if (g_reenter_wire) {
            /* T10 message-level half: the retry arrives as a second
             * CFG_SAVE frame mid-commit (host retry after the 500 ms
             * ACK budget, §3.2 v0.1). */
            arlo_cfg_save_fields_t sf;
            uint8_t sbody[ARLO_CFG_SAVE_BODY_BYTES];
            size_t sn = 0;
            sf.magic = ARLO_CFG_SAVE_MAGIC;
            TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_save_encode(&sf, sbody, sizeof sbody, &sn));
            cfg_save_dispatch(sbody, sn, 99U);
        } else {
            g_reenter_result = arlo_nvm_commit_config(&g_nvm, g_reenter_cfg);
        }
    }
    return true;
}

static bool rig_erase(void *user, uint16_t off, uint16_t n_rows) {
    (void)user;
    g_erase_calls++;
    if (g_dead) {
        return false;
    }
    if (g_fail_erase_row >= 0 && n_rows == 1U && (int)(off / ROW_BYTES) == g_fail_erase_row) {
        g_fail_erase_row = -1; /* one-shot: this row's erase fails once (transient) */
        return false;
    }
    return nvm_file_erase_rows(&g_f, off, n_rows);
}

/* ADR-0031 feed hook: counts the core's per-row feeds so the tests can
 * pin the exact feed schedule (one per completed row, none on failure). */
static void rig_feed(void *user) {
    (void)user;
    g_feed_calls++;
}

static const arlo_nvm_ops_t k_ops = {rig_read, rig_write, rig_erase, rig_feed,
                                     NULL,     NULL,      NULL,      NULL};

/* ports/fault.h low-voltage port (arlobot-thlj.3): referenced only by
 * nvmcore's default-ops binding; this suite injects k_ops with the LVD
 * hooks NULL, so it is never called — the stub only closes the link. */
bool fault_lvd_event(void) {
    return false;
}

/* Boot a fresh core view over the currently open backing file. */
static void boot_core(void) {
    rig_reset();
    arlo_nvm_init(&g_nvm, &k_ops);
    arlo_nvm_boot(&g_nvm);
}

/* ---- medium + payload helpers --------------------------------------------- */
static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void put_f32(uint8_t *p, float f) {
    uint32_t bits;
    memcpy(&bits, &f, sizeof bits);
    put_u32(p, bits);
}

static float get_f32(const uint8_t *p) {
    uint32_t bits =
        (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

static void file_read(uint16_t off, uint8_t *buf, uint16_t len) {
    TEST_ASSERT_TRUE_MESSAGE(nvm_file_read(&g_f, off, buf, len), "file read");
}

static void file_write(uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    TEST_ASSERT_TRUE_MESSAGE(nvm_file_write_rows(&g_f, off, buf, n_rows), "file write");
}

static uint16_t test_slot_crc(const uint8_t *hdr, const uint8_t *payload, uint16_t psize) {
    uint8_t buf[12 + ARLO_NVM_CAL_PAYLOAD];
    memcpy(buf, hdr, 12U);
    memcpy(buf + 12U, payload, psize);
    return arlo_crc16_ccitt_false(buf, (size_t)12U + psize);
}

/* B (plan §4): replace the just-written config slot with a self-consistent
 * but wrong image — one payload byte flipped and the CRC recomputed into
 * header bytes 12-13. The slot passes every validity check; only the
 * step-5 identity comparison against the intended image can catch it.
 * The flipped byte is a low mantissa byte of a mid-range config value so
 * the substituted slot still classifies VALID at boot. Config blob only. */
static void plant_bad_slot(uint16_t off) {
    uint16_t sbase = (uint16_t)(off - (off % ARLO_NVM_SLOT_SIZE));
    uint8_t hdr[ARLO_NVM_HEADER_SIZE];
    uint8_t pl[CFG_PAYLOAD_ROWS * ROW_BYTES];
    int idx = arlo_config_index(ARLO_CFG_TELEM_STATUS_HZ);
    TEST_ASSERT_TRUE_MESSAGE(idx >= 0, "telem key exists");
    if (!nvm_file_read(&g_f, sbase, hdr, sizeof hdr) ||
        !nvm_file_read(&g_f, (uint16_t)(sbase + ARLO_NVM_HEADER_SIZE), pl, sizeof pl)) {
        TEST_FAIL_MESSAGE("plant read");
    }
    pl[(unsigned)idx * 4U] ^= 0x01U; /* smallest possible value change */
    put_u16(hdr + 12, test_slot_crc(hdr, pl, ARLO_NVM_CONFIG_PAYLOAD));
    nvm_file_write_rows(&g_f, sbase, hdr, 1U);
    nvm_file_write_rows(&g_f, (uint16_t)(sbase + ARLO_NVM_HEADER_SIZE), pl, CFG_PAYLOAD_ROWS);
}

/* Build one slot image (256 B buffer) with a correct CRC over the given
 * header fields — the caller may tamper with fields before writing (T5). */
static void build_slot(uint8_t *image, uint32_t magic, uint16_t fmt, uint16_t psize, uint32_t seq,
                       const uint8_t *payload) {
    memset(image, 0, ARLO_NVM_SLOT_SIZE);
    memcpy(image + ARLO_NVM_HEADER_SIZE, payload, psize);
    put_u32(image + 0, magic);
    put_u16(image + 4, fmt);
    put_u16(image + 6, psize);
    put_u32(image + 8, seq);
    put_u16(image + 14, 0U);
    put_u16(image + 12, test_slot_crc(image, payload, psize));
}

static void write_slot(arlo_nvm_blob_id_t blob, unsigned slot, const uint8_t *image,
                       uint16_t rows) {
    file_write((uint16_t)((uint16_t)blob * 0x0200U + (uint16_t)slot * 0x0100U), image, rows);
}

/* Config payload with every value at `frac` between its ROM min and max
 * (inclusive → always inside bounds), except key `key` at `key_frac`. */
static void config_variant(arlo_config_t *c, uint16_t key, float key_frac) {
    unsigned i;
    arlo_config_init(c);
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        float lo = arlo_config_keys[i].min_value;
        float hi = arlo_config_keys[i].max_value;
        c->values[i] = lo + (hi - lo) * 0.5f;
    }
    if (key != 0U) {
        int idx = arlo_config_index(key);
        TEST_ASSERT_TRUE_MESSAGE(idx >= 0, "key index");
        c->values[idx] =
            arlo_config_keys[idx].min_value +
            (arlo_config_keys[idx].max_value - arlo_config_keys[idx].min_value) * key_frac;
    }
}

static void config_assert_eq(const arlo_config_t *a, const arlo_config_t *b) {
    unsigned i;
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(a->values[i], b->values[i], "config value");
    }
}

/* A valid §6 cal body (n=2 per side, strictly increasing pwm in range). */
static void make_cal_body(uint8_t *body) {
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
    f.pwm_l_us[1] = 2000;
    f.pwm_r_us[1] = 2000;
    f.cps_l[1] = 8000;
    f.cps_r[1] = 8000;
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16(arrays + off, (uint16_t)f.pwm_l_us[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16(arrays + off, (uint16_t)f.cps_l[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16(arrays + off, (uint16_t)f.pwm_r_us[i]);
        off += 2;
    }
    for (i = 0; i < ARLO_CALTAB_MAX_POINTS; i++) {
        put_u16(arrays + off, (uint16_t)f.cps_r[i]);
        off += 2;
    }
    f.table_crc = arlo_crc16_ccitt_false(arrays, off);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, arlo_cal_write_table_encode(&f, body, 134, &len),
                                  "cal encode");
    TEST_ASSERT_EQUAL_INT_MESSAGE(134, (int)len, "cal body len");
}

/* ---- modectl reply capture (T1/T4/T17 NACK checks) ------------------------- */
typedef struct {
    uint8_t frame[128];
    size_t len;
    int count;
} sink_t;

static sink_t g_sink;

/* Modectl emit sink: keeps the last emitted frame (wire bytes + length)
 * and counts every emission, so tests can assert "exactly one reply" and
 * then decode it via reply_decode. */
static void sink_cb(void *user, const uint8_t *frame, size_t frame_len) {
    sink_t *s = (sink_t *)user;
    if (frame_len <= sizeof s->frame) {
        memcpy(s->frame, frame, frame_len);
        s->len = frame_len;
    }
    s->count++;
}

/* Decode the captured reply: returns msg id, fills body. */
static uint8_t reply_decode(uint8_t *body, size_t body_cap, size_t *body_len_out) {
    uint8_t msg_id = 0, seq = 0;
    size_t len = 0;
    int rc = arlo_frame_decode(g_sink.frame, g_sink.len, &msg_id, &seq, body, body_cap, &len);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_OK, rc, "reply frame decode");
    if (body_len_out != NULL) {
        *body_len_out = len;
    }
    return msg_id;
}

/* Drive one SET_MODE(mode) through modectl (seq 7) and assert it was
 * consumed and produced exactly one reply of want_msg (resetting g_sink
 * first). */
static void modectl_set_mode_expect(arlo_modectl_t *m, uint8_t mode, uint8_t want_msg) {
    g_sink.count = 0;
    arlo_modectl_result_t res = arlo_modectl_command(m, ARLO_MSG_SET_MODE, 7, &mode, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_MODECTL_CONSUMED, res, "SET_MODE result");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_sink.count, "one reply");
    uint8_t body[8];
    size_t blen = 0;
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(want_msg, reply_decode(body, sizeof body, &blen),
                                    "reply msg id");
}

/* ---- fixture --------------------------------------------------------------- */
void setUp(void) {
    const char *err = NULL;
    g_seq_no++;
    arlo_dbc_test_reset();
    snprintf(g_path, sizeof g_path, "/tmp/arlobot_nvram_%u.bin", g_seq_no);
    unlink(g_path);
    rig_reset();
    TEST_ASSERT_EQUAL_INT_MESSAGE(NVM_FILE_OK, nvm_file_open(&g_f, g_path, &err), "nvm_file_open");
}

void tearDown(void) {
    nvm_file_close(&g_f);
    unlink(g_path);
}

/* T1: FACTORY boot — defaults, no faults, no cal tables, motion allowed. */
void test_t1_factory_boot(void) {
    arlo_modectl_t m;
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
    TEST_ASSERT_FALSE(arlo_nvm_cal_tables_present(&g_nvm));
    arlo_config_t defaults;
    arlo_config_init(&defaults);
    config_assert_eq(&defaults, arlo_nvm_config_image(&g_nvm));
    /* caps bit1 (cal tables) clear → PID/RAW still selectable: modectl ACKs. */
    arlo_modectl_init(&m, sink_cb, &g_sink);
    modectl_set_mode_expect(&m, ARLO_MODE_PID, ARLO_MSG_ACK);
    modectl_set_mode_expect(&m, ARLO_MODE_IDLE, ARLO_MSG_ACK); /* §5.2: PID→RAW via IDLE */
    modectl_set_mode_expect(&m, ARLO_MODE_RAW, ARLO_MSG_ACK);
}

/* T2: save → reboot → seq 1; save again → reboot → seq 2, newest wins. */
void test_t2_save_reboot_seq(void) {
    arlo_config_t cfg;
    boot_core();
    config_variant(&cfg, ARLO_CFG_LIM_V_MAX, 0.25f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_UINT32(1U, g_nvm.blob[ARLO_NVM_BLOB_CONFIG].seq);
    config_assert_eq(&cfg, arlo_nvm_config_image(&g_nvm));
    config_variant(&cfg, ARLO_CFG_LIM_V_MAX, 0.75f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    boot_core();
    TEST_ASSERT_EQUAL_UINT32(2U, g_nvm.blob[ARLO_NVM_BLOB_CONFIG].seq);
    config_assert_eq(&cfg, arlo_nvm_config_image(&g_nvm));
}

/* T3: one corrupt payload byte in one VALID slot → the other slot wins,
 * no fault (both directions). */
void test_t3_one_slot_corrupt_other_wins(void) {
    arlo_config_t cfg_a, cfg_b;
    uint8_t row[ROW_BYTES];
    boot_core();
    config_variant(&cfg_a, ARLO_CFG_PID_KP_L, 0.25f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg_a));
    config_variant(&cfg_b, ARLO_CFG_PID_KP_L, 0.75f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg_b));
    /* corrupt one payload byte of slot A (seq 1) → B (seq 2) wins */
    file_read(16, row, ROW_BYTES);
    row[3] ^= 0xA5;
    file_write(0, row, 1);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    config_assert_eq(&cfg_b, arlo_nvm_config_image(&g_nvm));
    /* rebuild both VALID, then corrupt the older slot (A) → newest wins */
    config_variant(&cfg_a, ARLO_CFG_PID_KP_L, 0.25f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg_a));
    boot_core();
    config_assert_eq(&cfg_a, arlo_nvm_config_image(&g_nvm));
    file_read(0x100 + 16, row, ROW_BYTES);
    row[5] ^= 0x5A;
    file_write(0x100, row, 1);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    config_assert_eq(&cfg_a, arlo_nvm_config_image(&g_nvm));
}

/* T4: both slots corrupt → INVALID blob, defaults + fault, and the
 * integrator-side NVM_ERROR gate NACKs SET_MODE with code 6. */
void test_t4_both_corrupt_defaults_fault_nack(void) {
    arlo_modectl_t m;
    arlo_config_t cfg;
    uint8_t row[ROW_BYTES];
    boot_core();
    config_variant(&cfg, ARLO_CFG_LIM_W_MAX, 0.5f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    file_read(16, row, ROW_BYTES);
    row[0] ^= 0xFF;
    file_write(0, row, 1);
    file_read(0x100 + 16, row, ROW_BYTES);
    row[0] ^= 0xFF;
    file_write(0x100, row, 1);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_INVALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    arlo_config_t defaults;
    arlo_config_init(&defaults);
    config_assert_eq(&defaults, arlo_nvm_config_image(&g_nvm));
    arlo_modectl_init(&m, sink_cb, &g_sink);
    arlo_modectl_set_nvm_error(&m, 1U);
    g_sink.count = 0;
    uint8_t mode = ARLO_MODE_PID;
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_REJECTED,
                          arlo_modectl_command(&m, ARLO_MSG_SET_MODE, 3, &mode, 1));
    uint8_t body[8];
    size_t blen = 0;
    TEST_ASSERT_EQUAL_UINT8(ARLO_MSG_NACK, reply_decode(body, sizeof body, &blen));
    TEST_ASSERT_EQUAL_INT(ARLO_NACK_BODY_BYTES, (int)blen);
    TEST_ASSERT_EQUAL_UINT8(ARLO_NACK_NVM_ERROR, body[2]);
}

/* T5: header-field tampering with an otherwise-correct CRC → INVALID. */
void test_t5_header_tampering_invalid(void) {
    arlo_config_t cfg;
    uint8_t payload[ARLO_NVM_CAL_PAYLOAD];
    uint8_t image[ARLO_NVM_SLOT_SIZE];
    unsigned i;
    config_variant(&cfg, 0, 0.5f);
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        put_f32(payload + i * 4U, cfg.values[i]);
    }
    /* each case: one tampered field, CRC left as if untampered */
    struct {
        uint32_t magic;
        uint16_t fmt;
        uint16_t psize;
        uint32_t seq;
        int break_crc;
    } cases[] = {
        {0xDEADBEEFU, 1U, 76U, 1U, 0},                    /* wrong magic */
        {ARLO_NVM_MAGIC_CONFIG, 2U, 76U, 1U, 0},          /* unknown fmt_version */
        {ARLO_NVM_MAGIC_CONFIG, 1U, 72U, 1U, 0},          /* wrong payload_size */
        {ARLO_NVM_MAGIC_CONFIG, 1U, 76U, 0U, 0},          /* reserved seq 0 */
        {ARLO_NVM_MAGIC_CONFIG, 1U, 76U, 0xFFFFFFFFU, 0}, /* reserved seq max */
        {ARLO_NVM_MAGIC_CONFIG, 1U, 76U, 1U, 1},          /* CRC mismatch */
    };
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        build_slot(image, cases[i].magic, cases[i].fmt, cases[i].psize, cases[i].seq, payload);
        if (cases[i].break_crc) {
            put_u16(image + 12, (uint16_t)(get_u16(image + 12) ^ 0x1U));
        }
        write_slot(ARLO_NVM_BLOB_CONFIG, 0, image, CFG_ROWS);
        boot_core();
        TEST_ASSERT_EQUAL_INT((int)ARLO_NVM_SLOT_INVALID,
                              (int)arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
        TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_INVALID,
                              arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
        TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
        nvm_file_erase_rows(&g_f, 0x0000, CFG_ROWS);
    }
}

/* T6: seq tie-break — highest VALID seq wins; equal seq → both INVALID. */
void test_t6_seq_tiebreak(void) {
    arlo_config_t cfg_a, cfg_b;
    uint8_t pa[ARLO_NVM_CONFIG_PAYLOAD], pb[ARLO_NVM_CONFIG_PAYLOAD];
    uint8_t image[ARLO_NVM_SLOT_SIZE];
    unsigned i;
    config_variant(&cfg_a, ARLO_CFG_PID_KP_L, 0.25f);
    config_variant(&cfg_b, ARLO_CFG_PID_KP_L, 0.75f);
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        put_f32(pa + i * 4U, cfg_a.values[i]);
        put_f32(pb + i * 4U, cfg_b.values[i]);
    }
    build_slot(image, ARLO_NVM_MAGIC_CONFIG, 1U, 76U, 5U, pa);
    write_slot(ARLO_NVM_BLOB_CONFIG, 0, image, CFG_ROWS);
    build_slot(image, ARLO_NVM_MAGIC_CONFIG, 1U, 76U, 3U, pb);
    write_slot(ARLO_NVM_BLOB_CONFIG, 1, image, CFG_ROWS);
    boot_core();
    config_assert_eq(&cfg_a, arlo_nvm_config_image(&g_nvm)); /* A5 beats B3 */
    build_slot(image, ARLO_NVM_MAGIC_CONFIG, 1U, 76U, 3U, pa);
    write_slot(ARLO_NVM_BLOB_CONFIG, 0, image, CFG_ROWS);
    build_slot(image, ARLO_NVM_MAGIC_CONFIG, 1U, 76U, 5U, pb);
    write_slot(ARLO_NVM_BLOB_CONFIG, 1, image, CFG_ROWS);
    boot_core();
    config_assert_eq(&cfg_b, arlo_nvm_config_image(&g_nvm)); /* B5 beats A3 */
    /* equal seq on two VALID slots → both INVALID (§3) */
    build_slot(image, ARLO_NVM_MAGIC_CONFIG, 1U, 76U, 4U, pa);
    write_slot(ARLO_NVM_BLOB_CONFIG, 0, image, CFG_ROWS);
    build_slot(image, ARLO_NVM_MAGIC_CONFIG, 1U, 76U, 4U, pb);
    write_slot(ARLO_NVM_BLOB_CONFIG, 1, image, CFG_ROWS);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_INVALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
}

/* T8: erasing a slot's header row leaves it ERASED (FACTORY, no fault);
 * an all-0xFF header row is the same ERASED alias (T8b). */
void test_t8_erased_and_ff_header_slots(void) {
    arlo_config_t cfg;
    uint8_t ff[ROW_BYTES];
    boot_core();
    config_variant(&cfg, ARLO_CFG_TMO_CMD_S, 0.5f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    nvm_file_erase_rows(&g_f, 0x0000, 1U); /* header row only */
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_ERASED,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    arlo_config_t defaults;
    arlo_config_init(&defaults);
    config_assert_eq(&defaults, arlo_nvm_config_image(&g_nvm));
    /* T8b: all-0xFF header row is the erased alias */
    memset(ff, 0xFF, sizeof ff);
    file_write(0x0000, ff, 1U);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_ERASED,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
}

/* T7: exhaustive torn-write injection. For every byte budget K over the
 * rows one commit writes, power fails after K bytes: the commit must fail,
 * a reboot must never resurrect a half-written image (VALID-with-new), and
 * the untouched slot plus the other blob must be byte-identical. */
static void t7_sweep(arlo_nvm_blob_id_t blob, unsigned rows, int from_factory) {
    uint8_t snap[NVM_SIZE], now[NVM_SIZE];
    uint8_t old_cal[ARLO_NVM_CAL_PAYLOAD];
    arlo_config_t old_cfg;
    arlo_config_t cfg;
    uint8_t cal[ARLO_NVM_CAL_PAYLOAD];
    int total = (int)rows * (int)ROW_BYTES;
    /* The slot CRC covers only the header prefix and the payload body, so a
     * tear inside the trailing padding still leaves a VALID slot carrying the
     * new image (the commit itself fails verify). New values win iff every
     * CRC-covered byte reached the medium: k >= 16 + payload size. */
    int covered = 16 + (blob == ARLO_NVM_BLOB_CONFIG ? (int)ARLO_NVM_CONFIG_PAYLOAD
                                                     : (int)ARLO_NVM_CAL_PAYLOAD);
    unsigned keep;
    int k;
    make_cal_body(cal);
    for (k = 0; k <= total; k++) {
        file_read(0, snap, NVM_SIZE);
        old_cfg = g_nvm.config_image;
        memcpy(old_cal, arlo_nvm_cal_image(&g_nvm), ARLO_NVM_CAL_PAYLOAD);
        config_variant(&cfg, ARLO_CFG_LIM_ACCEL, (k % 3 == 0) ? 0.25f : 0.75f);
        rig_reset();
        g_budget = k;
        arlo_nvm_commit_result_t r = (blob == ARLO_NVM_BLOB_CONFIG)
                                         ? arlo_nvm_commit_config(&g_nvm, &cfg)
                                         : arlo_nvm_commit_cal(&g_nvm, cal, sizeof cal);
        if (k == total) {
            TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_NVM_COMMIT_OK, r, "full write commits");
        } else {
            TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_NVM_COMMIT_NVM_ERROR, r, "torn write fails");
        }
        boot_core(); /* power cycle */
        if (blob == ARLO_NVM_BLOB_CONFIG) {
            if (k >= covered) {
                config_assert_eq(&cfg, arlo_nvm_config_image(&g_nvm));
            } else {
                config_assert_eq(&old_cfg, arlo_nvm_config_image(&g_nvm));
            }
        } else {
            if (k >= covered) {
                TEST_ASSERT_EQUAL_MEMORY(cal, arlo_nvm_cal_image(&g_nvm), ARLO_NVM_CAL_PAYLOAD);
            } else {
                TEST_ASSERT_EQUAL_MEMORY(old_cal, arlo_nvm_cal_image(&g_nvm), ARLO_NVM_CAL_PAYLOAD);
            }
        }
        /* untouched neighbours: other blob region + the other slot */
        file_read(0, now, NVM_SIZE);
        if (blob == ARLO_NVM_BLOB_CONFIG) {
            TEST_ASSERT_EQUAL_MEMORY(snap + 0x0200, now + 0x0200, 0x0200);
            keep = from_factory ? 1U : 0U; /* factory: A torn, B kept; else B torn, A kept */
            TEST_ASSERT_EQUAL_MEMORY(snap + keep * 0x0100, now + keep * 0x0100, 0x0100);
        } else {
            TEST_ASSERT_EQUAL_MEMORY(snap, now, 0x0200);
            keep = from_factory ? 1U : 0U;
            TEST_ASSERT_EQUAL_MEMORY(snap + 0x0200 + keep * 0x0100, now + 0x0200 + keep * 0x0100,
                                     0x0100);
        }
        file_write(0, snap, NVM_SIZE / ROW_BYTES); /* restore for next K */
        boot_core();                               /* resync RAM view with the restored medium */
    }
}

void test_t7_torn_config_writes(void) {
    arlo_config_t cfg;
    t7_sweep(ARLO_NVM_BLOB_CONFIG, CFG_ROWS, 1);
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.5f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    t7_sweep(ARLO_NVM_BLOB_CONFIG, CFG_ROWS, 0);
}

void test_t7_torn_cal_writes(void) {
    uint8_t cal[ARLO_NVM_CAL_PAYLOAD];
    make_cal_body(cal);
    t7_sweep(ARLO_NVM_BLOB_CAL, CAL_ROWS, 1);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_cal(&g_nvm, cal, sizeof cal));
    t7_sweep(ARLO_NVM_BLOB_CAL, CAL_ROWS, 0);
}

/* T9: corruption inside the read-back verify window → COMMIT_NVM_ERROR +
 * fault; the old image stays authoritative; a good save clears the fault. */
void test_t9_verify_window_corruption(void) {
    arlo_config_t cfg;
    boot_core();
    config_variant(&cfg, ARLO_CFG_KIN_TRACK_WIDTH, 0.5f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    config_variant(&cfg, ARLO_CFG_KIN_TRACK_WIDTH, 0.75f);
    rig_reset();
    g_corrupt_after = (int)CFG_ROWS; /* after the last payload row */
    g_corrupt_off = 2;
    g_corrupt_val = 0xFF;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    config_variant(&cfg, ARLO_CFG_KIN_TRACK_WIDTH, 0.5f);
    config_assert_eq(&cfg, arlo_nvm_config_image(&g_nvm)); /* old value wins */
    /* a clean save clears the fault without a reboot (§5) */
    config_variant(&cfg, ARLO_CFG_KIN_TRACK_WIDTH, 0.75f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
}

/* T10: a commit attempted while one is in flight (mid-save retry) is
 * rejected BUSY before any NVRAM access. */
void test_t10_reentrant_commit_busy(void) {
    arlo_config_t cfg;
    boot_core();
    config_variant(&cfg, ARLO_CFG_LIM_ACCEL_W, 0.5f);
    rig_reset();
    g_reenter_at = 2; /* inside the commit, after the 2nd row write */
    g_reenter_cfg = &cfg;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_BUSY, g_reenter_result);
}

/* T11: garbage cal headers → cal fault at boot (config untouched); a
 * valid CAL_WRITE_TABLE commit clears the fault without a reboot. */
void test_t11_cal_fault_and_clear(void) {
    uint8_t junk[ROW_BYTES];
    uint8_t cal[ARLO_NVM_CAL_PAYLOAD];
    boot_core();
    memset(junk, 0xA5, sizeof junk);
    file_write(0x0200, junk, 1U);
    file_write(0x0300, junk, 1U);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_INVALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_cal_tables_present(&g_nvm));
    make_cal_body(cal);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_cal(&g_nvm, cal, sizeof cal));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_TRUE(arlo_nvm_cal_tables_present(&g_nvm));
    TEST_ASSERT_EQUAL_MEMORY(cal, arlo_nvm_cal_image(&g_nvm), ARLO_NVM_CAL_PAYLOAD);
}

/* ---- T11 integration half: §5.2 mode gate + §10 mirror ------------------
 * The integrator contract (mirrored by adapters/sim/main.c): the blob-
 * fault OR is mirrored into the mode FSM (arlo_modectl_set_nvm_error).
 * A boot cal fault blocks SET_MODE(PID) with NACK(NVM_ERROR); the same
 * good CAL_WRITE_TABLE commit that clears the blob fault WITHOUT a
 * reboot, with the mirror refreshed, lets SET_MODE(PID) through — the
 * "PID allowed" half of §12 T11, shown at the gate. */
static arlo_modectl_t g_mc;
static struct {
    unsigned count;
    size_t len[2];
    uint8_t wire[2][64];
} g_mc_cap;

static void mc_sink(void *user, const uint8_t *frame, size_t frame_len) {
    unsigned i = g_mc_cap.count;
    (void)user;
    if (i < 2U && frame_len <= 64U) {
        g_mc_cap.len[i] = frame_len;
        memcpy(g_mc_cap.wire[i], frame, frame_len);
    }
    g_mc_cap.count++;
}

/* Send SET_MODE(PID) with `seq` and decode the single response frame:
 * returns its msg_id (ARLO_MSG_ACK or ARLO_MSG_NACK) and, for a NACK,
 * its err code through err_out. */
static uint8_t mc_set_mode_pid(uint8_t seq, uint8_t *err_out) {
    arlo_set_mode_fields_t f;
    uint8_t body[ARLO_SET_MODE_BODY_BYTES];
    uint8_t reply[16];
    uint8_t mid = 0, got_seq = 0;
    size_t n = 0, blen = 0;
    arlo_nack_fields_t nk;
    *err_out = 0U;
    f.mode = ARLO_MODE_PID;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_set_mode_encode(&f, body, sizeof body, &n));
    g_mc_cap.count = 0U;
    arlo_modectl_command(&g_mc, ARLO_MSG_SET_MODE, seq, body, n);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, g_mc_cap.count, "one response frame");
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_frame_decode(g_mc_cap.wire[0], g_mc_cap.len[0], &mid,
                                                     &got_seq, reply, sizeof reply, &blen));
    (void)got_seq;
    if (mid == ARLO_MSG_NACK) {
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_nack_decode(reply, blen, &nk));
        TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_SET_MODE, nk.ref_id, "NACK ref_id");
        TEST_ASSERT_EQUAL_UINT_MESSAGE(seq, nk.ref_seq, "NACK ref_seq");
        *err_out = nk.err_code;
    }
    return mid;
}

void test_t11_pid_gate_opens_on_good_save(void) {
    uint8_t junk[ROW_BYTES];
    uint8_t cal[ARLO_NVM_CAL_PAYLOAD];
    uint8_t err = 0;
    boot_core();
    memset(junk, 0xA5, sizeof junk);
    file_write(0x0200, junk, 1U);
    file_write(0x0300, junk, 1U);
    boot_core(); /* reboot: cal blob INVALID → §10 nvm_error */
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));

    arlo_modectl_init(&g_mc, mc_sink, NULL);
    arlo_modectl_set_nvm_error(&g_mc, arlo_nvm_nvm_error(&g_nvm) ? 1U : 0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_NACK, mc_set_mode_pid(1U, &err), "PID blocked");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_NACK_NVM_ERROR, err, "NACK code");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_IDLE, g_mc.mode, "stays IDLE");

    /* Good save: fault clears with no reboot; the refreshed mirror opens
     * the PID gate immediately (T11). */
    make_cal_body(cal);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_cal(&g_nvm, cal, sizeof cal));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
    arlo_modectl_set_nvm_error(&g_mc, arlo_nvm_nvm_error(&g_nvm) ? 1U : 0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_ACK, mc_set_mode_pid(2U, &err), "PID allowed");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MODE_PID, g_mc.mode, "PID entered");
}

/* T12: CFG_LOAD semantics — VALID reloads, FACTORY loads defaults,
 * INVALID leaves the live config untouched. */
void test_t12_cfg_load_matrix(void) {
    arlo_config_t live, cfg;
    boot_core();
    config_variant(&cfg, ARLO_CFG_PID_KD_R, 0.75f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    arlo_config_init(&live);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_LOAD_OK, arlo_nvm_cfg_load(&g_nvm, &live));
    config_assert_eq(&cfg, &live);
    /* FACTORY: erased medium → defaults + LOAD_FACTORY */
    nvm_file_erase_rows(&g_f, 0x0000, 32U); /* both config slots */
    boot_core();
    arlo_config_init(&live);
    live.values[0] = -1.0f; /* poison: must be replaced by defaults */
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_LOAD_FACTORY, arlo_nvm_cfg_load(&g_nvm, &live));
    arlo_config_t defaults;
    arlo_config_init(&defaults);
    config_assert_eq(&defaults, &live);
    /* INVALID: corrupt both slots → live untouched + LOAD_NVM_ERROR */
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    uint8_t row[ROW_BYTES];
    file_read(16, row, ROW_BYTES);
    row[0] ^= 0xFF;
    file_write(0, row, 1);
    file_read(0x100 + 16, row, ROW_BYTES);
    row[0] ^= 0xFF;
    file_write(0x100, row, 1);
    boot_core();
    arlo_config_init(&live);
    live.values[0] = -7.0f;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_LOAD_NVM_ERROR, arlo_nvm_cfg_load(&g_nvm, &live));
    TEST_ASSERT_EQUAL_FLOAT(-7.0f, live.values[0]);
}

/* ---- Message-level CFG_* dispatcher contract ----------------------------
 * The CFG_SAVE/CFG_LOAD branch of adapters/sim/main.c handle_config_frame,
 * mirrored here as in the T11 integration half above: magic-gated decode
 * → blob-core commit/load → exactly one ACK/NACK per the nvram §10
 * mapping (OK → ACK, REJECT → NACK(BAD_PAYLOAD), NVM_ERROR →
 * NACK(NVM_ERROR), BUSY → NACK(BUSY)). The full binary path over TCP is
 * exercised by test/sim_smoke.py; this section pins the frame-level
 * mapping — including the T10 mid-save retry, which the sim's synchronous
 * commit can never expose on the wire (window-1 + serial dispatch).
 *
 * Plan/decision IDs: N2
 */

static arlo_config_t g_live_cfg; /* the dispatcher's "live store" (g_cfg) */
static struct {
    unsigned count;
    size_t len[4];
    uint8_t wire[4][ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U];
} g_cfg_cap;

static void cfg_sink(void *user, const uint8_t *frame, size_t frame_len) {
    unsigned i = g_cfg_cap.count;
    (void)user;
    if (i < 4U && frame_len <= sizeof g_cfg_cap.wire[0]) {
        g_cfg_cap.len[i] = frame_len;
        memcpy(g_cfg_cap.wire[i], frame, frame_len);
    }
    g_cfg_cap.count++;
}

static void cfg_emit(uint8_t msg_id, uint8_t ref_id, uint8_t ref_seq, uint8_t err) {
    uint8_t body[ARLO_NACK_BODY_BYTES];
    uint8_t frame[ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U];
    size_t n = 0, flen = 0;
    if (msg_id == ARLO_MSG_ACK) {
        arlo_ack_fields_t f;
        f.ref_id = ref_id;
        f.ref_seq = ref_seq;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_ack_encode(&f, body, sizeof body, &n));
    } else {
        arlo_nack_fields_t f;
        f.ref_id = ref_id;
        f.ref_seq = ref_seq;
        f.err_code = err;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_nack_encode(&f, body, sizeof body, &n));
    }
    TEST_ASSERT_EQUAL_INT(ARLO_OK,
                          arlo_frame_encode(frame, sizeof frame, &flen, msg_id, 0U, body, n));
    cfg_sink(NULL, frame, flen);
}

/* Decode captured reply idx: returns its msg_id; for a NACK, err_code
 * through err_out. */
static uint8_t cfg_reply(unsigned idx, uint8_t *err_out) {
    uint8_t mid = 0, rseq = 0;
    uint8_t body[64];
    size_t blen = 0;
    *err_out = 0U;
    TEST_ASSERT_TRUE_MESSAGE(idx < g_cfg_cap.count, "reply captured");
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_frame_decode(g_cfg_cap.wire[idx], g_cfg_cap.len[idx], &mid,
                                                     &rseq, body, sizeof body, &blen));
    if (mid == ARLO_MSG_NACK) {
        arlo_nack_fields_t nk;
        TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_nack_decode(body, blen, &nk));
        *err_out = nk.err_code;
    }
    return mid;
}

/* main.c CFG_SAVE branch replica: decode → magic gate → commit → map. */
static void cfg_save_dispatch(const uint8_t *body, size_t body_len, uint8_t seq) {
    arlo_cfg_save_fields_t f;
    if (arlo_cfg_save_decode(body, body_len, &f) != ARLO_OK || f.magic != ARLO_CFG_SAVE_MAGIC) {
        cfg_emit(ARLO_MSG_NACK, ARLO_MSG_CFG_SAVE, seq, ARLO_NACK_BAD_PAYLOAD);
        return;
    }
    arlo_nvm_commit_result_t rc = arlo_nvm_commit_config(&g_nvm, &g_live_cfg);
    if (rc == ARLO_NVM_COMMIT_OK) {
        cfg_emit(ARLO_MSG_ACK, ARLO_MSG_CFG_SAVE, seq, 0U);
    } else if (rc == ARLO_NVM_COMMIT_BUSY) {
        cfg_emit(ARLO_MSG_NACK, ARLO_MSG_CFG_SAVE, seq, ARLO_NACK_BUSY);
    } else if (rc == ARLO_NVM_COMMIT_NVM_ERROR) {
        cfg_emit(ARLO_MSG_NACK, ARLO_MSG_CFG_SAVE, seq, ARLO_NACK_NVM_ERROR);
    } else {
        cfg_emit(ARLO_MSG_NACK, ARLO_MSG_CFG_SAVE, seq, ARLO_NACK_BAD_PAYLOAD);
    }
}

/* main.c CFG_LOAD branch replica (§10 matrix). */
static void cfg_load_dispatch(const uint8_t *body, size_t body_len, uint8_t seq) {
    arlo_cfg_load_fields_t f;
    if (arlo_cfg_load_decode(body, body_len, &f) != ARLO_OK || f.magic != ARLO_CFG_LOAD_MAGIC) {
        cfg_emit(ARLO_MSG_NACK, ARLO_MSG_CFG_LOAD, seq, ARLO_NACK_BAD_PAYLOAD);
        return;
    }
    if (arlo_nvm_cfg_load(&g_nvm, &g_live_cfg) == ARLO_NVM_LOAD_NVM_ERROR) {
        cfg_emit(ARLO_MSG_NACK, ARLO_MSG_CFG_LOAD, seq, ARLO_NACK_NVM_ERROR);
        return;
    }
    cfg_emit(ARLO_MSG_ACK, ARLO_MSG_CFG_LOAD, seq, 0U);
}

/* T10 on the wire: a CFG_SAVE retry that lands mid-commit is answered
 * NACK(BUSY) (§10) while the first commit runs to completion and ACKs. */
void test_t10_cfg_save_busy_on_wire(void) {
    arlo_cfg_save_fields_t sf;
    uint8_t body[ARLO_CFG_SAVE_BODY_BYTES];
    size_t n = 0;
    uint8_t err = 0;
    boot_core();
    config_variant(&g_live_cfg, ARLO_CFG_LIM_ACCEL_W, 0.5f);
    rig_reset();
    g_cfg_cap.count = 0U;
    g_reenter_at = 2; /* inside the commit, after the 2nd row write */
    g_reenter_cfg = &g_live_cfg;
    g_reenter_wire = 1;
    sf.magic = ARLO_CFG_SAVE_MAGIC;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_save_encode(&sf, body, sizeof body, &n));
    cfg_save_dispatch(body, n, 7U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, g_cfg_cap.count, "retry NACK then commit ACK");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_NACK, cfg_reply(0, &err), "mid-save retry");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_NACK_BUSY, err, "T10: retry NACK(BUSY)");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_ACK, cfg_reply(1, &err), "first commit ACKs");
    /* The save completed despite the retry: image == live config. */
    config_assert_eq(&g_live_cfg, arlo_nvm_config_image(&g_nvm));
}

/* CFG_SAVE/CFG_LOAD with a wrong magic → NACK(BAD_PAYLOAD), NVRAM
 * untouched (protocol §4 magic gate, mirrored by the dispatcher). */
void test_cfg_save_load_magic_gate(void) {
    uint8_t body[4];
    uint8_t err = 0;
    boot_core();
    arlo_config_init(&g_live_cfg);
    g_cfg_cap.count = 0U;
    put_u32(body, 0U); /* neither CFGS nor CFGL */
    cfg_save_dispatch(body, 4U, 1U);
    cfg_load_dispatch(body, 4U, 2U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, g_cfg_cap.count, "one reply each");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_NACK, cfg_reply(0, &err), "CFG_SAVE magic");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_NACK_BAD_PAYLOAD, err, "CFG_SAVE magic code");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_NACK, cfg_reply(1, &err), "CFG_LOAD magic");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_NACK_BAD_PAYLOAD, err, "CFG_LOAD magic code");
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
}

/* T12 on the wire: the CFG_LOAD matrix as frame exchanges — VALID
 * reloads + ACK, FACTORY defaults + ACK, INVALID NACK(NVM_ERROR) with
 * the live config untouched. */
void test_t12_cfg_load_matrix_on_wire(void) {
    arlo_cfg_load_fields_t lf;
    arlo_config_t cfg, defaults;
    uint8_t body[ARLO_CFG_LOAD_BODY_BYTES];
    uint8_t row[ROW_BYTES];
    size_t n = 0;
    uint8_t err = 0;
    lf.magic = ARLO_CFG_LOAD_MAGIC;
    TEST_ASSERT_EQUAL_INT(ARLO_OK, arlo_cfg_load_encode(&lf, body, sizeof body, &n));

    /* VALID: the persisted image reloads over the live config + ACK. */
    boot_core();
    config_variant(&cfg, ARLO_CFG_PID_KD_R, 0.75f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    arlo_config_init(&g_live_cfg);
    g_cfg_cap.count = 0U;
    cfg_load_dispatch(body, n, 3U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, g_cfg_cap.count, "one reply");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_ACK, cfg_reply(0, &err), "VALID reload ACKs");
    config_assert_eq(&cfg, &g_live_cfg);

    /* FACTORY: erased medium → defaults loaded + ACK. */
    nvm_file_erase_rows(&g_f, 0x0000, 32U); /* both config slots */
    boot_core();
    arlo_config_init(&g_live_cfg);
    g_live_cfg.values[0] = -1.0f; /* poison: must be replaced by defaults */
    g_cfg_cap.count = 0U;
    cfg_load_dispatch(body, n, 4U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_ACK, cfg_reply(0, &err), "FACTORY defaults ACK");
    arlo_config_init(&defaults);
    config_assert_eq(&defaults, &g_live_cfg);

    /* INVALID: corrupt both slots → NACK(NVM_ERROR), live untouched. */
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    file_read(16, row, ROW_BYTES);
    row[0] ^= 0xFF;
    file_write(0, row, 1);
    file_read(0x100 + 16, row, ROW_BYTES);
    row[0] ^= 0xFF;
    file_write(0x100, row, 1);
    boot_core();
    arlo_config_init(&g_live_cfg);
    g_live_cfg.values[0] = -7.0f;
    g_cfg_cap.count = 0U;
    cfg_load_dispatch(body, n, 5U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_MSG_NACK, cfg_reply(0, &err), "INVALID NACKs");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(ARLO_NACK_NVM_ERROR, err, "INVALID NACK code");
    TEST_ASSERT_EQUAL_FLOAT(-7.0f, g_live_cfg.values[0]);
}

/* T13: NVM_ERASE wipes 0x0000..0x03FF to 0x00, resets both blobs to
 * FACTORY with faults clear, and survives the reboot that follows it. */
void test_t13_erase_all(void) {
    arlo_config_t cfg;
    uint8_t cal[ARLO_NVM_CAL_PAYLOAD];
    uint8_t buf[NVM_SIZE];
    unsigned i;
    boot_core();
    config_variant(&cfg, ARLO_CFG_KIN_CPR, 0.5f);
    make_cal_body(cal);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_cal(&g_nvm, cal, sizeof cal));
    TEST_ASSERT_TRUE(arlo_nvm_erase_all(&g_nvm));
    file_read(0, buf, NVM_SIZE);
    for (i = 0; i < NVM_SIZE; i++) {
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0x00, buf[i], "erased byte");
    }
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CAL));
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
}

/* ---- ADR-0031: core-owned per-row WDT feed hook --------------------------
 * The core owns the row loops, so it owns the feed schedule: exactly one
 * feed per successfully completed row (erase or commit), none after a
 * failed row, and a NULL feed must degrade to "never" without breaking
 * any operation. */

/* S18 budget: erase_all walks all 64 rows one row per call, feeding
 * after each — 64 feeds, and the operation still wipes 0x0000..0x03FF. */
void test_feed_hook_erase_all_rows(void) {
    arlo_config_t cfg;
    boot_core();
    config_variant(&cfg, ARLO_CFG_KIN_CPR, 0.5f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    g_feed_calls = 0U; /* count only the erase */
    TEST_ASSERT_TRUE(arlo_nvm_erase_all(&g_nvm));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(64U, g_feed_calls, "one feed per erase row");
}

/* One feed per row write of a commit: config = header + 5 payload rows
 * (76 B payload), cal = header + 9 payload rows (134 B payload). */
void test_feed_hook_commit_rows(void) {
    arlo_config_t cfg;
    uint8_t cal[ARLO_NVM_CAL_PAYLOAD];
    boot_core();
    config_variant(&cfg, ARLO_CFG_KIN_CPR, 0.5f);
    g_feed_calls = 0U;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(6U, g_feed_calls, "config commit: 6 row writes");
    g_feed_calls = 0U;
    make_cal_body(cal);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_cal(&g_nvm, cal, sizeof cal));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(10U, g_feed_calls, "cal commit: 10 row writes");
}

/* A failed erase row aborts the loop with no feed for that row (the
 * failure path exits immediately — feeds count only completed rows). */
void test_feed_hook_failed_row_no_feed(void) {
    boot_core();
    g_fail_erase_row = 10; /* row 10 fails once: rows 0..9 fed, row 10 not */
    TEST_ASSERT_FALSE(arlo_nvm_erase_all(&g_nvm));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(10U, g_feed_calls, "no feed after the failed row");
}

/* NULL feed (an adapter with no WDT binding): every operation still
 * works — the hook is optional (nvmcore.h). */
void test_feed_hook_null_ops_ok(void) {
    arlo_config_t cfg;
    uint8_t cal[ARLO_NVM_CAL_PAYLOAD];
    arlo_nvm_ops_t ops = k_ops;
    ops.feed = NULL;
    arlo_nvm_init(&g_nvm, &ops);
    config_variant(&cfg, ARLO_CFG_KIN_CPR, 0.5f);
    make_cal_body(cal);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_cal(&g_nvm, cal, sizeof cal));
    TEST_ASSERT_TRUE(arlo_nvm_erase_all(&g_nvm));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
}

/* T15: sim file policy (§9): missing → created 0x00-filled; wrong size →
 * refuse start, file untouched; exact 2048 B used as-is. */
void test_t15_file_policy(void) {
    nvm_file_t f;
    const char *err = NULL;
    struct stat st;
    char path[TEST_PATH_LEN];
    uint8_t buf[NVM_SIZE];
    unsigned i;
    snprintf(path, sizeof path, "/tmp/arlobot_nvram_policy_%u.bin", g_seq_no);
    unlink(path);
    TEST_ASSERT_EQUAL_INT(NVM_FILE_OK, nvm_file_open(&f, path, &err));
    TEST_ASSERT_EQUAL_INT(0, stat(path, &st));
    TEST_ASSERT_EQUAL_INT(NVM_SIZE, (int)st.st_size);
    TEST_ASSERT_TRUE(nvm_file_read(&f, 0, buf, 256));
    for (i = 0; i < 256; i++) {
        TEST_ASSERT_EQUAL_UINT8(0x00, buf[i]);
    }
    nvm_file_close(&f);
    /* wrong size: refuse, never truncate or recreate */
    unlink(path);
    FILE *fp = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(fp);
    fwrite(buf, 1, 100, fp);
    fclose(fp);
    TEST_ASSERT_EQUAL_INT(NVM_FILE_ERR_SIZE, nvm_file_open(&f, path, &err));
    TEST_ASSERT_NOT_NULL(err);
    TEST_ASSERT_EQUAL_INT(0, stat(path, &st));
    TEST_ASSERT_EQUAL_INT(100, (int)st.st_size);
    /* exact size: used as-is, planted bytes survive */
    unlink(path);
    fp = fopen(path, "wb");
    for (i = 0; i < NVM_SIZE; i++) {
        buf[i] = (uint8_t)(i ^ 0x5A);
    }
    fwrite(buf, 1, NVM_SIZE, fp);
    fclose(fp);
    TEST_ASSERT_EQUAL_INT(NVM_FILE_OK, nvm_file_open(&f, path, &err));
    TEST_ASSERT_TRUE(nvm_file_read(&f, 0, buf, 300));
    for (i = 0; i < 300; i++) {
        TEST_ASSERT_EQUAL_UINT8((uint8_t)(i ^ 0x5A), buf[i]);
    }
    nvm_file_close(&f);
    unlink(path);
}

/* T17: a CRC-valid slot whose values break ROM bounds is INVALID —
 * defaults + config fault + NVM_ERROR gate (SET_MODE → NACK 6). */
void test_t17_out_of_bounds_values_invalid(void) {
    arlo_modectl_t m;
    arlo_config_t cfg;
    uint8_t payload[ARLO_NVM_CONFIG_PAYLOAD];
    uint8_t image[ARLO_NVM_SLOT_SIZE];
    unsigned i;
    config_variant(&cfg, 0, 0.5f);
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        put_f32(payload + i * 4U, cfg.values[i]);
    }
    int idx = arlo_config_index(ARLO_CFG_LIM_V_MAX);
    TEST_ASSERT_TRUE(idx >= 0);
    put_f32(payload + (unsigned)idx * 4U, 500.0f); /* outside ROM bounds */
    build_slot(image, ARLO_NVM_MAGIC_CONFIG, 1U, 76U, 1U, payload);
    write_slot(ARLO_NVM_BLOB_CONFIG, 0, image, CFG_ROWS);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_INVALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    arlo_config_t defaults;
    arlo_config_init(&defaults);
    config_assert_eq(&defaults, arlo_nvm_config_image(&g_nvm));
    arlo_modectl_init(&m, sink_cb, &g_sink);
    arlo_modectl_set_nvm_error(&m, 1U);
    g_sink.count = 0;
    uint8_t mode = ARLO_MODE_RAW;
    TEST_ASSERT_EQUAL_INT(ARLO_MODECTL_REJECTED,
                          arlo_modectl_command(&m, ARLO_MSG_SET_MODE, 9, &mode, 1));
    uint8_t body[8];
    size_t blen = 0;
    TEST_ASSERT_EQUAL_UINT8(ARLO_MSG_NACK, reply_decode(body, sizeof body, &blen));
    TEST_ASSERT_EQUAL_UINT8(ARLO_NACK_NVM_ERROR, body[2]);
}

/* ---- commit-verify identity tests (plan §4 A/B/C + contract harness) ------
 * Each case isolates one arm of the §4 step-5 identity check (amendment A3 /
 * ADR-0035): the read-back must be byte-identical to the intended image —
 * self-consistency (slot_bytes_valid) alone is not enough. These are the
 * regression gate for the core fix: red without step-5 identity verify. */

/* A (plan §4): a nonconforming adapter whose write_rows returns true while
 * discarding the data. With both config slots VALID the commit targets the
 * lower-seq slot; the stale VALID contents pass every self-consistency
 * check, so only the identity comparison rejects the ACK. Pins the
 * stale-valid acceptance arm (§4 step 5, A3/ADR-0035 finding 2). */
void test_a_noop_write_stale_valid_rejected(void) {
    arlo_config_t cfg, v3;
    boot_core();
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.25f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK,
                          arlo_nvm_commit_config(&g_nvm, &cfg)); /* v1 → A seq1 */
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.50f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK,
                          arlo_nvm_commit_config(&g_nvm, &cfg)); /* v2 → B seq2 */
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.75f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK,
                          arlo_nvm_commit_config(&g_nvm, &cfg)); /* v3 → A seq3 */
    v3 = cfg;
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.90f); /* v4 targets B (lower seq) */
    g_noop_writes = 1;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    config_assert_eq(&v3, arlo_nvm_config_image(&g_nvm)); /* old copy stays authoritative */
    boot_core();                                          /* rig_reset clears the knob */
    config_assert_eq(&v3, arlo_nvm_config_image(&g_nvm)); /* newest persisted copy survives */
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
}

/* B (plan §4): the medium returns a self-consistent but wrong slot — one
 * payload byte flipped and the CRC recomputed, so the header differs from
 * the intended image only in bytes 12-13 and validity passes. A 12-byte
 * header compare plus validity would ACK; only the full 16-byte header
 * compare catches it. Pins the header-compare arm of §4 step 5 (A3). */
void test_b_selfconsistent_slot_rejected_by_header_compare(void) {
    arlo_config_t cfg, planted;
    boot_core();
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.25f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg)); /* A seq1 */
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.75f); /* v2 → B seq2 */
    g_writes_done = 0;                                     /* plant counts this commit only */
    g_plant_bad_after = (int)(1U + CFG_PAYLOAD_ROWS);      /* after the last payload row */
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    /* The planted slot is self-consistent, so §5 boot semantics make it
     * authoritative: the failure path re-derives the blob and reloads the RAM
     * image from the highest-seq VALID slot (the planted one, seq 2). The
     * commit failed on header identity, not validity — after this point
     * nothing can distinguish the planted image from the intended one, which
     * is exactly why §4 step 5 must run at commit time. */
    planted = cfg;
    {
        int idx = arlo_config_index(ARLO_CFG_TELEM_STATUS_HZ);
        uint8_t b[4];
        TEST_ASSERT_TRUE(idx >= 0);
        put_f32(b, cfg.values[idx]);
        b[0] ^= 0x01U; /* same mutation plant_bad_slot applies */
        planted.values[idx] = get_f32(b);
    }
    config_assert_eq(&planted, arlo_nvm_config_image(&g_nvm));
    /* The planted slot is self-consistent: it classifies VALID at boot —
     * the commit failed on header identity, not on validity. */
    boot_core();
    TEST_ASSERT_EQUAL_INT((int)ARLO_NVM_SLOT_VALID,
                          (int)arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
}

/* Brute-force a config payload P' != P with CRC(hdr[0..11] || P') == want
 * (CRC-16/CCITT-FALSE, the variant pinned by amendment A2). One low
 * mantissa byte of one mid-range float is always flipped (so P' ≠ P), and
 * the two low mantissa bytes of a second float carry a 16-bit mask swept
 * over all nonzero values: the CRC is linear, and no nonzero 16-bit or
 * 8-bit window is divisible by the degree-16 generator polynomial, so
 * exactly one mask cancels the forced flip's CRC change — found within
 * 65535 hashes, deterministic and sub-second. All mutated bytes are low
 * mantissa bytes of mid-range values, so every decoded value stays inside
 * ROM bounds and the substituted slot classifies VALID. */
static int find_crc_collision(const uint8_t *hdr, const uint8_t *payload, uint16_t psize,
                              uint16_t want, uint8_t *out) {
    uint32_t k;
    int i_mask = arlo_config_index(ARLO_CFG_TELEM_STATUS_HZ);
    int i_flip = arlo_config_index(ARLO_CFG_KIN_TRACK_WIDTH);
    size_t p, q;
    TEST_ASSERT_TRUE_MESSAGE(i_mask >= 0 && i_flip >= 0, "config keys exist");
    p = (size_t)i_mask * 4U; /* mask pair: ≤ 0.78 % value change */
    q = (size_t)i_flip * 4U; /* forced flip: 1 ulp */
    memcpy(out, payload, psize);
    out[q] ^= 0x01U;
    for (k = 1; k <= 0xFFFFU; k++) {
        out[p] = (uint8_t)(payload[p] ^ (uint8_t)k);
        out[p + 1] = (uint8_t)(payload[p + 1] ^ (uint8_t)(k >> 8));
        if (test_slot_crc(hdr, out, psize) == want) {
            return 1;
        }
    }
    return 0;
}

/* C (plan §4): CRC-16 collision payload substitution — the medium returns
 * the intended header verbatim (header compare matches, CRC bytes
 * untouched) with a colliding payload brute-forced at setup to reproduce
 * the stored CRC, so the slot stays fully VALID. Only the payload compare
 * rejects it. Pins the payload-compare arm of §4 step 5 (A3). */
void test_c_crc_collision_payload_substitution(void) {
    static const uint8_t kat[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    arlo_config_t cfg;
    uint8_t payload[ARLO_NVM_CONFIG_PAYLOAD];
    uint8_t image[ARLO_NVM_SLOT_SIZE];
    uint8_t collide[CFG_PAYLOAD_ROWS * ROW_BYTES];
    uint8_t sub[ARLO_NVM_SLOT_SIZE];
    unsigned i;
    /* Pin the CRC variant the collision search relies on: the
     * CRC-16/CCITT-FALSE check-and value of "123456789" (A2). */
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(0x29B1, arlo_crc16_ccitt_false(kat, 9), "CRC KAT");
    boot_core();
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.25f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg)); /* A seq1 */
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.75f); /* v2 → B seq2 */
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        put_f32(payload + i * 4U, cfg.values[i]);
    }
    /* Setup brute-force: the intended next image is exactly this slot
     * (target B, seq 2), so the collision is found before the commit. */
    build_slot(image, ARLO_NVM_MAGIC_CONFIG, ARLO_NVM_FMT_VERSION, ARLO_NVM_CONFIG_PAYLOAD, 2U,
               payload);
    memset(collide, 0, sizeof collide); /* payload + zero padding */
    TEST_ASSERT_TRUE_MESSAGE(
        find_crc_collision(image, payload, ARLO_NVM_CONFIG_PAYLOAD, get_u16(image + 12), collide),
        "CRC collision found");
    /* Pre-check: the substituted slot (intended header verbatim + colliding
     * payload) passes slot_bytes_valid — boot classification is the public
     * surface for it. */
    memset(sub, 0, sizeof sub);
    memcpy(sub, image, ARLO_NVM_HEADER_SIZE);
    memcpy(sub + ARLO_NVM_HEADER_SIZE, collide, ARLO_NVM_CONFIG_PAYLOAD);
    write_slot(ARLO_NVM_BLOB_CONFIG, 1, sub, CFG_ROWS);
    boot_core();
    TEST_ASSERT_EQUAL_INT((int)ARLO_NVM_SLOT_VALID,
                          (int)arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    /* Back to the commit setup: only A VALID (seq 1) → target B, seq 2. */
    nvm_file_erase_rows(&g_f, 0x0100U, CFG_ROWS);
    boot_core();
    TEST_ASSERT_EQUAL_INT((int)ARLO_NVM_SLOT_ERASED,
                          (int)arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    /* Commit v2; the plant swaps in the colliding payload after the last
     * payload row. The header compare matches; only the payload compare
     * fails. */
    g_plant_collide_after = (int)(1U + CFG_PAYLOAD_ROWS);
    g_plant_payload = collide;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    /* The substituted slot is fully VALID, so §5 boot semantics make it
     * authoritative: the failure path re-derives the blob and reloads the RAM
     * image from the colliding slot (seq 2), which decodes to the mutated
     * payload. The commit failed on the payload compare only — after this
     * point the collision is indistinguishable from the intended image, which
     * is exactly why §4 step 5 must run at commit time. */
    {
        arlo_config_t substituted;
        unsigned k;
        for (k = 0; k < ARLO_CFG_KEY_COUNT; k++) {
            substituted.values[k] = get_f32(collide + k * 4U);
        }
        config_assert_eq(&substituted, arlo_nvm_config_image(&g_nvm));
    }
    boot_core(); /* the substituted slot is VALID: identity failed, not validity */
    TEST_ASSERT_EQUAL_INT((int)ARLO_NVM_SLOT_VALID,
                          (int)arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
}

/* D1/D2 (plan §4): a transient classification read failure on the only VALID
 * slot must abort the commit before any write (§4 step 2, A4 / ADR-0036).
 * Without the read_ok guard the intact copy misclassifies as INVALID, target
 * selection picks it as the overwrite target, and an interrupted overwrite
 * loses the saved data — there is no FACTORY safety net. Shared body: one
 * VALID config slot (A seq 1, B ERASED); arm a one-shot read failure at
 * fail_off — the header row (D1) or the payload row (D2: the header is
 * non-erased with the correct payload_size, so the payload read is reached).
 * The commit must return NVM_ERROR with zero write_rows calls, set the blob
 * fault, and leave both the RAM image and the medium untouched. */
static void run_read_failure_abort(uint16_t fail_off) {
    arlo_config_t cfg, v1;
    uint8_t before[2 * ARLO_NVM_SLOT_SIZE], after[2 * ARLO_NVM_SLOT_SIZE];
    boot_core();
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.25f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg)); /* A seq1 */
    v1 = cfg;
    file_read(0x0000U, before, sizeof before); /* both config slots */
    g_write_calls = 0;
    g_fail_read_off = (int)fail_off;
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.75f); /* would target B */
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, arlo_nvm_commit_config(&g_nvm, &cfg));
    TEST_ASSERT_EQUAL_INT(0, (int)g_write_calls); /* aborted before any write */
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    config_assert_eq(&v1, arlo_nvm_config_image(&g_nvm)); /* RAM image untouched */
    file_read(0x0000U, after, sizeof after);
    TEST_ASSERT_EQUAL_MEMORY(before, after, sizeof before); /* medium unchanged */
    boot_core(); /* clean medium: v1 survives the reboot, fault cleared */
    TEST_ASSERT_EQUAL_INT((int)ARLO_NVM_SLOT_VALID,
                          (int)arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT((int)ARLO_NVM_SLOT_ERASED,
                          (int)arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    config_assert_eq(&v1, arlo_nvm_config_image(&g_nvm)); /* original image retained */
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
}

/* D1: header classification read of the only VALID slot fails once.
 * Pins the header-read arm of the §4 step-2 abort (A4/ADR-0036). */
void test_d1_header_read_failure_aborts_commit(void) {
    run_read_failure_abort(0x0000U); /* config slot A header row */
}

/* D2: payload classification read of the only VALID slot fails once (header
 * non-erased, payload_size correct, so classify_slot reaches the payload
 * read). Pins the payload-read arm of the §4 step-2 abort (A4/ADR-0036). */
void test_d2_payload_read_failure_aborts_commit(void) {
    run_read_failure_abort(0x0010U); /* config slot A payload first row */
}

/* ---- T20 (A7 / ADR-0040): seq-exhaustion boundary suite --------------------
 * §4 step 3: a commit whose derived seq would be the reserved 0xFFFFFFFF
 * (max(valid seq) == 0xFFFFFFFE) is rejected BEFORE any write — blob fault
 * set, NVM_ERROR; NVM_ERASE is the only recovery. §5: boot does NOT fault a
 * VALID max-seq slot. The guard-path cases assert zero write_rows/erase_rows
 * calls through the counting rig (unchanged bytes alone cannot prove the
 * medium was never strobed), and the reserved-seq checks are
 * classification-scoped via arlo_nvm_slot_state — a record carrying the
 * reserved seq classifies INVALID (T5), so "every slot VALID-or-ERASED with
 * blob seq == 0xFFFFFFFE" proves no reserved-seq record exists, without a
 * raw byte scan (an erased all-0xFF header literally contains those bytes). */

/* Commit through the public API for the given blob (payload is the blob's
 * valid image: decoded-config source for config, §6 body for cal). */
static arlo_nvm_commit_result_t ex_commit(arlo_nvm_blob_id_t blob, const arlo_config_t *cfg,
                                          const uint8_t *cal_body) {
    if (blob == ARLO_NVM_BLOB_CONFIG) {
        return arlo_nvm_commit_config(&g_nvm, cfg);
    }
    (void)cfg;
    return arlo_nvm_commit_cal(&g_nvm, cal_body, ARLO_NVM_CAL_PAYLOAD);
}

/* Build the blob's valid payload (config: every value mid-range; cal: the
 * make_cal_body §6 body) plus the matching commit inputs. */
static void ex_payload(arlo_nvm_blob_id_t blob, uint8_t *payload, arlo_config_t *cfg,
                       uint8_t *cal_body) {
    if (blob == ARLO_NVM_BLOB_CONFIG) {
        unsigned i;
        config_variant(cfg, 0, 0.5f);
        for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
            put_f32(payload + i * 4U, cfg->values[i]);
        }
    } else {
        make_cal_body(cal_body);
        memcpy(payload, cal_body, ARLO_NVM_CAL_PAYLOAD);
    }
}

/* Plant slot A at seq_a and (if seq_b != 0) slot B at seq_b; both carry the
 * same valid payload. */
static void ex_plant(arlo_nvm_blob_id_t blob, const uint8_t *payload, uint32_t seq_a,
                     uint32_t seq_b) {
    uint8_t image[ARLO_NVM_SLOT_SIZE];
    uint32_t magic = blob == ARLO_NVM_BLOB_CONFIG ? ARLO_NVM_MAGIC_CONFIG : ARLO_NVM_MAGIC_CAL;
    uint16_t psize = blob == ARLO_NVM_BLOB_CONFIG ? ARLO_NVM_CONFIG_PAYLOAD : ARLO_NVM_CAL_PAYLOAD;
    uint16_t rows = blob == ARLO_NVM_BLOB_CONFIG ? CFG_ROWS : CAL_ROWS;
    build_slot(image, magic, ARLO_NVM_FMT_VERSION, psize, seq_a, payload);
    write_slot(blob, 0, image, rows);
    if (seq_b != 0U) {
        build_slot(image, magic, ARLO_NVM_FMT_VERSION, psize, seq_b, payload);
        write_slot(blob, 1, image, rows);
    }
}

/* Assert the blob region (both slots, 512 B) is byte-identical before/after
 * a rejected commit. */
static void ex_region(arlo_nvm_blob_id_t blob, uint8_t *buf) {
    file_read((uint16_t)((uint16_t)blob * 0x0200U), buf, 2U * ARLO_NVM_SLOT_SIZE);
}

/* Case 1 (positive boundary): slots {0xFFFFFFFD, erased} → the commit is
 * legal, lands on the erased slot with seq == 0xFFFFFFFE, and the boot that
 * follows loads it with no fault (§5 A7). The next commit then hits the §4
 * guard — proving the guard fires exactly at the boundary, not before. */
static void run_seq_exhaustion_positive(arlo_nvm_blob_id_t blob) {
    arlo_config_t cfg;
    uint8_t cal_body[ARLO_NVM_CAL_PAYLOAD];
    uint8_t payload[ARLO_NVM_CAL_PAYLOAD];
    ex_payload(blob, payload, &cfg, cal_body);
    ex_plant(blob, payload, 0xFFFFFFFDU, 0U);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, blob));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFDU, g_nvm.blob[blob].seq);
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, blob));
    /* Commit: derived seq 0xFFFFFFFE is NOT reserved → success. */
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, ex_commit(blob, &cfg, cal_body));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFEU, g_nvm.blob[blob].seq);
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, blob));
    TEST_ASSERT_EQUAL_INT((int)ARLO_NVM_SLOT_VALID, (int)arlo_nvm_slot_state(&g_nvm, blob, 1));
    /* Reboot: the max-seq VALID slot loads with no fault (§5 A7 decision). */
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, blob));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFEU, g_nvm.blob[blob].seq);
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, blob));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
    /* The very next commit is the exhausted one: rejected, zero writes. */
    g_write_calls = 0;
    g_erase_calls = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, ex_commit(blob, &cfg, cal_body));
    TEST_ASSERT_EQUAL_INT(0, (int)g_write_calls);
    TEST_ASSERT_EQUAL_INT(0, (int)g_erase_calls);
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, blob));
}

/* Cases 2–4 (rejection + reboot + single-valid): plant an exhausted pair
 * (seq_b = 0xFFFFFFFD, or 0 for the single-valid {0xFFFFFFFE, erased}
 * variant), then pin the full A7 contract:
 * - boot: blob VALID from the max-seq slot, NO fault (§5 A7 — the reboot
 *   case runs off this same planted medium);
 * - commit: NVM_ERROR + fault + nvm_error, ZERO write_rows/erase_rows calls,
 *   medium byte-identical, RAM image untouched, busy cleared (a repeat
 *   attempt returns NVM_ERROR, not BUSY);
 * - reboot: VALID, no fault, classification shows no reserved-seq record;
 * - next commit: rejected again, still zero writes (permanent lockout until
 *   NVM_ERASE — recovery itself is T13's scope). */
static void run_seq_exhaustion_reject(arlo_nvm_blob_id_t blob, uint32_t seq_b) {
    arlo_config_t cfg;
    uint8_t cal_body[ARLO_NVM_CAL_PAYLOAD];
    uint8_t payload[ARLO_NVM_CAL_PAYLOAD];
    uint8_t before[2 * ARLO_NVM_SLOT_SIZE], after[2 * ARLO_NVM_SLOT_SIZE];
    arlo_nvm_slot_state_t want_b = seq_b ? ARLO_NVM_SLOT_VALID : ARLO_NVM_SLOT_ERASED;
    ex_payload(blob, payload, &cfg, cal_body);
    ex_plant(blob, payload, 0xFFFFFFFEU, seq_b);
    /* §5 A7: boot loads the VALID max-seq slot and sets NO fault. */
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, blob));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFEU, g_nvm.blob[blob].seq);
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, blob));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
    ex_region(blob, before);
    /* Rejection: NVM_ERROR + fault, medium untouched, zero strobes. */
    g_write_calls = 0;
    g_erase_calls = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, ex_commit(blob, &cfg, cal_body));
    TEST_ASSERT_EQUAL_INT(0, (int)g_write_calls); /* §4 step 3 A7: before any write */
    TEST_ASSERT_EQUAL_INT(0, (int)g_erase_calls);
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, blob));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    ex_region(blob, after);
    TEST_ASSERT_EQUAL_MEMORY(before, after, sizeof before);
    if (blob == ARLO_NVM_BLOB_CONFIG) {
        config_assert_eq(&cfg, arlo_nvm_config_image(&g_nvm)); /* RAM image untouched */
    } else {
        TEST_ASSERT_EQUAL_MEMORY(cal_body, arlo_nvm_cal_image(&g_nvm), ARLO_NVM_CAL_PAYLOAD);
    }
    /* busy cleared on the guard's return path: a repeat attempt is rejected
     * on the seq check, not as a mid-save BUSY. */
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, ex_commit(blob, &cfg, cal_body));
    TEST_ASSERT_EQUAL_INT(0, (int)g_write_calls);
    /* Reboot (§5 A7): VALID from the max-seq slot, no boot fault. The
     * classification is the reserved-seq check: a record with seq
     * 0xFFFFFFFF classifies INVALID (T5), so slot A VALID + slot B as
     * planted + blob seq 0xFFFFFFFE proves the medium carries no
     * reserved-seq record — no raw byte scan (an erased header literally
     * contains 0xFF bytes). */
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, blob));
    TEST_ASSERT_EQUAL_INT((int)ARLO_NVM_SLOT_VALID, (int)arlo_nvm_slot_state(&g_nvm, blob, 0));
    TEST_ASSERT_EQUAL_INT((int)want_b, (int)arlo_nvm_slot_state(&g_nvm, blob, 1));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFEU, g_nvm.blob[blob].seq);
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, blob));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
    if (blob == ARLO_NVM_BLOB_CONFIG) {
        config_assert_eq(&cfg, arlo_nvm_config_image(&g_nvm));
    } else {
        TEST_ASSERT_EQUAL_MEMORY(cal_body, arlo_nvm_cal_image(&g_nvm), ARLO_NVM_CAL_PAYLOAD);
    }
    /* Next commit: still rejected, still zero writes (only NVM_ERASE
     * recovers — the exhaustion-set fault cannot be commit-cleared). */
    g_write_calls = 0;
    g_erase_calls = 0;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, ex_commit(blob, &cfg, cal_body));
    TEST_ASSERT_EQUAL_INT(0, (int)g_write_calls);
    TEST_ASSERT_EQUAL_INT(0, (int)g_erase_calls);
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, blob));
}

/* Case 1, config blob. */
void test_t20_seq_exhaustion_positive_boundary_config(void) {
    run_seq_exhaustion_positive(ARLO_NVM_BLOB_CONFIG);
}

/* Case 1, cal blob. */
void test_t20_seq_exhaustion_positive_boundary_cal(void) {
    run_seq_exhaustion_positive(ARLO_NVM_BLOB_CAL);
}

/* Cases 2+3, config blob: {0xFFFFFFFE, 0xFFFFFFFD} reject + reboot + re-reject. */
void test_t20_seq_exhaustion_rejects_before_write_config(void) {
    run_seq_exhaustion_reject(ARLO_NVM_BLOB_CONFIG, 0xFFFFFFFDU);
}

/* Cases 2+3, cal blob. */
void test_t20_seq_exhaustion_rejects_before_write_cal(void) {
    run_seq_exhaustion_reject(ARLO_NVM_BLOB_CAL, 0xFFFFFFFDU);
}

/* Case 4, config blob: single-valid {0xFFFFFFFE, erased}. */
void test_t20_seq_exhaustion_single_valid_slot_config(void) {
    run_seq_exhaustion_reject(ARLO_NVM_BLOB_CONFIG, 0U);
}

/* Case 4, cal blob: single-valid {0xFFFFFFFE, erased}. */
void test_t20_seq_exhaustion_single_valid_slot_cal(void) {
    run_seq_exhaustion_reject(ARLO_NVM_BLOB_CAL, 0U);
}

/* ---- erase-aware flash-semantics ops mock (adapter-contract illustration) --
 * A flash model whose rows track programmed-vs-erased state and whose
 * write_rows implements the port contract's blocking erase+program
 * (ports/nvm.h, A3 durability wording): every row write first returns the
 * row to the 0x00 erased state, then programs it, so the result is exactly
 * the intended bytes regardless of prior contents — a program-only adapter
 * would leave residue bits from the previous row image. Running the core
 * against it proves contract consistency (the commit never relies on
 * residual bits when a ping-pong slot is reprogrammed, and a true
 * write_rows is read-back-durable), NOT hardware behavior: real
 * erase/program effect, timing, and endurance are F4 on-target evidence
 * (plan §5 layer 3). */
#define FLASH_SIZE 2048U
#define FLASH_ROWS (FLASH_SIZE / ROW_BYTES)
static uint8_t g_flash[FLASH_SIZE];
static uint8_t g_flash_prog[FLASH_ROWS]; /* 1 = row programmed, 0 = erased */

static void flash_reset(void) {
    memset(g_flash, 0, sizeof g_flash); /* PSoC 5LP erased state is 0x00 */
    memset(g_flash_prog, 0, sizeof g_flash_prog);
}

static bool flash_row_ok(uint16_t off, uint16_t n_rows, const uint8_t *buf) {
    return buf != NULL && (off % ROW_BYTES) == 0U &&
           (size_t)off + (size_t)n_rows * ROW_BYTES <= FLASH_SIZE;
}

static bool flash_read(void *user, uint16_t off, uint8_t *buf, uint16_t len) {
    (void)user;
    if (buf == NULL || (size_t)off + len > FLASH_SIZE) {
        return false;
    }
    memcpy(buf, g_flash + off, len);
    return true;
}

static bool flash_write_rows(void *user, uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    unsigned i;
    (void)user;
    if (!flash_row_ok(off, n_rows, buf)) {
        return false;
    }
    memset(g_flash + off, 0, (size_t)n_rows * ROW_BYTES);   /* erase   */
    memcpy(g_flash + off, buf, (size_t)n_rows * ROW_BYTES); /* program */
    for (i = 0; i < n_rows; i++) {
        g_flash_prog[off / ROW_BYTES + i] = 1U;
    }
    return true;
}

static bool flash_erase_rows(void *user, uint16_t off, uint16_t n_rows) {
    unsigned i;
    (void)user;
    if (!flash_row_ok(off, n_rows, (const uint8_t *)g_flash)) {
        return false;
    }
    memset(g_flash + off, 0, (size_t)n_rows * ROW_BYTES);
    for (i = 0; i < n_rows; i++) {
        g_flash_prog[off / ROW_BYTES + i] = 0U;
    }
    return true;
}

static const arlo_nvm_ops_t k_flash_ops = {
    flash_read, flash_write_rows, flash_erase_rows, NULL, NULL, NULL, NULL, NULL};

void test_erase_aware_flash_contract(void) {
    arlo_config_t cfg, v3;
    uint8_t row_a[ROW_BYTES], row_b[ROW_BYTES], out[ROW_BYTES];
    unsigned i;
    for (i = 0; i < ROW_BYTES; i++) {
        row_a[i] = 0xAAU;
        row_b[i] = 0x0FU;
    }
    flash_reset();
    /* Mock fidelity: reprogramming a programmed row yields exactly the new
     * bytes (erase+program per contract). A program-only model would AND
     * 0xAA with 0x0F and leave residue. */
    TEST_ASSERT_TRUE(flash_write_rows(NULL, 0x0400U, row_a, 1U));
    TEST_ASSERT_TRUE(flash_write_rows(NULL, 0x0400U, row_b, 1U));
    TEST_ASSERT_TRUE(flash_read(NULL, 0x0400U, out, ROW_BYTES));
    TEST_ASSERT_EQUAL_MEMORY(row_b, out, ROW_BYTES);
    /* Three commits ping-pong: v3 reprograms slot A's already-programmed
     * rows; every step-5 read-back verify runs against the flash model. */
    arlo_nvm_init(&g_nvm, &k_flash_ops);
    arlo_nvm_boot(&g_nvm);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.25f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg)); /* v1 → A */
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.50f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg)); /* v2 → B */
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.75f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &cfg)); /* v3 → A */
    v3 = cfg;
    for (i = 0; i < CFG_ROWS; i++) {
        TEST_ASSERT_EQUAL_UINT8(1U, g_flash_prog[i]); /* slot A fully programmed */
    }
    /* A3 durability wording: after write_rows returned true the read-back
     * reflected the completed operation — a reboot over the same medium
     * loads v3 exactly, no residue, no fault. */
    arlo_nvm_init(&g_nvm, &k_flash_ops);
    arlo_nvm_boot(&g_nvm);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    config_assert_eq(&v3, arlo_nvm_config_image(&g_nvm));
}

/* ---- commit-target contract ("nvm" DBC label 10) --------------------------
 * commit_blob must never target the only VALID copy of a blob (§4 step 2).
 * The step-2 selection is correct by construction and the violating state
 * cannot be produced through the medium (that is the contract's whole
 * point), so the violation triples are driven straight into the pure
 * selection-check helper — visible here through the TU-include above —
 * and a clean case proves normal commits never fire the handler. The
 * handler is unarmed everywhere else, so every other test in this suite
 * already fails the binary if any commit fires the contract. */
static void expect_target_contract_fault(arlo_nvm_slot_state_t s0, arlo_nvm_slot_state_t s1,
                                         uint8_t target) {
    if (arlo_dbc_test_arm() == 0) {
        check_commit_target(s0, s1, target);
    }
    arlo_dbc_test_disarm();
    TEST_ASSERT_EQUAL_STRING("nvm", arlo_dbc_test_fault.module);
    arlo_dbc_test_expect((int)DBC_KIND_REQUIRE, 10U);
    arlo_dbc_test_reset();
}

/* The exact violation — the only VALID slot is the target — and its mirror
 * on slot 1. ERASED and INVALID both count as "not the VALID copy". */
void test_target_contract_only_valid_slot_faults(void) {
    expect_target_contract_fault(ARLO_NVM_SLOT_VALID, ARLO_NVM_SLOT_INVALID, 0U);
    expect_target_contract_fault(ARLO_NVM_SLOT_VALID, ARLO_NVM_SLOT_ERASED, 0U);
    expect_target_contract_fault(ARLO_NVM_SLOT_INVALID, ARLO_NVM_SLOT_VALID, 1U);
    expect_target_contract_fault(ARLO_NVM_SLOT_ERASED, ARLO_NVM_SLOT_VALID, 1U);
}

/* Every legal (slot0, slot1, target) triple: with exactly one VALID slot
 * the target is the other one; with both VALID (lower-seq rule) or neither
 * VALID any target is legal — the contract guards only the single-VALID
 * case, and corrupt/invalid stored data stays a handled error, never a
 * contract violation. */
void test_target_contract_legal_combinations_raise_no_fault(void) {
    static const struct {
        arlo_nvm_slot_state_t s0, s1;
        uint8_t target;
    } legal[] = {
        {ARLO_NVM_SLOT_VALID, ARLO_NVM_SLOT_INVALID, 1U},
        {ARLO_NVM_SLOT_VALID, ARLO_NVM_SLOT_ERASED, 1U},
        {ARLO_NVM_SLOT_INVALID, ARLO_NVM_SLOT_VALID, 0U},
        {ARLO_NVM_SLOT_ERASED, ARLO_NVM_SLOT_VALID, 0U},
        {ARLO_NVM_SLOT_VALID, ARLO_NVM_SLOT_VALID, 0U},
        {ARLO_NVM_SLOT_VALID, ARLO_NVM_SLOT_VALID, 1U},
        {ARLO_NVM_SLOT_ERASED, ARLO_NVM_SLOT_ERASED, 0U},
        {ARLO_NVM_SLOT_ERASED, ARLO_NVM_SLOT_ERASED, 1U},
        {ARLO_NVM_SLOT_INVALID, ARLO_NVM_SLOT_INVALID, 0U},
        {ARLO_NVM_SLOT_INVALID, ARLO_NVM_SLOT_ERASED, 1U},
    };
    unsigned i;
    for (i = 0; i < sizeof legal / sizeof legal[0]; i++) {
        if (arlo_dbc_test_arm() == 0) {
            check_commit_target(legal[i].s0, legal[i].s1, legal[i].target);
        }
        arlo_dbc_test_disarm();
        arlo_dbc_test_expect_none();
        arlo_dbc_test_reset();
    }
}

/* End-to-end: a first commit from FACTORY (both slots ERASED) and a second
 * over one VALID slot run with the handler armed and raise nothing — the
 * contract holds on the real selection path, and it is checked before any
 * row write, so a violation could never have destroyed the medium. */
void test_commits_never_fire_target_contract(void) {
    arlo_config_t cfg;
    arlo_nvm_commit_result_t r = ARLO_NVM_COMMIT_NVM_ERROR;
    boot_core();
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.25f);
    if (arlo_dbc_test_arm() == 0) {
        r = arlo_nvm_commit_config(&g_nvm, &cfg); /* first commit: both ERASED */
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, r);
    config_variant(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.75f);
    r = ARLO_NVM_COMMIT_NVM_ERROR;
    if (arlo_dbc_test_arm() == 0) {
        r = arlo_nvm_commit_config(&g_nvm, &cfg); /* one VALID slot: targets the other */
    }
    arlo_dbc_test_disarm();
    arlo_dbc_test_expect_none();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, r);
}

/* ---- main ------------------------------------------------------------------- */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UnityBegin("test/test_nvram.c");
    RUN_CASE(test_t1_factory_boot);
    RUN_CASE(test_t2_save_reboot_seq);
    RUN_CASE(test_t3_one_slot_corrupt_other_wins);
    RUN_CASE(test_t4_both_corrupt_defaults_fault_nack);
    RUN_CASE(test_t5_header_tampering_invalid);
    RUN_CASE(test_t6_seq_tiebreak);
    RUN_CASE(test_t7_torn_config_writes);
    RUN_CASE(test_t7_torn_cal_writes);
    RUN_CASE(test_t9_verify_window_corruption);
    RUN_CASE(test_t10_reentrant_commit_busy);
    RUN_CASE(test_t11_cal_fault_and_clear);
    RUN_CASE(test_t11_pid_gate_opens_on_good_save);
    RUN_CASE(test_t12_cfg_load_matrix);
    RUN_CASE(test_t10_cfg_save_busy_on_wire);
    RUN_CASE(test_cfg_save_load_magic_gate);
    RUN_CASE(test_t12_cfg_load_matrix_on_wire);
    RUN_CASE(test_t13_erase_all);
    RUN_CASE(test_feed_hook_erase_all_rows);
    RUN_CASE(test_feed_hook_commit_rows);
    RUN_CASE(test_feed_hook_failed_row_no_feed);
    RUN_CASE(test_feed_hook_null_ops_ok);
    RUN_CASE(test_t15_file_policy);
    RUN_CASE(test_t17_out_of_bounds_values_invalid);
    RUN_CASE(test_a_noop_write_stale_valid_rejected);
    RUN_CASE(test_b_selfconsistent_slot_rejected_by_header_compare);
    RUN_CASE(test_c_crc_collision_payload_substitution);
    RUN_CASE(test_d1_header_read_failure_aborts_commit);
    RUN_CASE(test_d2_payload_read_failure_aborts_commit);
    RUN_CASE(test_t20_seq_exhaustion_positive_boundary_config);
    RUN_CASE(test_t20_seq_exhaustion_positive_boundary_cal);
    RUN_CASE(test_t20_seq_exhaustion_rejects_before_write_config);
    RUN_CASE(test_t20_seq_exhaustion_rejects_before_write_cal);
    RUN_CASE(test_t20_seq_exhaustion_single_valid_slot_config);
    RUN_CASE(test_t20_seq_exhaustion_single_valid_slot_cal);
    RUN_CASE(test_erase_aware_flash_contract);
    RUN_CASE(test_target_contract_only_valid_slot_faults);
    RUN_CASE(test_target_contract_legal_combinations_raise_no_fault);
    RUN_CASE(test_commits_never_fire_target_contract);
    return UnityEnd();
}
