/* mock_cyspc.c — recording implementations of the mocked SPC/Flash APIs
 * declared in the mock CySpc.h / CyFlash.h. Each call appends to the
 * ordered log; error injection and the write-completion-only medium update
 * semantics are documented in mock_cyspc.h.
 */
#include <assert.h>
#include <limits.h>
#include <string.h>

#include "CyFlash.h"
#include "CySpc.h"
#include "mock_cyspc.h"

mock_cyspc_call_t mock_cyspc_log[MOCK_CYSPC_LOG_MAX];
unsigned mock_cyspc_log_len = 0u;

uint8_t mock_cyspc_medium[MOCK_CYSPC_MEDIUM_SIZE];

uint8_t dieTemperature[2] = {0u, 0u};

/* Armed error injections: MOCK_CYSPC_NO_INJECTION (INT_MIN) = disarmed;
 * any other value is the injected cystatus (command sites) or status code
 * (SITE_STATUS). INT_MIN is deliberate: a cystatus (uint32_t) cast to int
 * spans only [-1, INT_MAX], so (int)CYRET_UNKNOWN == -1 is a legitimate
 * armed value and cannot be confused with the disarmed sentinel. */
static int s_inject[MOCK_CYSPC_SITE_COUNT] = {MOCK_CYSPC_NO_INJECTION, MOCK_CYSPC_NO_INJECTION,
                                              MOCK_CYSPC_NO_INJECTION, MOCK_CYSPC_NO_INJECTION,
                                              MOCK_CYSPC_NO_INJECTION, MOCK_CYSPC_NO_INJECTION};

/* Row-buffer staging: CySpcLoadRow copies here; the next successful
 * CySpcWriteRow programs exactly these bytes into the medium. */
static uint8_t s_row_buffer[CYDEV_EEPROM_ROW_SIZE];

static int s_locked; /* mock SPC lock state (CySpcLock/Unlock pairing) */

static void record(int event, int value, int aux) {
    assert(mock_cyspc_log_len < MOCK_CYSPC_LOG_MAX && "mock log overflow");
    mock_cyspc_log[mock_cyspc_log_len].event = event;
    mock_cyspc_log[mock_cyspc_log_len].value = value;
    mock_cyspc_log[mock_cyspc_log_len].aux = aux;
    mock_cyspc_log_len++;
}

/* True when the given command site is armed to fail (command never
 * starts), or the status site is armed (command starts but the operation
 * fails — the medium must not change). */
static int site_fails(int site) {
    return s_inject[site] != MOCK_CYSPC_NO_INJECTION;
}

static int status_fails(void) {
    return s_inject[MOCK_CYSPC_SITE_STATUS] != MOCK_CYSPC_NO_INJECTION;
}

void mock_cyspc_reset(void) {
    mock_cyspc_log_len = 0u;
    memset(mock_cyspc_medium, 0, sizeof(mock_cyspc_medium)); /* erased state */
    memset(s_row_buffer, 0, sizeof(s_row_buffer));
    for (int i = 0; i < MOCK_CYSPC_SITE_COUNT; i++) {
        s_inject[i] = MOCK_CYSPC_NO_INJECTION;
    }
    s_locked = 0;
    dieTemperature[0] = 0u;
    dieTemperature[1] = 0u;
}

void mock_cyspc_inject(int site, int value) {
    assert(site >= 0 && site < MOCK_CYSPC_SITE_COUNT && "bad injection site");
    s_inject[site] = value;
}

void mock_cyspc_record_feed(void) {
    record(MOCK_CYSPC_FEED, -1, -1);
}

int mock_cyspc_is_busy(void) {
    /* Accepted commands complete immediately: the busy-wait never spins. */
    return 0;
}

int mock_cyspc_read_status(void) {
    if (status_fails()) {
        return s_inject[MOCK_CYSPC_SITE_STATUS];
    }
    return (int)CY_SPC_STATUS_SUCCESS;
}

cystatus CySetTemp(void) {
    record(MOCK_CYSPC_SETTEMP, -1, -1);
    if (site_fails(MOCK_CYSPC_SITE_SETTEMP)) {
        return (cystatus)s_inject[MOCK_CYSPC_SITE_SETTEMP];
    }
    dieTemperature[0] = MOCK_CYSPC_DIE_TEMP0;
    dieTemperature[1] = MOCK_CYSPC_DIE_TEMP1;
    return CYRET_SUCCESS;
}

void CyEEPROM_Start(void) {
    record(MOCK_CYSPC_EEPROM_START, -1, -1);
}

cystatus CySpcLock(void) {
    record(MOCK_CYSPC_LOCK, -1, -1);
    if (site_fails(MOCK_CYSPC_SITE_LOCK)) {
        return (cystatus)s_inject[MOCK_CYSPC_SITE_LOCK];
    }
    assert(!s_locked && "CySpcLock taken while already locked");
    s_locked = 1;
    return CYRET_SUCCESS;
}

void CySpcUnlock(void) {
    assert(s_locked && "CySpcUnlock without the lock held");
    s_locked = 0;
    record(MOCK_CYSPC_UNLOCK, -1, -1);
}

cystatus CySpcLoadRow(uint8_t array, const uint8_t buffer[], uint16_t size) {
    (void)array;
    record(MOCK_CYSPC_LOAD_ROW, (int)buffer[0], (int)size);
    if (site_fails(MOCK_CYSPC_SITE_LOAD)) {
        return (cystatus)s_inject[MOCK_CYSPC_SITE_LOAD];
    }
    assert(size <= CYDEV_EEPROM_ROW_SIZE && "load larger than a row");
    memcpy(s_row_buffer, buffer, size);
    return CYRET_STARTED;
}

cystatus CySpcWriteRow(uint8_t array, uint16_t address, uint8_t tempPolarity,
                       uint8_t tempMagnitude) {
    (void)array;
    record(MOCK_CYSPC_WRITE_ROW, (int)address, ((int)tempPolarity << 8) | (int)tempMagnitude);
    if (site_fails(MOCK_CYSPC_SITE_WRITE)) {
        return (cystatus)s_inject[MOCK_CYSPC_SITE_WRITE];
    }
    assert((uint32_t)address * CYDEV_EEPROM_ROW_SIZE + CYDEV_EEPROM_ROW_SIZE <=
               MOCK_CYSPC_MEDIUM_SIZE &&
           "write row address out of the medium");
    /* Durability semantics: the medium changes only when the command both
     * starts and completes successfully — a status failure leaves the old
     * contents intact. */
    if (!status_fails()) {
        memcpy(&mock_cyspc_medium[(uint32_t)address * CYDEV_EEPROM_ROW_SIZE], s_row_buffer,
               CYDEV_EEPROM_ROW_SIZE);
    }
    return CYRET_STARTED;
}

cystatus CySpcEraseRow(uint8_t array, uint16_t address, uint8_t tempPolarity,
                       uint8_t tempMagnitude) {
    (void)array;
    record(MOCK_CYSPC_ERASE_ROW, (int)address, ((int)tempPolarity << 8) | (int)tempMagnitude);
    if (site_fails(MOCK_CYSPC_SITE_ERASE)) {
        return (cystatus)s_inject[MOCK_CYSPC_SITE_ERASE];
    }
    assert((uint32_t)address * CYDEV_EEPROM_ROW_SIZE + CYDEV_EEPROM_ROW_SIZE <=
               MOCK_CYSPC_MEDIUM_SIZE &&
           "erase row address out of the medium");
    if (!status_fails()) {
        memset(&mock_cyspc_medium[(uint32_t)address * CYDEV_EEPROM_ROW_SIZE], 0,
               CYDEV_EEPROM_ROW_SIZE);
    }
    return CYRET_STARTED;
}
