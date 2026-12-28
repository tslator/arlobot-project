/* CyFlash.h — host-test mock of the Creator-generated CyFlash.h, limited
 * to the flash/EEPROM surface nvm_eeprom.c uses (bead arlobot-v1o.2.3.1;
 * L2 layer, docs/design/psoc5-adapter-mapping.md §9.5). The geometry
 * constants mirror the real cydevice_trm.h values the design locked
 * (CYDEV_EE_BASE 0x40008000, CYDEV_EE_SIZE 0x800, CYDEV_EEPROM_ROW_SIZE
 * 0x10 — cydevice_trm.h:3047-3048,5337); on the host, CYDEV_EE_BASE is
 * re-pointed at the mock medium array so the adapter's memory-mapped read
 * path works unchanged. Never include this from firmware that targets the
 * device.
 */
#ifndef MOCK_CYSPC_CYFLASH_H
#define MOCK_CYSPC_CYFLASH_H

#include <stdint.h>

#include "CySpc.h"
#include "mock_cyspc.h"

/* Device geometry (real values from cydevice_trm.h; the adapter's
 * _Static_assert locks these against ports/nvm.h). */
#define CYDEV_EE_SIZE 0x00000800u
#define CYDEV_EEPROM_ROW_SIZE 0x00000010u

/* On target this is the memory-mapped EEPROM window base (a plain address
 * constant). On the host it is the address of the mock medium, so
 * nvm_read's memcpy-from-CYDEV_EE_BASE reads the same bytes the row
 * commands wrote. uintptr_t keeps the pointer cast warning-free on 64-bit
 * hosts. */
#define CYDEV_EE_BASE ((uintptr_t)mock_cyspc_medium)

/* Die temperature data filled by CySetTemp() (real CyFlash.h:26-28); the
 * mock fills recognizable constants so tests can assert the row commands
 * pass dieTemperature[0], dieTemperature[1]. */
#define MOCK_CYSPC_DIE_TEMP0 0x2Au
#define MOCK_CYSPC_DIE_TEMP1 0x5Cu
extern uint8_t dieTemperature[2];

/* Fill dieTemperature via the (mocked) SPC get-temp transaction. */
cystatus CySetTemp(void);

/* Power up the EEPROM block (memory-mapped reads work after this). */
void CyEEPROM_Start(void);

#endif /* MOCK_CYSPC_CYFLASH_H */
