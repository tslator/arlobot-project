/* nvmcore.h — NVRAM blob core: slot layout, state machines, commit
 * algorithm (nvram-blob-v0 §2–§8, §10).
 *
 * Pure-C11 core on top of the minimal nvm port (ports/nvm.h): all blob
 * logic — 16-byte header, per-slot ERASED/VALID/INVALID states, per-blob
 * FACTORY/VALID/INVALID states with per-blob fault flags, and the A/B
 * ping-pong commit — lives here, so the PSoC EEPROM adapter and the Linux
 * sim file adapter run identical format and identical tests (§9).
 *
 * Region map (§2, fixed at compile time): CONFIG blob slots A/B at 0x0000
 * / 0x0100, CAL blob slots A/B at 0x0200 / 0x0300, each slot 256 B; the
 * 0x0400+ reserved region is never touched by v0.
 *
 * Port binding: arlo_nvm_init takes an ops table of exactly the three
 * port operations (read / write_rows / erase_rows, ports/nvm.h
 * semantics: full-row writes, erase fills 0x00). Passing ops = NULL
 * binds the ports/nvm.h global implementations of the linked adapter —
 * the firmware/sim composition path. Tests and fault-injection rigs pass
 * their own table (e.g. a torn-write wrapper over adapters/sim/nvm_file.c)
 * without touching the globals.
 *
 * Module model: one arlo_nvm_t owns both blobs plus the RAM images the
 * boot load (§5) produces — the config image (arlo_config_t, §7 key
 * order) and the cal image (raw 134 B §6 body). FACTORY loads the
 * in-code defaults (§6): config ROM defaults, cal identity fallback
 * (n_left = n_right = 0). The live config store is the integrator's;
 * arlo_nvm_cfg_load (§10) copies the persisted image over it.
 *
 * Validation rules (§4 step 1, §5, §7):
 *  - config payload: 19 f32 LE in frozen key order; every value inside
 *    its safety-v0 §7 ROM bound (inclusive); NaN/inf fail the bound test.
 *    Checked at commit AND at load — a CRC-valid config slot with an
 *    out-of-bounds value is INVALID (safety amendment, T17).
 *  - cal payload: the §6 body verbatim; commit validates it through
 *    arlo_caltab_validate_body (§6 ranges/monotonicity/table_crc). Load
 *    validity is the header rules only (§5: value checks are config-only).
 *  - slot VALID: magic ∧ fmt_version == 1 ∧ payload_size exact ∧ CRC-16
 *    /CCITT-FALSE over header bytes 0..11 + payload ∧ seq ∉ {0, 0xFFFF
 *    FFFF} ∧ (config) bounds pass. Equal seq on two VALID slots → both
 *    INVALID (§3 belt-and-braces).
 *
 * Commit (§4): validate in RAM → target = non-VALID slot, else lower-seq
 * VALID slot (never erase the only VALID copy) → seq = max(valid)+1 →
 * erase+program header row then payload rows → read back and re-verify →
 * success clears this blob's fault, any write/verify failure sets it.
 * A re-entrant commit call (host retry mid-save, §4 step 6) returns
 * ARLO_NVM_COMMIT_BUSY without touching NVRAM.
 * Seq exhaustion (A7, ADR-0040): if max(valid seq) == 0xFFFFFFFE the
 * derived seq would be the reserved 0xFFFFFFFF, so the commit is rejected
 * before any write (blob fault set, NVM_ERROR); recovery requires
 * NVM_ERASE. Boot does not fault a VALID max-seq slot (§5).
 *
 * No libc beyond stdint/stddef/string; no libm (A6). The bounds test is
 * NaN-safe by construction (min <= v && v <= max is false for NaN).
 */
/* design: nvram-blob-v0 §2–§8, §10 */
#ifndef ARLOBOT_NVMCORE_H
#define ARLOBOT_NVMCORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arlobot_codec.h"
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Geometry (§2, §3, §13): slot = 16 B header row + payload, 256 B slots,
 * config payload 76 B (6 rows written), cal payload 134 B (10 rows). */
#define ARLO_NVM_SLOT_SIZE 256U
#define ARLO_NVM_HEADER_SIZE 16U
#define ARLO_NVM_CONFIG_PAYLOAD 76U
#define ARLO_NVM_CAL_PAYLOAD 134U
/* §11.1: every size a single compile-time constant, checked against slot
 * capacity (payload ≤ 240 B). */
#if ARLO_NVM_CONFIG_PAYLOAD > 240U || ARLO_NVM_CAL_PAYLOAD > 240U
#error "nvram-blob §11.1: payload exceeds 240 B slot capacity"
#endif

/* Slot header magics + format (§3). */
#define ARLO_NVM_MAGIC_CONFIG 0x43464701UL
#define ARLO_NVM_MAGIC_CAL 0x43414C01UL
#define ARLO_NVM_FMT_VERSION 1U

/* Per-slot state (§5). */
typedef enum {
    ARLO_NVM_SLOT_ERASED = 0, /* header row all 0x00 (0xFF alias accepted) */
    ARLO_NVM_SLOT_VALID = 1,
    ARLO_NVM_SLOT_INVALID = 2
} arlo_nvm_slot_state_t;

/* Per-blob state (§5 table). */
typedef enum {
    ARLO_NVM_BLOB_VALID = 0,   /* ≥1 VALID slot, highest seq loaded */
    ARLO_NVM_BLOB_FACTORY = 1, /* both ERASED: defaults, no fault */
    ARLO_NVM_BLOB_INVALID = 2  /* no VALID, ≥1 INVALID: defaults + fault */
} arlo_nvm_blob_state_t;

/* Blob selector for the query/commit entry points. */
typedef enum {
    ARLO_NVM_BLOB_CONFIG = 0,
    ARLO_NVM_BLOB_CAL = 1
} arlo_nvm_blob_id_t;

/* Result of a commit (§4): OK → ACK (durably persisted); REJECT →
 * NACK(BAD_PAYLOAD), NVRAM untouched; NVM_ERROR → NACK(NVM_ERROR), this
 * blob's fault set, old copy still authoritative; BUSY → NACK(BUSY),
 * a commit was already in flight. */
typedef enum {
    ARLO_NVM_COMMIT_OK = 0,
    ARLO_NVM_COMMIT_REJECT = 1,
    ARLO_NVM_COMMIT_NVM_ERROR = 2,
    ARLO_NVM_COMMIT_BUSY = 3
} arlo_nvm_commit_result_t;

/* Result of arlo_nvm_cfg_load (§10): OK → persisted VALID blob reloaded
 * over the live config (ACK); FACTORY → defaults loaded (ACK); INVALID →
 * NACK(NVM_ERROR), running config untouched. */
typedef enum {
    ARLO_NVM_LOAD_OK = 0,
    ARLO_NVM_LOAD_FACTORY = 1,
    ARLO_NVM_LOAD_NVM_ERROR = 2
} arlo_nvm_load_result_t;

/* Port operations table: exactly the three ports/nvm.h operations with a
 * user pointer. Same contracts: read len bytes at off; write/erase whole
 * 16 B rows at row-aligned off; erase fills 0x00. Each returns false on
 * out-of-bounds or an underlying I/O failure. Durability (ports/nvm.h,
 * nvram §9 amendment A3 / ADR-0035): a write_rows/erase_rows that returns
 * true is durable with respect to storage-subsystem reset — subsequent
 * read results reflect the completed operation; an implementation may
 * serve reads from a cache only if the cache is coherent with the medium
 * and the write was durable before the call returned (write-through), and
 * write-back caching that defers persistence past the return is
 * nonconforming. The commit's read-back verify and ACK-means-durable
 * promise (§4 steps 5–6) presuppose this contract. Sim host-crash
 * fidelity is out of scope (sim tier guarantee: pwrite page-cache
 * visibility across processes and process restarts).
 *
 * feed (ADR-0031, optional, NULL = never): the core-owned watchdog feed
 * hook. The core owns the row loops (commit and full erase), so it is the
 * only layer that can bound the inter-feed gap to one row (≤ 20 ms,
 * safety-v0 §2). Called after each successfully completed row write or
 * erase row — never after a failed row, and never before the first row.
 * The adapter binds it to its WDT feed (sim: wdt_feed; PSoC: the WDT
 * reload); the core never touches a watchdog directly.
 *
 * LVD hooks (arlobot-thlj.3, optional, NULL = disabled): the low-voltage
 * detection seam for the two blocking loops (commit and full erase). The
 * safety spec requires a low-voltage event to force IDLE (relay off)
 * immediately (safety-v0 §2), but a blocking loop is exactly where the
 * superloop cannot poll the port itself — so the core polls at the same
 * inter-row sites as the feed hook (never inside a row operation):
 *  - lvd_poll(user): true = a low-voltage event fired (consuming the
 *    latch, ports/fault.h fault_lvd_event semantics). Polled after each
 *    successfully completed row; the first true arms the event and stops
 *    further polling for the rest of THIS operation (one event per
 *    blocking op — a repeated force-IDLE mid-op adds nothing, and the
 *    next control tick re-arms detection).
 *  - lvd_event(user): called exactly once, immediately after the first
 *    true poll. The integrator binds it to its safe-state action (force
 *    IDLE + synchronous safe output write). NULL = the true poll only
 *    stops further polling for the rest of the operation (detection
 *    without an action — the default composition, where the linked
 *    adapter's control-tick poll is the responder).
 * The operation is NOT aborted on a true poll: relay-off does not tear
 * the blob, and LVD is interrupt-not-reset by design (safety §2, nvram
 * §4 req. 7), so the erase/commit completes normally afterwards.
 * lvd_user is the hook pair's context (independent of the row ops'
 * user, which belongs to the medium adapter). */
typedef struct arlo_nvm_ops {
    bool (*read)(void *user, uint16_t off, uint8_t *buf, uint16_t len);
    bool (*write_rows)(void *user, uint16_t off, const uint8_t *buf, uint16_t n_rows);
    bool (*erase_rows)(void *user, uint16_t off, uint16_t n_rows);
    void (*feed)(void *user);
    void *user;
    bool (*lvd_poll)(void *user);
    void (*lvd_event)(void *user);
    void *lvd_user;
} arlo_nvm_ops_t;

/* One blob's bookkeeping: slot states, blob state, fault flag (§5
 * lifecycle: set by boot-INVALID or failed commit-verify, cleared by a
 * successful commit of THIS blob or by NVM_ERASE), highest valid seq, and
 * the slot index the last successful commit wrote (for tests/diagnostics). */
typedef struct arlo_nvm_blob {
    arlo_nvm_slot_state_t slot[2];
    arlo_nvm_blob_state_t state;
    uint32_t seq;
    unsigned fault;
    uint8_t last_slot;
} arlo_nvm_blob_t;

typedef struct arlo_nvm {
    arlo_nvm_ops_t ops;
    /* Commit-in-flight flag (§4 step 6 BUSY): set for the duration of a
     * commit; re-entrant commits are rejected before any NVRAM access. */
    unsigned busy;
    arlo_nvm_blob_t blob[2];
    /* RAM images produced by boot/commit (§5–§6). */
    arlo_config_t config_image;
    uint8_t cal_body[ARLO_NVM_CAL_PAYLOAD];
} arlo_nvm_t;

/* Bind the ops table (NULL binds the linked adapter's ports/nvm.h
 * globals) and reset all state to a pre-boot FACTORY view with default
 * images. Call arlo_nvm_boot() to read the medium. NULL n is a no-op. */
void arlo_nvm_init(arlo_nvm_t *n, const arlo_nvm_ops_t *ops);

/* Boot validation (§5): classify every slot, derive both blob states,
 * load the highest-seq VALID slot (or defaults on FACTORY/INVALID) into
 * the RAM images, and set each blob's fault per the §5 table. If the
 * chosen slot's payload read fails, that slot is demoted to INVALID and
 * the VALID sibling is loaded instead; if no VALID slot's image can be
 * read the blob is INVALID (defaults in RAM + fault — never exposed as
 * the saved image). Clears any in-flight commit flag. NULL n is a no-op. */
void arlo_nvm_boot(arlo_nvm_t *n);

/* Blob state / fault queries (§5, §10). Degenerate inputs are safe:
 * blob_state returns INVALID and slot_state returns SLOT_INVALID for a
 * NULL n or an out-of-range selector (slot: 0 = A, 1 = B); blob_fault,
 * nvm_error and cal_tables_present return false for a NULL n or an
 * out-of-range blob selector. */
arlo_nvm_blob_state_t arlo_nvm_blob_state(const arlo_nvm_t *n, arlo_nvm_blob_id_t blob);
arlo_nvm_slot_state_t arlo_nvm_slot_state(const arlo_nvm_t *n, arlo_nvm_blob_id_t blob,
                                          uint8_t slot /* 0=A, 1=B */);
bool arlo_nvm_blob_fault(const arlo_nvm_t *n, arlo_nvm_blob_id_t blob);
/* STATUS.nvm_error (protocol bit3) = OR of the two blob faults. */
bool arlo_nvm_nvm_error(const arlo_nvm_t *n);
/* HELLO caps bit1 CAL_TABLES_PRESENT (§10): cal blob VALID at boot. */
bool arlo_nvm_cal_tables_present(const arlo_nvm_t *n);

/* RAM images loaded by boot/commit. config_image is always a valid
 * arlo_config_t (defaults when no VALID config slot). cal_image is the
 * raw 134 B §6 body; on FACTORY/INVALID it is the identity fallback
 * (n_left = n_right = 0, arrays and table_crc zeroed). Both images are
 * populated from arlo_nvm_init onward (defaults pre-boot); each returns
 * NULL only for a NULL n. */
const arlo_config_t *arlo_nvm_config_image(const arlo_nvm_t *n);
const uint8_t *arlo_nvm_cal_image(const arlo_nvm_t *n);

/* CFG_SAVE commit (§4): validate the 19 values against the ROM bounds
 * first (reject → ARLO_NVM_COMMIT_REJECT, NVRAM untouched), then the A/B
 * ping-pong write + read-back verify. On success the config image is the
 * committed payload and the config-blob fault clears; on verify/write
 * failure the fault is set and the old copy stays authoritative.
 * NULL n or NULL cfg → REJECT without touching NVRAM. */
arlo_nvm_commit_result_t arlo_nvm_commit_config(arlo_nvm_t *n, const arlo_config_t *cfg);

/* CAL_WRITE_TABLE commit (§4): body is the 134 B §6 body verbatim,
 * validated with arlo_caltab_validate_body before any NVRAM access
 * (NULL body or body_len != 134 → REJECT, NVRAM untouched).
 * NULL n → REJECT. */
arlo_nvm_commit_result_t arlo_nvm_commit_cal(arlo_nvm_t *n, const uint8_t *body, size_t body_len);

/* CFG_LOAD (§10): VALID → copy the persisted image over *live and
 * return ARLO_NVM_LOAD_OK; FACTORY → load defaults into *live,
 * ARLO_NVM_LOAD_FACTORY; INVALID → *live untouched,
 * ARLO_NVM_LOAD_NVM_ERROR. NULL n or NULL live → NVM_ERROR. */
arlo_nvm_load_result_t arlo_nvm_cfg_load(arlo_nvm_t *n, arlo_config_t *live);

/* NVM_ERASE (§4): erase all 64 rows of both regions (config + cal, both
 * slots; the reserved region is never touched), then reset both blobs to
 * FACTORY with faults cleared and default images — the state a clean
 * FACTORY reboot (§10) would boot into. Returns false if any erase row
 * failed (faults left as they were). Forcing IDLE before the erase is
 * the integrator's job (safety-v0 §4 A4).
 *
 * No busy check (intentional asymmetry with the commit entry points,
 * ADR-0033): NACK(BUSY) is reserved for reentrant save commits (§4 step 6)
 * and is explicitly NOT the mid-commit response for NVM_ERASE — a
 * mid-commit NVM_ERASE is deferred by the synchronous dispatcher until the
 * commit returns (§4 req. 7 A5, safety-v0 C21), so this function never
 * runs with a commit in flight. The success path clears the in-flight flag
 * as part of the guaranteed FACTORY reset, not as a lock release. */
bool arlo_nvm_erase_all(arlo_nvm_t *n);

#ifdef __cplusplus
}
#endif
#endif /* ARLOBOT_NVMCORE_H */
