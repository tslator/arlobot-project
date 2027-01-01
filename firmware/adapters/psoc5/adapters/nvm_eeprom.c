/* nvm_eeprom.c — PSoC 5LP NVRAM adapter: binds the ports/nvm.h globals to
 * the on-die 2 KB emulated-EEPROM block via the raw CySpc/CyFlash row APIs
 * (bead arlobot-v1o.2.3.1; normative design:
 * docs/design/psoc5-adapter-mapping.md §9.5, checklist §9.3 C1–C8).
 *
 * (a) SHAPE DECISION — raw CySpc*, not the component wrapper (mapping
 * §9.5.2, risk R1): row ops go straight to CySpcLock/CySpcLoadRow/
 * CySpcWriteRow/CySpcEraseRow/CySpcUnlock, mirroring the command sequence
 * the generated EEPROM_Write uses (EEPROM.c:345-405), NOT the EEPROM_*
 * component wrapper and NEVER the cy_em_eeprom RAM-shadow library. The
 * wrapper busy-waits the full row inside its own API with no inter-row hook,
 * so a multi-row commit through it is exactly risk R1 (no WDT feed between
 * rows at the layer the safety §2 budget needs), and its erase is
 * sector-granular (64 rows) while this port is row-granular. cy_em_eeprom is
 * banned outright (R1): its RAM shadow defers persistence past the call
 * return, which breaks the ports/nvm.h durability contract (A3/ADR-0035).
 *
 * (c) SPC-EXCLUSIVITY ASSUMPTION (mapping §9.5.4): CySpcLock is a software
 * lock over a single shared SPC. Nothing else in the v0 design touches the
 * SPC/flash at runtime — no firmware-update path, no logging to flash — so
 * lock contention cannot occur in v0. Revisit this assumption (and the
 * fail-stop-on-CYRET_LOCKed behavior below) if any runtime SPC user is ever
 * added.
 */
#include "nvm_eeprom.h"

#include <string.h>

#include "CyFlash.h"
#include "CySpc.h"
#include "fault.h"
#include "nvm.h"

/* Compile-time geometry lock (mapping §9.5.4): the port geometry and the
 * device geometry must match exactly — a device swap fails the build, not
 * the robot. Verified values: cydevice_trm.h:3047-3048,5337. */
_Static_assert(CYDEV_EE_SIZE == NVM_SIZE,
               "CYDEV_EE_SIZE must equal NVM_SIZE (2048 B): the port geometry "
               "was written for the CY8C58LP EEPROM and a device swap needs a "
               "re-derived port, not a silent reinterpretation");
_Static_assert(CYDEV_EEPROM_ROW_SIZE == NVM_ROW_SIZE,
               "CYDEV_EEPROM_ROW_SIZE must equal NVM_ROW_SIZE (16 B): row is "
               "the write/erase granularity on both sides of the seam");

/* EEPROM array id for this device (CySpc.h:68): 0x40-0x7F are embedded
 * EEPROM arrays; the EEPROM block is a single array. */
#define NVM_EE_ARRAY_ID CY_SPC_FIRST_EE_ARRAYID

/* ports/nvm.h watchdog feed (arlobot-thlj.2, arlobot-kalu.1): nvmcore's
 * default-ops binding calls this after each completed row when the app
 * composes with ops == NULL (psoc_main.c does), so the core's commit/erase
 * loops reload the WDT through the fault seam. The adapter itself never
 * feeds: the owner of the row loop owns the feed (ADR-0031 addendum), and
 * the core only ever requests one row per call, so no adapter-internal
 * feeding is possible or needed. */
void nvm_wdt_feed(void) {
    fault_wdt_feed();
}

/* Boot-table entry (mapping §9.5.3): CySetTemp() fills the global
 * dieTemperature[2] that every row write/erase command consumes
 * (tempPolarity/tempMagnitude arguments — a real SPC requirement, §9.5.1),
 * then CyEEPROM_Start() powers the block so memory-mapped reads at
 * CYDEV_EE_BASE work. Position: after WDT enable, before arlo_nvm_boot. */
void nvm_eeprom_init(void) {
    (void)CySetTemp();
    CyEEPROM_Start();
}

/* Shared row-request validation (checklist C2): alignment and bounds,
 * checked before any SPC call, so a rejected request leaves the SPC
 * untouched (zero call sites entered). The buffer itself is NOT checked
 * here — only the write path consumes one, so nvm_write_rows validates
 * buf separately; erase has no buffer argument to validate. */
static bool row_request_valid(uint16_t off, uint16_t n_rows) {
    if ((uint32_t)off % NVM_ROW_SIZE != 0u) {
        return false;
    }
    if ((uint32_t)off + (uint32_t)n_rows * NVM_ROW_SIZE > (uint32_t)NVM_SIZE) {
        return false;
    }
    return true;
}

/* nvm_read (mapping §9.5.4): bounds-checked copy from the memory-mapped
 * EEPROM window. No SPC involvement — the datasheet sanctions direct
 * addressing once the block is started (§9.5.1 read path). The volatile
 * cast mirrors the design wording; the copy itself drops volatile because
 * the started EEPROM is stable memory and memcpy takes a non-volatile
 * source. */
bool nvm_read(uint16_t off, uint8_t *buf, uint16_t len) {
    if (buf == NULL) {
        return false;
    }
    if ((uint32_t)off + (uint32_t)len > (uint32_t)NVM_SIZE) {
        return false;
    }
    if (len == 0u) {
        return true;
    }
    const volatile uint8_t *src = (const volatile uint8_t *)CYDEV_EE_BASE + (uint32_t)off;
    memcpy(buf, (const uint8_t *)src, (size_t)len);
    return true;
}

/* One row's erase+program (checklist C1/C6): the exact command sequence the
 * generated wrapper uses — lock, load row buffer, busy-wait + status check,
 * write row (erase+program in one command), busy-wait + status check,
 * unlock. Durability (C6): the row is durable the moment the post-command
 * busy-wait completes with CY_SPC_STATUS_SUCCESS; nothing is cached or
 * deferred. Returns false on the first failed step with the SPC unlocked. */
static bool nvm_write_one_row(uint16_t row, const uint8_t *data) {
    if (CySpcLock() != CYRET_SUCCESS) {
        return false; /* SPC held (v0: cannot happen, see exclusivity note) */
    }
    if (CySpcLoadRow(NVM_EE_ARRAY_ID, data, (uint16_t)NVM_ROW_SIZE) != CYRET_STARTED) {
        CySpcUnlock();
        return false;
    }
    while (CY_SPC_BUSY) {
        /* In-row wait: ≤ 20 ms max ≪ 200 ms WDT budget (safety §2). Never
         * feed here (checklist C3) — feeding between rows only. */
    }
    if (CY_SPC_READ_STATUS != CY_SPC_STATUS_SUCCESS) {
        CySpcUnlock();
        return false;
    }
    if (CySpcWriteRow(NVM_EE_ARRAY_ID, row, dieTemperature[0], dieTemperature[1]) !=
        CYRET_STARTED) {
        CySpcUnlock();
        return false;
    }
    while (CY_SPC_BUSY) {
    }
    if (CY_SPC_READ_STATUS != CY_SPC_STATUS_SUCCESS) {
        CySpcUnlock();
        return false;
    }
    CySpcUnlock();
    return true;
}

/* One row's erase (checklist C8): row-granular CySpcEraseRow — the raw SPC
 * exposes it even though the component wrapper only offered sector-granular
 * EEPROM_EraseSector. Same lock/wait/status/unlock skeleton, no row-buffer
 * load. Erased state is 0x00 (ports/nvm.h). */
static bool nvm_erase_one_row(uint16_t row) {
    if (CySpcLock() != CYRET_SUCCESS) {
        return false;
    }
    if (CySpcEraseRow(NVM_EE_ARRAY_ID, row, dieTemperature[0], dieTemperature[1]) !=
        CYRET_STARTED) {
        CySpcUnlock();
        return false;
    }
    while (CY_SPC_BUSY) {
    }
    if (CY_SPC_READ_STATUS != CY_SPC_STATUS_SUCCESS) {
        CySpcUnlock();
        return false;
    }
    CySpcUnlock();
    return true;
}

/* (b) NO-RESET-MID-ROW HAZARD (datasheet p.3, safety §2 / ADR-0024): during
 * a row write (~10 ms typ / 20 ms max) no reset source may fire — XRES,
 * software reset, or the WDT; the DLVI must interrupt, never reset (owned
 * by the Q3 fault adapter, checklist C7). This adapter's obligation (C3,
 * arlobot-kalu.1 wording): keep every inter-row gap ≤ 20 ms ≪ 200 ms by
 * construction — the adapter performs no feeding and no reset itself, and
 * stops at the first failed row so a broken medium cannot stretch the
 * loop. The watchdog feed belongs to the owner of the row loop: the core
 * feeds after each completed row of its one-row-per-call loops (ADR-0031);
 * a direct multi-row call outside the core is unfed and the caller's
 * responsibility (ports/nvm.h contract). */
bool nvm_write_rows(uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    if (buf == NULL || !row_request_valid(off, n_rows)) {
        return false; /* C2: rejected with zero SPC calls */
    }
    if (n_rows == 0u) {
        return true; /* nothing to make durable */
    }
    /* Die-temperature refresh once per batch before the row loop (§9.5.4):
     * CySetTemp() is a fast SPC transaction and must run with the SPC
     * unlocked, so it cannot live inside the per-row flow. */
    (void)CySetTemp();
    for (uint16_t i = 0u; i < n_rows; i++) {
        /* Row address = off / NVM_ROW_SIZE + i, ascending (C2). */
        if (!nvm_write_one_row((uint16_t)(off / NVM_ROW_SIZE + i),
                               buf + (uint32_t)i * NVM_ROW_SIZE)) {
            return false; /* C5: fail-stop, no partial success */
        }
    }
    return true; /* C6: every row's erase+program completed */
}

bool nvm_erase_rows(uint16_t off, uint16_t n_rows) {
    if (!row_request_valid(off, n_rows)) {
        return false; /* C2: rejected with zero SPC calls */
    }
    if (n_rows == 0u) {
        return true;
    }
    (void)CySetTemp();
    for (uint16_t i = 0u; i < n_rows; i++) {
        if (!nvm_erase_one_row((uint16_t)(off / NVM_ROW_SIZE + i))) {
            return false; /* C5 */
        }
    }
    return true;
}
