/* mock_cyspc.h — host-test control API for the mocked PSoC 5LP SPC/EEPROM
 * layer (bead arlobot-v1o.2.3.1; L2 layer, docs/design/psoc5-adapter-mapping.md
 * §9.2/§9.5.6). The mocked APIs themselves are declared in the sibling mock
 * CySpc.h / CyFlash.h (Creator-shaped signatures); this header carries the
 * test-facing instrumentation:
 *
 * - Ordered call log: every SPC command (lock / row-buffer load / row write
 *   / row erase / unlock), CySetTemp, CyEEPROM_Start, and recorded feed
 *   calls append here in call order. Tests assert on the sequence, never on
 *   timing. Log overflow is a test bug and trips an assert inside the mock.
 * - Per-call-site error injection: arm a failing return at one call site
 *   (CySetTemp, lock, load, write-row, erase-row) or a failing post-command
 *   status code; injection stays armed until cleared or reset.
 * - 2048 B mock EEPROM medium: contents change ONLY when a row write/erase
 *   command completes successfully (command accepted AND status success) —
 *   the durability semantics the §9.2 matrix checks (A3 wording). The medium
 *   is what CYDEV_EE_BASE (mock CyFlash.h) points at, so nvm_read reads
 *   exactly this array.
 */
#ifndef MOCK_CYSPC_H
#define MOCK_CYSPC_H

#include <limits.h>
#include <stdint.h>

/* Recorded event kinds — one per mocked SPC/Flash entry point, plus the
 * test-side feed marker. */
enum {
    MOCK_CYSPC_SETTEMP = 1,  /* CySetTemp() */
    MOCK_CYSPC_EEPROM_START, /* CyEEPROM_Start() */
    MOCK_CYSPC_LOCK,         /* CySpcLock() */
    MOCK_CYSPC_UNLOCK,       /* CySpcUnlock() */
    MOCK_CYSPC_LOAD_ROW,     /* CySpcLoadRow(): value = buffer[0], aux = size */
    MOCK_CYSPC_WRITE_ROW,    /* CySpcWriteRow(): value = row address, aux = (t0<<8)|t1 */
    MOCK_CYSPC_ERASE_ROW,    /* CySpcEraseRow(): value = row address, aux = (t0<<8)|t1 */
    MOCK_CYSPC_FEED          /* mock_cyspc_record_feed(): adapter feed hook fired */
};

/* Injectable call sites (mock_cyspc_inject). SETTEMP/LOCK: the injected
 * value replaces the success return. LOAD/WRITE/ERASE: the injected value
 * replaces CYRET_STARTED (command rejected, never started). STATUS: the
 * injected value replaces CY_SPC_STATUS_SUCCESS on every post-command
 * status read (command started, operation failed on the medium). */
enum {
    MOCK_CYSPC_SITE_SETTEMP = 0,
    MOCK_CYSPC_SITE_LOCK,
    MOCK_CYSPC_SITE_LOAD,
    MOCK_CYSPC_SITE_WRITE,
    MOCK_CYSPC_SITE_ERASE,
    MOCK_CYSPC_SITE_STATUS,
    MOCK_CYSPC_SITE_COUNT
};

#define MOCK_CYSPC_LOG_MAX 512
#define MOCK_CYSPC_MEDIUM_SIZE 2048u

typedef struct {
    int event; /* one of the MOCK_CYSPC_* event kinds */
    int value; /* per-event payload (see the enum comments); -1 if none */
    int aux;   /* secondary payload; -1 if none */
} mock_cyspc_call_t;

/* Ordered call log: append-only since the last mock_cyspc_reset(). */
extern mock_cyspc_call_t mock_cyspc_log[MOCK_CYSPC_LOG_MAX];
extern unsigned mock_cyspc_log_len;

/* The mock EEPROM medium (erased state 0x00, matching the PSoC 5LP
 * factory/erased state). CYDEV_EE_BASE (mock CyFlash.h) addresses this
 * array, so adapter reads and test inspection see identical bytes. */
extern uint8_t mock_cyspc_medium[MOCK_CYSPC_MEDIUM_SIZE];

/* Clears the log, re-erases the medium to 0x00, disarms all injections,
 * and releases the mock SPC lock. */
void mock_cyspc_reset(void);

/* Arms persistent error injection at one call site with the given value;
 * pass MOCK_CYSPC_NO_INJECTION (INT_MIN) to disarm. Any other value arms —
 * including negative ones, because (int)CYRET_UNKNOWN is -1 (the cystatus
 * 0xFFFFFFFF sign-extends), so "negative" cannot serve as the disarm
 * sentinel. For SITE_STATUS the value is the CY_SPC_STATUS_* code the
 * busy-wait status read returns; for the others it is the cystatus the
 * call returns. */
#define MOCK_CYSPC_NO_INJECTION INT_MIN

void mock_cyspc_inject(int site, int value);

/* Test-side feed marker: appends a MOCK_CYSPC_FEED event to the same log,
 * so tests can assert feed placement relative to lock/unlock boundaries
 * (between rows only, never inside a row's lock/unlock pair). */
void mock_cyspc_record_feed(void);

/* Back the CY_SPC_BUSY / CY_SPC_READ_STATUS macros in the mock CySpc.h.
 * The mock completes every accepted command immediately (never busy), and
 * reports status success unless SITE_STATUS injection is armed. */
int mock_cyspc_is_busy(void);
int mock_cyspc_read_status(void);

#endif /* MOCK_CYSPC_H */
