/* test_nvm_boot.c — Unity tests for boot classification read-failure
 * reporting (nvram-blob-v0 §5 Amendment A6, ADR-0037; bead arlobot-54n.10).
 *
 * A failed slot classification read (header row or payload) alongside a
 * VALID sibling must surface via the blob fault / STATUS.nvm_error instead
 * of being silently swallowed: the readable slot still loads (robot stays
 * usable), the failed slot is reported INVALID (no READ_ERROR state), and
 * the fault is set. The commit path (A4 abort, A3 verify) is exercised in
 * test_nvram.c; this suite pins the boot-side behavior only.
 *
 * The rig is a RAM medium with a one-shot read-failure knob (fail the Nth
 * read at one offset), so failures land on exactly one read of one slot:
 * N=1 hits a classification read, N=2 hits the post-classification image
 * load of the same payload (arlobot-thlj.7: a slot that classified VALID
 * whose image-load read fails is demoted — never VALID with defaults in
 * RAM — falls back to the VALID sibling, and faults). Whether real PSoC
 * reads can fail stays unverified (adapter pending, F2); the guard is
 * defensive against the port's bool contract.
 *
 * The second half of the suite pins the ADR-0031 inter-row watchdog feed
 * contract on the PRODUCTION DEFAULT composition (arlobot-thlj.2): init
 * with ops == NULL binds nvmcore's default_ops onto the ports/nvm.h
 * globals below, so the fake port doubles as the linked adapter and an
 * ordered row/feed event log proves the core feeds after every successful
 * row of a full erase and a commit — and never after a failed row, before
 * the first row, or inside a row operation.
 */
#include <string.h>

#include "caltab.h"
#include "config.h"
#include "nvm.h"
#include "nvmcore.h"
#include "unity.h"

/* Region map (§2): config blob at 0x0000, cal at 0x0200; 256 B slots. */
#define MED_BYTES 0x400U
#define CFG_SLOT0 0x000U
#define CFG_SLOT1 0x100U
#define CAL_SLOT0 0x200U
#define HDR_BYTES 16U
#define ROW_BYTES 16U
#define NO_FAIL 0xFFFFU

static arlo_nvm_t g_nvm;
static uint8_t g_med[MED_BYTES];

/* ---- one-shot failure knobs (reset by rig_reset) --------------------------
 * Read knob: the Nth read at `off` fails exactly once. nth = 1 is the
 * slot's classification read at that offset; nth = 2 lands on the
 * post-classification image-load read of the same payload (the read that
 * fills the RAM image after classification already succeeded). A second
 * independent knob lets one boot fail both slots' load reads. */
static uint16_t g_fail_off; /* reads starting at this offset fail once */
static int g_fail_armed;
static int g_fail_nth;       /* fail on the Nth read at g_fail_off (1 = first) */
static int g_fail_seen;      /* reads seen at g_fail_off while armed */
static uint16_t g_fail2_off; /* second knob: same semantics */
static int g_fail2_armed;
static int g_fail2_nth;
static int g_fail2_seen;
static uint16_t g_fail_write_off; /* default-port: write_rows at this off fails once */
static uint16_t g_fail_erase_off; /* default-port: erase_rows at this off fails once */
static int g_fail_write_armed;
static int g_fail_erase_armed;

/* ---- ordered row/feed event log (default-port rig) ------------------------
 * 'W' = nvm_write_rows call, 'E' = nvm_erase_rows call, 'F' = nvm_wdt_feed.
 * Row events record the requested byte offset; feed events use -1. The log
 * pins the exact interleave of row operations and watchdog feeds. */
#define EVT_CAP 256U
static struct {
    char kind;
    int off;
} g_evt[EVT_CAP];
static size_t g_nevt;
static int g_feed_count;

static void evt_push(char kind, int off) {
    TEST_ASSERT_TRUE_MESSAGE(g_nevt < EVT_CAP, "event log overflow");
    g_evt[g_nevt].kind = kind;
    g_evt[g_nevt].off = off;
    g_nevt++;
}

static void rig_reset(void) {
    g_fail_off = NO_FAIL;
    g_fail_armed = 0;
    g_fail_nth = 1;
    g_fail_seen = 0;
    g_fail2_off = NO_FAIL;
    g_fail2_armed = 0;
    g_fail2_nth = 1;
    g_fail2_seen = 0;
    g_fail_write_off = NO_FAIL;
    g_fail_write_armed = 0;
    g_fail_erase_off = NO_FAIL;
    g_fail_erase_armed = 0;
    g_nevt = 0;
    g_feed_count = 0;
}

/* ---- ops rig over the RAM medium ------------------------------------------ */
static bool rig_read(void *user, uint16_t off, uint8_t *buf, uint16_t len) {
    (void)user;
    TEST_ASSERT_TRUE_MESSAGE((size_t)off + len <= MED_BYTES, "read past medium");
    if (g_fail_armed && off == g_fail_off) {
        if (++g_fail_seen >= g_fail_nth) {
            g_fail_armed = 0; /* one-shot: only the armed read sees it */
            return false;
        }
    }
    if (g_fail2_armed && off == g_fail2_off) {
        if (++g_fail2_seen >= g_fail2_nth) {
            g_fail2_armed = 0;
            return false;
        }
    }
    memcpy(buf, g_med + off, len);
    return true;
}

static bool rig_write(void *user, uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    (void)user;
    TEST_ASSERT_TRUE_MESSAGE((size_t)off + (size_t)n_rows * ROW_BYTES <= MED_BYTES,
                             "write past medium");
    memcpy(g_med + off, buf, (size_t)n_rows * ROW_BYTES);
    return true;
}

static bool rig_erase(void *user, uint16_t off, uint16_t n_rows) {
    (void)user;
    TEST_ASSERT_TRUE_MESSAGE((size_t)off + (size_t)n_rows * ROW_BYTES <= MED_BYTES,
                             "erase past medium");
    memset(g_med + off, 0x00, (size_t)n_rows * ROW_BYTES); /* PSoC erased = 0x00 */
    return true;
}

static const arlo_nvm_ops_t k_ops = {rig_read, rig_write, rig_erase, NULL, NULL, NULL, NULL, NULL};

/* ---- default-port rig: the ports/nvm.h globals ----------------------------
 * arlo_nvm_init with ops == NULL binds nvmcore's default_ops onto these
 * globals — the production PSoC composition (psoc_main.c passes
 * cfg.nvm_ops = NULL). The rig serves the same RAM medium as k_ops and
 * logs every row call and feed in order. The row-op fakes NEVER call
 * nvm_wdt_feed themselves (the guard assertion proves it): only the core's
 * inter-row feed hook may append an 'F' event. */
bool nvm_read(uint16_t off, uint8_t *buf, uint16_t len) {
    if ((uint32_t)off + len > MED_BYTES) {
        return false;
    }
    memcpy(buf, g_med + off, len);
    return true;
}

bool nvm_write_rows(uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    const int feeds_before = g_feed_count;
    if ((uint32_t)off + (uint32_t)n_rows * ROW_BYTES > MED_BYTES) {
        return false;
    }
    evt_push('W', (int)off); /* records the attempt, incl. injected failures */
    if (g_fail_write_armed && off == g_fail_write_off) {
        g_fail_write_armed = 0;
        TEST_ASSERT_EQUAL_INT_MESSAGE(feeds_before, g_feed_count, "row op must not feed");
        return false;
    }
    memcpy(g_med + off, buf, (size_t)n_rows * ROW_BYTES);
    TEST_ASSERT_EQUAL_INT_MESSAGE(feeds_before, g_feed_count, "row op must not feed");
    return true;
}

bool nvm_erase_rows(uint16_t off, uint16_t n_rows) {
    const int feeds_before = g_feed_count;
    if ((uint32_t)off + (uint32_t)n_rows * ROW_BYTES > MED_BYTES) {
        return false;
    }
    evt_push('E', (int)off);
    if (g_fail_erase_armed && off == g_fail_erase_off) {
        g_fail_erase_armed = 0;
        TEST_ASSERT_EQUAL_INT_MESSAGE(feeds_before, g_feed_count, "row op must not feed");
        return false;
    }
    memset(g_med + off, 0x00, (size_t)n_rows * ROW_BYTES); /* PSoC erased = 0x00 */
    TEST_ASSERT_EQUAL_INT_MESSAGE(feeds_before, g_feed_count, "row op must not feed");
    return true;
}

/* The linked adapter's watchdog reload (ports/nvm.h): the core's default
 * binding calls it between rows; every call is logged so the suite can pin
 * the feed placement exactly. */
void nvm_wdt_feed(void) {
    g_feed_count++;
    evt_push('F', -1);
}

/* ports/fault.h low-voltage port (arlobot-thlj.3): reached only through
 * nvmcore's default-ops inter-row poll; this suite never arms a low-
 * voltage event, so the latch reads false (link-closure stub). */
bool fault_lvd_event(void) {
    return false;
}

void setUp(void) {
    memset(g_med, 0x00, sizeof g_med); /* factory medium (§3.1 A1: erased 0x00) */
    rig_reset();
}

void tearDown(void) {}

/* Boot a fresh core view over the current medium contents. */
static void boot_core(void) {
    rig_reset();
    arlo_nvm_init(&g_nvm, &k_ops);
    arlo_nvm_boot(&g_nvm);
}

/* Reboot with the Nth read at `fail_off` failing (models a degraded
 * medium hit exactly once at a chosen read: nth = 1 is the slot's
 * classification read at that offset, nth = 2 the post-classification
 * image-load read of the same payload). */
static void boot_core_fail_nth_read_at(uint16_t fail_off, int nth) {
    rig_reset();
    arlo_nvm_init(&g_nvm, &k_ops);
    g_fail_off = fail_off;
    g_fail_nth = nth;
    g_fail_armed = 1;
    arlo_nvm_boot(&g_nvm);
}

/* Reboot with the first read at `fail_off` failing (models a degraded
 * medium during boot classification only; later ops work again). */
static void boot_core_fail_read_at(uint16_t fail_off) {
    boot_core_fail_nth_read_at(fail_off, 1);
}

/* Reboot with the Nth read at each of two offsets failing: lets one boot
 * fail both slots' image-load reads (the fallback load after the first
 * demotion reads the sibling's payload at the other offset). */
static void boot_core_fail_nth_reads_at(uint16_t off1, int nth1, uint16_t off2, int nth2) {
    rig_reset();
    arlo_nvm_init(&g_nvm, &k_ops);
    g_fail_off = off1;
    g_fail_nth = nth1;
    g_fail_armed = 1;
    g_fail2_off = off2;
    g_fail2_nth = nth2;
    g_fail2_armed = 1;
    arlo_nvm_boot(&g_nvm);
}

/* ---- helpers --------------------------------------------------------------- */

/* Config payload with every value at `frac` between its ROM min and max
 * (inclusive → always inside bounds), except key `key` at `key_frac` —
 * same pattern as test_nvram.c so distinct saves are distinguishable. */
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

/* Save two distinct configs across reboots → both config slots VALID:
 * slot 0 seq 1 (variant a), slot 1 seq 2 (variant b). */
static void save_two_configs(arlo_config_t *a, arlo_config_t *b) {
    config_variant(a, ARLO_CFG_PID_KP_L, 0.25f);
    config_variant(b, ARLO_CFG_PID_KP_L, 0.75f);
    boot_core(); /* factory boot so commits start from a booted core */
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, a));
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, b));
}

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

/* A valid §6 cal body (n=2 per side, strictly increasing pwm in range),
 * same construction as test_nvram.c, so a commit lands a VALID cal slot. */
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

/* ---- A6: boot classification read failure → fault, not swallow ------------ */

/* Header read of the lower-seq VALID slot fails; the sibling is VALID.
 * §5 A6: sibling image loads, failed slot reported INVALID, fault set. */
void test_boot_header_read_fail_sibling_valid_faults(void) {
    arlo_config_t a, b;
    save_two_configs(&a, &b);

    boot_core_fail_read_at(CFG_SLOT0); /* slot 0 header read fails at boot */

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_VALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    /* readable slot (seq 2, variant b) still loaded — state selection unchanged */
    config_assert_eq(arlo_nvm_config_image(&g_nvm), &b);
}

/* Payload read of the higher-seq VALID slot fails; the sibling is VALID.
 * Both read arms count (A6 mirrors A4): same outcome, lower-seq slot loads. */
void test_boot_payload_read_fail_sibling_valid_faults(void) {
    arlo_config_t a, b;
    save_two_configs(&a, &b);

    boot_core_fail_read_at((uint16_t)(CFG_SLOT1 + HDR_BYTES)); /* slot 1 payload */

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_VALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    /* readable slot (seq 1, variant a) still loaded */
    config_assert_eq(arlo_nvm_config_image(&g_nvm), &a);
}

/* Read failure with the sibling ERASED (single save): no VALID slot remains
 * → INVALID branch, defaults + fault (pre-A6 behavior, pinned). */
void test_boot_read_fail_sibling_erased_invalid(void) {
    arlo_config_t a;
    config_variant(&a, ARLO_CFG_PID_KP_L, 0.25f);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &a));

    boot_core_fail_read_at(CFG_SLOT0);

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_INVALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
}

/* The fault is per blob (§5): a config read failure leaves the untouched
 * cal blob FACTORY and fault-free. */
void test_boot_read_fail_scoped_to_one_blob(void) {
    arlo_config_t a, b;
    save_two_configs(&a, &b);

    boot_core_fail_read_at(CFG_SLOT0);

    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
}

/* ---- post-classification image-load read failure (arlobot-thlj.7) ---------
 * classify_slot reads header+payload and classifies a slot VALID; the RAM
 * image is then filled by a SECOND payload read (load_slot_image). If that
 * read fails the slot must NOT stay VALID with defaults in the RAM image
 * ("VALID or nothing", §5): the slot is demoted, the failure surfaces like
 * a classification read failure (A6-style fault), and the VALID sibling is
 * loaded instead when there is one. */

/* Config slot 0 VALID (sibling ERASED), its load read fails: blob INVALID
 * + fault, defaults sit in RAM but are never exposed as the saved image
 * (CFG_LOAD NACKs, running config untouched). */
void test_boot_config_load_read_fail_invalid_not_saved(void) {
    arlo_config_t a, defaults, live;
    config_variant(&a, ARLO_CFG_PID_KP_L, 0.25f);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &a));

    /* 1st read at slot 0 payload = classification (succeeds), 2nd = the
     * image load (fails). */
    boot_core_fail_nth_read_at((uint16_t)(CFG_SLOT0 + HDR_BYTES), 2);

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_INVALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    /* RAM image holds ROM defaults, not the saved config… */
    arlo_config_init(&defaults);
    config_assert_eq(arlo_nvm_config_image(&g_nvm), &defaults);
    /* …and CFG_LOAD refuses to expose anything as the saved image (§10):
     * INVALID → NACK(NVM_ERROR), live config untouched. */
    arlo_config_init(&live);
    config_variant(&live, ARLO_CFG_PID_KP_L, 0.9f);
    arlo_config_t live_before = live;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_LOAD_NVM_ERROR, arlo_nvm_cfg_load(&g_nvm, &live));
    config_assert_eq(&live, &live_before);
}

/* Cal slot 0 VALID (sibling ERASED), its load read fails: cal blob
 * INVALID + fault, and HELLO caps bit1 (cal_tables_present) must not
 * claim a table that never loaded. */
void test_boot_cal_load_read_fail_invalid_no_tables(void) {
    uint8_t body[ARLO_NVM_CAL_PAYLOAD];
    make_cal_body(body);
    boot_core();
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_cal(&g_nvm, body, sizeof body));

    boot_core_fail_nth_read_at((uint16_t)(CAL_SLOT0 + HDR_BYTES), 2);

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_INVALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID, arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CAL, 0));
    TEST_ASSERT_FALSE(arlo_nvm_cal_tables_present(&g_nvm));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    /* identity fallback in RAM (§6), not the unreadable table */
    for (uint16_t i = 0; i < ARLO_NVM_CAL_PAYLOAD; i++) {
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(0x00, arlo_nvm_cal_image(&g_nvm)[i], "cal fallback byte");
    }
}

/* Both config slots VALID, the higher-seq slot's load read fails: that
 * slot is demoted, the VALID sibling's image and seq load instead (robot
 * stays usable), and the fault surfaces the degraded medium (A6-style). */
void test_boot_load_read_fail_falls_back_to_sibling(void) {
    arlo_config_t a, b, c;
    save_two_configs(&a, &b);
    /* Third save rewrites the lower-seq slot (§4 step 2): slot 0 ends up
     * seq 3 (variant c), slot 1 seq 2 (variant b) — boot prefers slot 0. */
    boot_core();
    config_variant(&c, ARLO_CFG_PID_KP_L, 0.5f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &c));

    boot_core_fail_nth_read_at((uint16_t)(CFG_SLOT0 + HDR_BYTES), 2);

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_VALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    /* blob state comes from the slot actually loaded: seq 2, variant b */
    TEST_ASSERT_EQUAL_UINT32(2U, g_nvm.blob[ARLO_NVM_BLOB_CONFIG].seq);
    config_assert_eq(arlo_nvm_config_image(&g_nvm), &b);
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
}

/* Both config slots VALID, both load reads fail (first load, then the
 * fallback load of the sibling): no readable image remains → INVALID
 * branch — defaults in RAM, fault set, CFG_LOAD refuses. */
void test_boot_both_load_reads_fail_invalid(void) {
    arlo_config_t a, b, defaults, live;
    save_two_configs(&a, &b);

    /* best = slot 1 (seq 2): its load read fails (2nd read at slot 1
     * payload), then the slot-0 fallback load read fails (2nd read at
     * slot 0 payload). */
    boot_core_fail_nth_reads_at((uint16_t)(CFG_SLOT1 + HDR_BYTES), 2,
                                (uint16_t)(CFG_SLOT0 + HDR_BYTES), 2);

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_INVALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_INVALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_TRUE(arlo_nvm_nvm_error(&g_nvm));
    arlo_config_init(&defaults);
    config_assert_eq(arlo_nvm_config_image(&g_nvm), &defaults);
    arlo_config_init(&live);
    config_variant(&live, ARLO_CFG_PID_KP_L, 0.9f);
    arlo_config_t live_before = live;
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_LOAD_NVM_ERROR, arlo_nvm_cfg_load(&g_nvm, &live));
    config_assert_eq(&live, &live_before);
}

/* ---- unchanged baselines: normal boots stay fault-free --------------------- */

/* Two VALID slots, no read failure: VALID, highest seq loaded, no fault. */
void test_boot_two_valid_no_fault(void) {
    arlo_config_t a, b;
    save_two_configs(&a, &b);

    boot_core();

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_VALID, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_VALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 0));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_SLOT_VALID,
                          arlo_nvm_slot_state(&g_nvm, ARLO_NVM_BLOB_CONFIG, 1));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
    config_assert_eq(arlo_nvm_config_image(&g_nvm), &b);
}

/* Fresh medium: both blobs FACTORY, defaults, no fault (§5, §6). */
void test_boot_factory_no_fault(void) {
    boot_core();

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_BLOB_FACTORY, arlo_nvm_blob_state(&g_nvm, ARLO_NVM_BLOB_CAL));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
}

/* A good commit after a faulted boot clears the fault (§5 lifecycle): the
 * read failure was transient, the retry verifies byte-exact (A3). */
void test_fault_cleared_by_good_commit(void) {
    arlo_config_t a, b, c;
    save_two_configs(&a, &b);

    boot_core_fail_read_at(CFG_SLOT0);
    TEST_ASSERT_TRUE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));

    config_variant(&c, ARLO_CFG_PID_KP_L, 0.5f);
    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &c));
    TEST_ASSERT_FALSE(arlo_nvm_blob_fault(&g_nvm, ARLO_NVM_BLOB_CONFIG));
    TEST_ASSERT_FALSE(arlo_nvm_nvm_error(&g_nvm));
}

/* ---- default-ops composition: inter-row WDT feed (arlobot-thlj.2) ---------
 * Production PSoC composes with cfg.nvm_ops = NULL, so the core's row
 * loops run on default_ops: read/write/erase bound to the ports/nvm.h
 * globals above and feed bound to nvm_wdt_feed. The contract (nvmcore.h,
 * ADR-0031): a feed after every successfully completed row — never after
 * a failed row, never before the first row, never inside a row op. */

/* Boot a fresh core view over the default (ports/nvm.h) composition. */
static void boot_core_default(void) {
    rig_reset();
    arlo_nvm_init(&g_nvm, NULL);
    arlo_nvm_boot(&g_nvm);
}

/* Pin the exact alternating row/feed log: n_rows row events of `kind`,
 * starting at `base`, each immediately followed by one feed — so the log
 * is exactly 2*n_rows long (nothing before the first row, nothing after
 * the last feed) and the feed count matches. */
static void assert_row_feed_pattern(size_t n_rows, char kind, uint16_t base) {
    size_t i;
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U * (unsigned)n_rows, (unsigned)g_nevt, "event log length");
    for (i = 0; i < n_rows; i++) {
        TEST_ASSERT_EQUAL_CHAR_MESSAGE(kind, g_evt[2 * i].kind, "row event kind");
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)(base + (uint16_t)(i * ROW_BYTES)), g_evt[2 * i].off,
                                      "row offset");
        TEST_ASSERT_EQUAL_CHAR_MESSAGE('F', g_evt[2 * i + 1].kind, "feed after each row");
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)n_rows, g_feed_count, "one feed per row");
}

/* Full NVM_ERASE (64 rows, one erase_rows call each): a feed after every
 * row bounds the inter-feed gap to one row (≤ 20 ms ≪ 200 ms WDT window).
 * Before the fix default_ops.feed was NULL → zero feeds over the whole
 * erase (the regression this bead pins). */
void test_default_ops_erase_all_feeds_after_every_row(void) {
    boot_core_default();

    TEST_ASSERT_TRUE(arlo_nvm_erase_all(&g_nvm));

    assert_row_feed_pattern(64U, 'E', 0U);
    /* the medium really was wiped row by row */
    for (uint16_t i = 0; i < MED_BYTES; i++) {
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(0x00, g_med[i], "medium erased");
    }
}

/* Config commit: header row + ceil(76/16) = 5 payload rows into slot 0,
 * one write_rows call each, each followed by a feed. */
void test_default_ops_commit_feeds_after_every_row(void) {
    arlo_config_t c;
    config_variant(&c, ARLO_CFG_PID_KP_L, 0.25f);
    boot_core_default();

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_OK, arlo_nvm_commit_config(&g_nvm, &c));

    assert_row_feed_pattern(6U, 'W', CFG_SLOT0);
}

/* Erase row failure (row 3): the loop stops at the first failed row and
 * must NOT feed after it — the last event is the failed erase. */
void test_default_ops_erase_failure_no_feed_after_failed_row(void) {
    boot_core_default();
    g_fail_erase_off = 48U; /* row 3 */
    g_fail_erase_armed = 1;

    TEST_ASSERT_FALSE(arlo_nvm_erase_all(&g_nvm));

    /* E@0 F E@16 F E@32 F E@48(fail) — 3 feeds, none after the failure */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(7U, (unsigned)g_nevt, "log stops at the failed row");
    TEST_ASSERT_EQUAL_CHAR('E', g_evt[6].kind);
    TEST_ASSERT_EQUAL_INT(48, g_evt[6].off);
    TEST_ASSERT_EQUAL_CHAR('F', g_evt[5].kind);
    TEST_ASSERT_EQUAL_INT(3, g_feed_count);
}

/* Commit write failure (second payload row): same contract — the commit
 * aborts with NVM_ERROR and the last event is the failed write, no feed
 * after it. */
void test_default_ops_commit_failure_no_feed_after_failed_row(void) {
    arlo_config_t c;
    config_variant(&c, ARLO_CFG_PID_KP_L, 0.25f);
    boot_core_default();
    g_fail_write_off = (uint16_t)(CFG_SLOT0 + 2U * ROW_BYTES); /* second payload row */
    g_fail_write_armed = 1;

    TEST_ASSERT_EQUAL_INT(ARLO_NVM_COMMIT_NVM_ERROR, arlo_nvm_commit_config(&g_nvm, &c));

    /* W@0 F W@16 F W@32(fail) — 2 feeds, none after the failure */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(5U, (unsigned)g_nevt, "log stops at the failed row");
    TEST_ASSERT_EQUAL_CHAR('W', g_evt[4].kind);
    TEST_ASSERT_EQUAL_INT((int)(CFG_SLOT0 + 2U * ROW_BYTES), g_evt[4].off);
    TEST_ASSERT_EQUAL_CHAR('F', g_evt[3].kind);
    TEST_ASSERT_EQUAL_INT(2, g_feed_count);
}

/* ---- main ------------------------------------------------------------------ */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    UnityBegin("test/test_nvm_boot.c");
    RUN_CASE(test_boot_header_read_fail_sibling_valid_faults);
    RUN_CASE(test_boot_payload_read_fail_sibling_valid_faults);
    RUN_CASE(test_boot_read_fail_sibling_erased_invalid);
    RUN_CASE(test_boot_read_fail_scoped_to_one_blob);
    RUN_CASE(test_boot_config_load_read_fail_invalid_not_saved);
    RUN_CASE(test_boot_cal_load_read_fail_invalid_no_tables);
    RUN_CASE(test_boot_load_read_fail_falls_back_to_sibling);
    RUN_CASE(test_boot_both_load_reads_fail_invalid);
    RUN_CASE(test_boot_two_valid_no_fault);
    RUN_CASE(test_boot_factory_no_fault);
    RUN_CASE(test_fault_cleared_by_good_commit);
    RUN_CASE(test_default_ops_erase_all_feeds_after_every_row);
    RUN_CASE(test_default_ops_commit_feeds_after_every_row);
    RUN_CASE(test_default_ops_erase_failure_no_feed_after_failed_row);
    RUN_CASE(test_default_ops_commit_failure_no_feed_after_failed_row);
    return UnityEnd();
}
