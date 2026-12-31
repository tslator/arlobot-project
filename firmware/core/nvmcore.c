/* nvmcore.c — NVRAM blob core implementation (nvram-blob-v0 §2–§8, §10).
 * See nvmcore.h for the rule summary.
 */
#include "nvmcore.h"

#include <string.h>

#include "caltab.h"
#include "dbc.h"   /* core/dbc.h — DBC_REQUIRE + per-TU module name */
#include "fault.h" /* ports/fault.h fault_lvd_event — the default LVD poll */
#include "nvm.h"   /* ports/nvm.h globals — the default ops binding */

DBC_MODULE_NAME("nvm") // note: no trailing semicolon

/* DBC label registry (core/dbc.h label policy; unique, never reused):
 *   10 — commit_blob target selection (§4 step 2): when exactly one slot
 *        is VALID, the chosen commit target must be the other slot — the
 *        core never overwrites the only VALID copy of a blob. */

/* Region map (§2): blob base = 0x0000 (config) / 0x0200 (cal); slots are
 * 256 B apart inside the blob. */
#define SLOT_BASE(blob, slot) ((uint16_t)((blob) * 0x0200 + (uint16_t)(slot) * ARLO_NVM_SLOT_SIZE))

#define ROW_SIZE 16U

/* Exact payload size per blob (§3.1): config 76 B, cal 134 B. */
static uint16_t blob_payload_size(arlo_nvm_blob_id_t blob) {
    return blob == ARLO_NVM_BLOB_CONFIG ? (uint16_t)ARLO_NVM_CONFIG_PAYLOAD
                                        : (uint16_t)ARLO_NVM_CAL_PAYLOAD;
}

/* Expected header magic per blob (§3). */
static uint32_t blob_magic(arlo_nvm_blob_id_t blob) {
    return blob == ARLO_NVM_BLOB_CONFIG ? ARLO_NVM_MAGIC_CONFIG : ARLO_NVM_MAGIC_CAL;
}

/* Largest commit image: header row + padded cal payload (16 + 144). */
#define MAX_IMAGE (ARLO_NVM_HEADER_SIZE + 144U)
/* Largest read-back: header + exact payload (16 + 134). */
#define MAX_READBACK (ARLO_NVM_HEADER_SIZE + ARLO_NVM_CAL_PAYLOAD)

/* ---- little-endian field helpers --------------------------------------- */

static void put_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void put_u32_le(uint8_t *p, uint32_t v) {
    put_u16_le(p, (uint16_t)(v & 0xFFFFU));
    put_u16_le(p + 2, (uint16_t)((v >> 16) & 0xFFFFU));
}

static uint16_t get_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* f32 ↔ LE bytes via the integer bit pattern (no libm, A6; the target is
 * little-endian Cortex-M3 and the host tests are LE x86, but the byte
 * assembly here is endianness-independent). */
static float f32_get_le(const uint8_t *p) {
    uint32_t bits = get_u32_le(p);
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

static void f32_put_le(uint8_t *p, float f) {
    uint32_t bits;
    memcpy(&bits, &f, sizeof bits);
    put_u32_le(p, bits);
}

/* ---- config payload codec + ROM bounds (§3.1, §5, safety-v0 §7) -------- */

/* Encode the 19 values in frozen key order (§3.1). */
static void config_encode(const arlo_config_t *cfg, uint8_t *payload) {
    uint16_t i;
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        f32_put_le(payload + (uint32_t)i * 4U, cfg->values[i]);
    }
}

/* Decode payload → values (caller guarantees ARLO_NVM_CONFIG_PAYLOAD). */
static void config_decode(const uint8_t *payload, arlo_config_t *cfg) {
    uint16_t i;
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        cfg->values[i] = f32_get_le(payload + (uint32_t)i * 4U);
    }
}

/* Every value inside its inclusive ROM bound (the generated table is the
 * single bound source, as in config.c). NaN fails (min <= NaN is false),
 * ±inf fails against finite bounds. */
static bool config_values_ok(const uint8_t *payload) {
    uint16_t i;
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        float v = f32_get_le(payload + (uint32_t)i * 4U);
        if (!(arlo_config_keys[i].min_value <= v && v <= arlo_config_keys[i].max_value)) {
            return false;
        }
    }
    return true;
}

/* ---- slot header build / validate (§3, §5) ----------------------------- */

/* CRC-16/CCITT-FALSE over header bytes 0..11 + payload[0..payload_size)
 * (§3). hdr is the full 16 B header; only its first 12 bytes are covered. */
static uint16_t slot_crc(const uint8_t *hdr, const uint8_t *payload, uint16_t payload_size) {
    uint8_t buf[MAX_READBACK];
    memcpy(buf, hdr, 12U);
    memcpy(buf + 12U, payload, payload_size);
    return arlo_crc16_ccitt_false(buf, (size_t)12U + payload_size);
}

/* Build a 16 B slot header (§3) for payload (payload_size bytes):
 * magic, fmt_version, exact payload_size, seq, and the CRC over header
 * bytes 0..11 + payload; reserved = 0. */
static void header_build(uint8_t *hdr, uint32_t magic, uint16_t payload_size, uint32_t seq,
                         const uint8_t *payload) {
    put_u32_le(hdr + 0, magic);
    put_u16_le(hdr + 4, ARLO_NVM_FMT_VERSION);
    put_u16_le(hdr + 6, payload_size);
    put_u32_le(hdr + 8, seq);
    put_u16_le(hdr + 12, slot_crc(hdr, payload, payload_size));
    put_u16_le(hdr + 14, 0U); /* reserved = 0x0000 (§3) */
}

/* Full VALIDity of an in-memory slot image (§5): magic ∧ fmt_version ∧
 * exact payload_size ∧ CRC ∧ seq ∉ {0, 0xFFFFFFFF} ∧ (config) bounds.
 * hdr is 16 B, payload points at payload_size bytes of stored payload. */
static bool slot_bytes_valid(arlo_nvm_blob_id_t blob, const uint8_t *hdr, const uint8_t *payload) {
    uint16_t expected = blob_payload_size(blob);
    uint32_t seq = get_u32_le(hdr + 8);

    if (get_u32_le(hdr + 0) != blob_magic(blob)) {
        return false;
    }
    if (get_u16_le(hdr + 4) != ARLO_NVM_FMT_VERSION) {
        return false;
    }
    if (get_u16_le(hdr + 6) != expected) {
        return false;
    }
    if (seq == 0x00000000U || seq == 0xFFFFFFFFU) {
        return false; /* erased/reserved seqs (§3) */
    }
    if (slot_crc(hdr, payload, expected) != get_u16_le(hdr + 12)) {
        return false;
    }
    if (blob == ARLO_NVM_BLOB_CONFIG && !config_values_ok(payload)) {
        return false; /* safety-v0 amendment: VALID or nothing, values too */
    }
    return true;
}

/* Classify one slot on the medium (§5). ERASED = header row all 0x00
 * (PSoC factory state) or all 0xFF (defensive alias, T8b). seq_out
 * (optional) receives 0 when the header row cannot be read, otherwise
 * the raw header seq — even for slots that end up INVALID, so callers
 * can apply the equal-seq belt-and-braces rule.
 * read_ok (optional) receives false when a classification read itself
 * failed — the header read or the payload read. A failed read is NOT
 * evidence of invalidity: it returns the same SLOT_INVALID as corrupt
 * bytes, so callers that act on the medium (commit, §4 step 2 / A4)
 * must consult read_ok and not treat the slot as genuinely INVALID.
 * Boot classification (§5) consults it too (A6 / ADR-0037): a failed
 * classification read sets the blob fault even when the sibling slot
 * classifies VALID. */
static arlo_nvm_slot_state_t classify_slot(const arlo_nvm_t *n, arlo_nvm_blob_id_t blob,
                                           uint8_t slot, uint32_t *seq_out, bool *read_ok) {
    uint8_t hdr[ARLO_NVM_HEADER_SIZE];
    uint8_t payload[ARLO_NVM_CAL_PAYLOAD];
    uint16_t base = SLOT_BASE(blob, slot);
    uint16_t expected = blob_payload_size(blob);
    uint16_t i;
    bool all_zero = true;
    bool all_ff = true;

    if (seq_out != NULL) {
        *seq_out = 0;
    }
    if (read_ok != NULL) {
        *read_ok = true;
    }
    if (!n->ops.read(n->ops.user, base, hdr, sizeof hdr)) {
        if (read_ok != NULL) {
            *read_ok = false; /* failed read ≠ INVALID (§4 step 2 / A4) */
        }
        return ARLO_NVM_SLOT_INVALID;
    }
    for (i = 0; i < ARLO_NVM_HEADER_SIZE; i++) {
        if (hdr[i] != 0x00U) {
            all_zero = false;
        }
        if (hdr[i] != 0xFFU) {
            all_ff = false;
        }
    }
    if (all_zero || all_ff) {
        /* Payload residue under an erased header is ignored (§5): robust
         * to a tear during NVM_ERASE that erased the header only. */
        return ARLO_NVM_SLOT_ERASED;
    }
    if (get_u16_le(hdr + 6) != expected) {
        return ARLO_NVM_SLOT_INVALID; /* wrong/absurd size: never read payload */
    }
    if (!n->ops.read(n->ops.user, (uint16_t)(base + ARLO_NVM_HEADER_SIZE), payload, expected)) {
        if (read_ok != NULL) {
            *read_ok = false; /* payload read is a classification read too (A4) */
        }
        return ARLO_NVM_SLOT_INVALID;
    }
    if (seq_out != NULL) {
        *seq_out = get_u32_le(hdr + 8);
    }
    return slot_bytes_valid(blob, hdr, payload) ? ARLO_NVM_SLOT_VALID : ARLO_NVM_SLOT_INVALID;
}

/* ---- RAM image loading (§5, §6) ---------------------------------------- */

static void load_config_defaults(arlo_nvm_t *n) {
    arlo_config_init(&n->config_image);
}

/* Identity-fallback cal body: n = 0, arrays and table_crc zeroed (§6). */
static void load_cal_fallback(arlo_nvm_t *n) {
    memset(n->cal_body, 0, sizeof n->cal_body);
}

/* Read the payload of a VALID slot into the blob's RAM image. Returns
 * false if the payload read failed: the RAM image is left untouched, and
 * the caller must not treat the slot as evidence of valid content (the
 * classification read succeeded, so the bytes on the medium are good, but
 * this read failed — a degraded medium the caller has to surface, not a
 * silent success). */
static bool load_slot_image(arlo_nvm_t *n, arlo_nvm_blob_id_t blob, uint8_t slot) {
    uint16_t base = SLOT_BASE(blob, slot);
    uint16_t expected = blob_payload_size(blob);
    uint8_t payload[ARLO_NVM_CAL_PAYLOAD];

    if (!n->ops.read(n->ops.user, (uint16_t)(base + ARLO_NVM_HEADER_SIZE), payload, expected)) {
        return false;
    }
    if (blob == ARLO_NVM_BLOB_CONFIG) {
        config_decode(payload, &n->config_image);
    } else {
        memcpy(n->cal_body, payload, ARLO_NVM_CAL_PAYLOAD);
    }
    return true;
}

/* Derive one blob's state from its two slot states and load the RAM
 * image (§5 table). fresh = true at boot: faults are set per the table
 * (boot-INVALID sets, everything else starts clear) — and per A6
 * (ADR-0037), a failed read sets the fault even when the other slot
 * classifies VALID and loads cleanly. A failed image load of a slot that
 * classified VALID demotes that slot (unreadable content is not evidence
 * of validity) and falls back to the VALID sibling. */
static void derive_blob(arlo_nvm_t *n, arlo_nvm_blob_id_t blob, bool fresh) {
    arlo_nvm_blob_id_t b = blob;
    arlo_nvm_blob_t *bl = &n->blob[b];
    uint32_t seq[2] = {0, 0};
    bool read_failed = false;
    uint8_t s;

    for (s = 0; s < 2; s++) {
        bool read_ok = true;
        bl->slot[s] = classify_slot(n, b, s, &seq[s], &read_ok);
        if (!read_ok) {
            /* A failed read is not evidence of invalidity; the slot is
             * still reported INVALID (no READ_ERROR state, §5 A6), but
             * the fault below surfaces the degraded medium instead of
             * swallowing it alongside a VALID sibling. */
            read_failed = true;
        }
    }
    /* Equal seq on two VALID slots is impossible by construction; if ever
     * observed treat both as INVALID (§3 belt-and-braces). */
    if (bl->slot[0] == ARLO_NVM_SLOT_VALID && bl->slot[1] == ARLO_NVM_SLOT_VALID &&
        seq[0] == seq[1]) {
        bl->slot[0] = ARLO_NVM_SLOT_INVALID;
        bl->slot[1] = ARLO_NVM_SLOT_INVALID;
    }

    bl->state = ARLO_NVM_BLOB_INVALID;
    bl->seq = 0;
    if (bl->slot[0] == ARLO_NVM_SLOT_VALID || bl->slot[1] == ARLO_NVM_SLOT_VALID) {
        uint8_t best = 0;
        bool loaded;
        if (bl->slot[0] != ARLO_NVM_SLOT_VALID) {
            best = 1;
        } else if (bl->slot[1] == ARLO_NVM_SLOT_VALID && seq[1] > seq[0]) {
            best = 1;
        }
        loaded = load_slot_image(n, b, best);
        if (!loaded) {
            /* The post-classification payload read failed. An unreadable
             * image is not evidence of valid content: demote the slot
             * (VALID-with-defaults-in-RAM would expose a success-shaped
             * default as the saved image, "VALID or nothing" §5) and
             * surface the degraded medium like a classification read
             * failure (A6 / ADR-0037). Fall back to the sibling if it is
             * VALID; if its load also fails, demote it too and take the
             * INVALID branch below (defaults + fault, never exposed as
             * the saved image). */
            bl->slot[best] = ARLO_NVM_SLOT_INVALID;
            read_failed = true;
            if (bl->slot[1 - best] == ARLO_NVM_SLOT_VALID) {
                best = (uint8_t)(1U - best);
                loaded = load_slot_image(n, b, best);
                if (!loaded) {
                    bl->slot[best] = ARLO_NVM_SLOT_INVALID;
                }
            }
        }
        if (loaded) {
            bl->state = ARLO_NVM_BLOB_VALID;
            bl->seq = seq[best]; /* seq of the slot actually loaded */
            if (fresh) {
                /* A6 (ADR-0037): the readable slot still loads (robot stays
                 * usable), but a failed read — classification or image
                 * load — is a fault condition: set the fault so
                 * STATUS.nvm_error surfaces the degraded medium instead of
                 * silently accepting it. */
                bl->fault = read_failed ? 1u : 0u;
            }
        }
    }
    if (bl->state == ARLO_NVM_BLOB_INVALID) {
        if (bl->slot[0] == ARLO_NVM_SLOT_ERASED && bl->slot[1] == ARLO_NVM_SLOT_ERASED) {
            bl->state = ARLO_NVM_BLOB_FACTORY;
            if (b == ARLO_NVM_BLOB_CONFIG) {
                load_config_defaults(n);
            } else {
                load_cal_fallback(n);
            }
            if (fresh) {
                bl->fault = 0u;
            }
        } else {
            if (b == ARLO_NVM_BLOB_CONFIG) {
                load_config_defaults(n);
            } else {
                load_cal_fallback(n);
            }
            bl->fault = 1u; /* boot-INVALID or failed commit-verify (§5) */
        }
    }
}

/* ---- default ops: the linked adapter's ports/nvm.h globals ------------- */

static bool default_read(void *user, uint16_t off, uint8_t *buf, uint16_t len) {
    (void)user;
    return nvm_read(off, buf, len);
}

static bool default_write_rows(void *user, uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    (void)user;
    return nvm_write_rows(off, buf, n_rows);
}

static bool default_erase_rows(void *user, uint16_t off, uint16_t n_rows) {
    (void)user;
    return nvm_erase_rows(off, n_rows);
}

/* Inter-row watchdog feed for the default composition (arlobot-thlj.2):
 * same binding pattern as the row ops above — the linked adapter provides
 * nvm_wdt_feed (ports/nvm.h), so a production app that composes with
 * ops == NULL still gets the ADR-0031 contract (a feed after every
 * successful row of the commit and full-erase loops). Before this, feed
 * was NULL and the default composition never fed between its one-row
 * calls — on PSoC that left the whole multi-row run unfed. */
static void default_feed(void *user) {
    (void)user;
    nvm_wdt_feed();
}

/* Inter-row low-voltage poll for the default composition (arlobot-thlj.3):
 * same binding pattern as default_feed above — the linked adapter provides
 * fault_lvd_event (ports/fault.h), so a production app that composes with
 * ops == NULL still polls the low-voltage latch between rows. The default
 * composition ships lvd_event == NULL (poll-only: the latch is consumed
 * and the next control-tick poll re-sees it only if the adapter keeps it
 * set); the app always wires its own safe-state action in boot_core
 * (core/app.c), so the production path acts on the event mid-operation. */
static bool default_lvd_poll(void *user) {
    (void)user;
    return fault_lvd_event();
}

static const arlo_nvm_ops_t default_ops = {default_read,
                                           default_write_rows,
                                           default_erase_rows,
                                           default_feed,
                                           NULL,
                                           default_lvd_poll,
                                           NULL,
                                           NULL};

/* Inter-row LVD check for the two blocking loops (nvmcore.h lvd hooks):
 * the first true poll fires the integrator's event exactly once per
 * blocking operation and stops further polling for the rest of it (a
 * repeated force-IDLE mid-op adds nothing; the next control tick
 * re-arms detection). The operation is NEVER aborted — relay-off does
 * not tear the blob, and LVD is interrupt-not-reset (safety-v0 §2). */
static void lvd_interrow_check(arlo_nvm_t *n, bool *seen) {
    if (*seen || n->ops.lvd_poll == NULL) {
        return;
    }
    if (n->ops.lvd_poll(n->ops.lvd_user)) {
        *seen = true;
        if (n->ops.lvd_event != NULL) {
            n->ops.lvd_event(n->ops.lvd_user);
        }
    }
}

/* ---- public API -------------------------------------------------------- */

void arlo_nvm_init(arlo_nvm_t *n, const arlo_nvm_ops_t *ops) {
    if (n == NULL) {
        return;
    }
    memset(n, 0, sizeof *n);
    n->ops = ops != NULL ? *ops : default_ops;
    /* Pre-boot view: FACTORY with defaults until arlo_nvm_boot reads the
     * medium (never expose uninitialized state). */
    load_config_defaults(n);
    load_cal_fallback(n);
}

void arlo_nvm_boot(arlo_nvm_t *n) {
    if (n == NULL) {
        return;
    }
    n->busy = 0u;
    derive_blob(n, ARLO_NVM_BLOB_CONFIG, true);
    derive_blob(n, ARLO_NVM_BLOB_CAL, true);
}

arlo_nvm_blob_state_t arlo_nvm_blob_state(const arlo_nvm_t *n, arlo_nvm_blob_id_t blob) {
    if (n == NULL || blob > ARLO_NVM_BLOB_CAL) {
        return ARLO_NVM_BLOB_INVALID;
    }
    return n->blob[blob].state;
}

arlo_nvm_slot_state_t arlo_nvm_slot_state(const arlo_nvm_t *n, arlo_nvm_blob_id_t blob,
                                          uint8_t slot) {
    if (n == NULL || blob > ARLO_NVM_BLOB_CAL || slot > 1u) {
        return ARLO_NVM_SLOT_INVALID;
    }
    return n->blob[blob].slot[slot];
}

bool arlo_nvm_blob_fault(const arlo_nvm_t *n, arlo_nvm_blob_id_t blob) {
    if (n == NULL || blob > ARLO_NVM_BLOB_CAL) {
        return false;
    }
    return n->blob[blob].fault != 0u;
}

bool arlo_nvm_nvm_error(const arlo_nvm_t *n) {
    if (n == NULL) {
        return false;
    }
    return n->blob[ARLO_NVM_BLOB_CONFIG].fault != 0u || n->blob[ARLO_NVM_BLOB_CAL].fault != 0u;
}

bool arlo_nvm_cal_tables_present(const arlo_nvm_t *n) {
    if (n == NULL) {
        return false;
    }
    /* caps bit1 (§10): VALID cal blob only — FACTORY/INVALID clear. */
    return n->blob[ARLO_NVM_BLOB_CAL].state == ARLO_NVM_BLOB_VALID;
}

const arlo_config_t *arlo_nvm_config_image(const arlo_nvm_t *n) {
    return n != NULL ? &n->config_image : NULL;
}

const uint8_t *arlo_nvm_cal_image(const arlo_nvm_t *n) {
    return n != NULL ? n->cal_body : NULL;
}

/* Belt-and-braces contract on the step-2 target selection (§4 step 2): the
 * commit must never target the only VALID copy of a blob. The selection in
 * commit_blob picks the target so this can never happen by construction —
 * one VALID slot ⇒ the other slot is the target, and A4's read-failure
 * abort keeps a transient read from misclassifying the intact copy into
 * being the target — so this checks the decision, it never chooses: it runs
 * once per commit right after the selection, before any row write, and it
 * inspects only the classification states, never stored data (corrupt or
 * invalid slots stay handled errors, not contract violations). A violation
 * means a future edit broke the selection logic: fault (label 10) before
 * any write can destroy the only good copy. */
static void check_commit_target(arlo_nvm_slot_state_t st0, arlo_nvm_slot_state_t st1,
                                uint8_t target) {
    bool v0 = st0 == ARLO_NVM_SLOT_VALID;
    bool v1 = st1 == ARLO_NVM_SLOT_VALID;
    DBC_REQUIRE(10U, !((v0 && !v1 && target == 0U) || (v1 && !v0 && target == 1U)));
}

/* Commit core (§4 steps 2–6): slot choice, seq, row writes, read-back
 * verify, fault lifecycle. Payload validation happened in the caller
 * before any NVRAM access (§4 step 1). */
static arlo_nvm_commit_result_t commit_blob(arlo_nvm_t *n, arlo_nvm_blob_id_t blob,
                                            const uint8_t *payload) {
    uint8_t image[MAX_IMAGE];
    uint16_t payload_size = blob_payload_size(blob);
    uint16_t n_payload_rows = (uint16_t)((payload_size + ROW_SIZE - 1U) / ROW_SIZE);
    uint32_t seq[2] = {0, 0};
    arlo_nvm_slot_state_t st[2];
    uint8_t target;
    uint8_t rb_hdr[ARLO_NVM_HEADER_SIZE];
    uint8_t rb_payload[ARLO_NVM_CAL_PAYLOAD];
    uint16_t base;
    uint16_t i;
    uint32_t best_seq;
    bool lvd_seen = false;

    if (n->busy != 0u) {
        return ARLO_NVM_COMMIT_BUSY; /* retry mid-save (§4 step 6): NACK(BUSY) */
    }
    n->busy = 1u;

    /* Step 2: read both slot headers; target = the non-VALID slot, else
     * the lower-seq VALID slot. Never erase the only VALID copy: with one
     * VALID slot the target is the other one by construction.
     * A4 (§4 step 2, ADR-0036): a failed classification read is NOT
     * INVALID. If either slot's header or payload read fails, abort
     * before any write — target selection and step-3 seq derivation must
     * not run on misclassified state: a transient read failure would
     * make the only intact copy look non-VALID and become the overwrite
     * target, and an interrupted overwrite of it can lose the saved data
     * (no FACTORY safety net). */
    for (i = 0; i < 2U; i++) {
        bool read_ok = true;
        st[i] = classify_slot(n, blob, (uint8_t)i, &seq[i], &read_ok);
        if (!read_ok) {
            n->blob[blob].fault = 1u;
            n->busy = 0u; /* clear the in-flight commit flag (§4 step 2 / A4) */
            return ARLO_NVM_COMMIT_NVM_ERROR;
        }
    }
    if (st[0] == ARLO_NVM_SLOT_VALID && st[1] == ARLO_NVM_SLOT_VALID) {
        target = (seq[1] < seq[0]) ? 1u : 0u;
    } else if (st[0] != ARLO_NVM_SLOT_VALID) {
        target = 0u;
    } else {
        target = 1u;
    }
    check_commit_target(st[0], st[1], target); /* label 10: before any write */
    base = SLOT_BASE(blob, target);

    /* Step 3: seq = max(valid seqs) + 1, or 1 if none valid.
     * A7 (§4 step 3, ADR-0040): seq-exhaustion pre-write rejection. If
     * max(valid seq) == 0xFFFFFFFE the derived seq would be the reserved
     * 0xFFFFFFFF (§5 excludes it from VALID), so reject the commit before
     * any write — no row is erased or programmed; only step 2's read-only
     * classification has touched the medium. Writing the reserved record
     * would destroy the backup slot (verify rejects it) and lock the blob
     * out of saving forever. Recovery requires NVM_ERASE (both blobs, seq
     * restarts at 1). The host sees NACK(NVM_ERROR) + STATUS.nvm_error,
     * indistinguishable from a media failure (no seq exposure). */
    best_seq = 0;
    for (i = 0; i < 2U; i++) {
        if (st[i] == ARLO_NVM_SLOT_VALID && seq[i] > best_seq) {
            best_seq = seq[i];
        }
    }
    if (best_seq == 0xFFFFFFFEU) {
        n->blob[blob].fault = 1u;
        n->busy = 0u; /* clear the in-flight commit flag (§4 step 3 / A7) */
        return ARLO_NVM_COMMIT_NVM_ERROR;
    }
    {
        uint32_t new_seq = best_seq + 1U;
        memset(image, 0, sizeof image); /* pad: stale trailing rows ignored (§3.1) */
        memcpy(image + ARLO_NVM_HEADER_SIZE, payload, payload_size);
        header_build(image, blob_magic(blob), payload_size, new_seq, payload);
    }

    /* Step 4: erase + program the header row, then the payload rows
     * (each nvm_write_rows is a blocking erase+program per row). The
     * feed hook runs after each completed row write (ADR-0031): the
     * commit is one of the two sanctioned inter-row WDT feed sites
     * (safety-v0 §2). */
    if (!n->ops.write_rows(n->ops.user, base, image, 1U)) {
        goto write_failed;
    }
    if (n->ops.feed) {
        n->ops.feed(n->ops.user);
    }
    lvd_interrow_check(n, &lvd_seen);
    for (i = 0; i < n_payload_rows; i++) {
        uint16_t off = (uint16_t)(base + ARLO_NVM_HEADER_SIZE + (uint16_t)i * ROW_SIZE);
        if (!n->ops.write_rows(n->ops.user, off,
                               image + ARLO_NVM_HEADER_SIZE + (uint16_t)i * ROW_SIZE, 1U)) {
            goto write_failed;
        }
        if (n->ops.feed) {
            n->ops.feed(n->ops.user);
        }
        lvd_interrow_check(n, &lvd_seen);
    }

    /* Step 5 (§4 step 5, Amendment A3 / ADR-0035): byte-exact identity check —
     * the full 16-byte header and exactly payload_size payload bytes must
     * match the intended image. slot_bytes_valid() alone only proves the
     * read-back is self-consistent, so a no-op write over a stale VALID slot
     * would ACK with the new data silently discarded; identity closes that.
     * Padding/trailing rows are ignored (§3.1). CRC validation is kept as
     * belt-and-braces. Any read failure, mismatch, or invalid slot takes the
     * same fault + NVM_ERROR path as a write failure. */
    if (!n->ops.read(n->ops.user, base, rb_hdr, sizeof rb_hdr) ||
        !n->ops.read(n->ops.user, (uint16_t)(base + ARLO_NVM_HEADER_SIZE), rb_payload,
                     payload_size) ||
        memcmp(rb_hdr, image, ARLO_NVM_HEADER_SIZE) != 0 ||
        memcmp(rb_payload, image + ARLO_NVM_HEADER_SIZE, payload_size) != 0 ||
        !slot_bytes_valid(blob, rb_hdr, rb_payload)) {
        derive_blob(n, blob, false);
        n->blob[blob].fault = 1u;
        n->busy = 0u;
        return ARLO_NVM_COMMIT_NVM_ERROR;
    }

    /* Success (§4 step 6): image updated, this blob's fault cleared,
     * state re-derived (the other slot keeps whatever it was). */
    if (blob == ARLO_NVM_BLOB_CONFIG) {
        config_decode(payload, &n->config_image);
    } else {
        memcpy(n->cal_body, payload, ARLO_NVM_CAL_PAYLOAD);
    }
    derive_blob(n, blob, false);
    n->blob[blob].fault = 0u; /* good save clears the fault (§5) */
    n->blob[blob].last_slot = target;
    n->busy = 0u;
    return ARLO_NVM_COMMIT_OK;

write_failed:
    derive_blob(n, blob, false);
    n->blob[blob].fault = 1u;
    n->busy = 0u;
    return ARLO_NVM_COMMIT_NVM_ERROR;
}

arlo_nvm_commit_result_t arlo_nvm_commit_config(arlo_nvm_t *n, const arlo_config_t *cfg) {
    uint8_t payload[ARLO_NVM_CONFIG_PAYLOAD];

    if (n == NULL || cfg == NULL) {
        return ARLO_NVM_COMMIT_REJECT;
    }
    if (n->busy != 0u) {
        return ARLO_NVM_COMMIT_BUSY; /* retry mid-save (§4 step 6) */
    }
    config_encode(cfg, payload);
    if (!config_values_ok(payload)) {
        return ARLO_NVM_COMMIT_REJECT; /* §4 step 1: no NVRAM touched */
    }
    return commit_blob(n, ARLO_NVM_BLOB_CONFIG, payload);
}

arlo_nvm_commit_result_t arlo_nvm_commit_cal(arlo_nvm_t *n, const uint8_t *body, size_t body_len) {
    if (n == NULL) {
        return ARLO_NVM_COMMIT_REJECT;
    }
    if (n->busy != 0u) {
        return ARLO_NVM_COMMIT_BUSY; /* retry mid-save (§4 step 6) */
    }
    if (!arlo_caltab_validate_body(body, body_len)) {
        return ARLO_NVM_COMMIT_REJECT; /* §4 step 1: no NVRAM touched */
    }
    return commit_blob(n, ARLO_NVM_BLOB_CAL, body);
}

arlo_nvm_load_result_t arlo_nvm_cfg_load(arlo_nvm_t *n, arlo_config_t *live) {
    if (n == NULL || live == NULL) {
        return ARLO_NVM_LOAD_NVM_ERROR;
    }
    switch (n->blob[ARLO_NVM_BLOB_CONFIG].state) {
    case ARLO_NVM_BLOB_VALID:
        *live = n->config_image; /* reload persisted blob (§10) */
        return ARLO_NVM_LOAD_OK;
    case ARLO_NVM_BLOB_FACTORY:
        arlo_config_init(live); /* defaults + ACK (§10) */
        return ARLO_NVM_LOAD_FACTORY;
    case ARLO_NVM_BLOB_INVALID:
    default:
        return ARLO_NVM_LOAD_NVM_ERROR; /* running config untouched (§10) */
    }
}

bool arlo_nvm_erase_all(arlo_nvm_t *n) {
    if (n == NULL) {
        return false;
    }
    /* §4 / ADR-0031: all 64 rows of both regions (0x0000..0x03FF), one
     * row per erase_rows call, feeding the watchdog between rows (the
     * second sanctioned inter-row feed site, safety-v0 §2). A single
     * 64-row call could not feed mid-operation: 64 rows × ≤ 20 ms ≈ 1.3 s
     * worst case ≫ the 200 ms WDT window (S18). The reserved region is
     * never written by v0 (§2). On failure, return false without
     * assuming any state — the caller reboots anyway (ADR-0033). */
    {
        uint16_t row;
        bool lvd_seen = false;
        for (row = 0; row < 64U; row++) {
            if (!n->ops.erase_rows(n->ops.user, (uint16_t)(row * ROW_SIZE), 1U)) {
                return false;
            }
            if (n->ops.feed) {
                n->ops.feed(n->ops.user);
            }
            lvd_interrow_check(n, &lvd_seen);
        }
    }
    /* Guaranteed true FACTORY state, no nvm_error (§4): the post-erase
     * reboot would boot both blobs FACTORY. */
    /* FACTORY-state normalization, not a BUSY-contract release: deferral
     * (ADR-0033) means no commit can be in flight here. */
    n->busy = 0u;
    {
        uint8_t b;
        for (b = 0; b < 2U; b++) {
            n->blob[b].slot[0] = ARLO_NVM_SLOT_ERASED;
            n->blob[b].slot[1] = ARLO_NVM_SLOT_ERASED;
            n->blob[b].state = ARLO_NVM_BLOB_FACTORY;
            n->blob[b].seq = 0;
            n->blob[b].fault = 0u;
        }
    }
    load_config_defaults(n);
    load_cal_fallback(n);
    return true;
}
