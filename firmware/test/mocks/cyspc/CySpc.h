/* CySpc.h — host-test mock of the Creator-generated CySpc.h, limited to
 * the raw SPC surface nvm_eeprom.c uses (bead arlobot-v1o.2.3.1; L2 layer,
 * docs/design/psoc5-adapter-mapping.md §9.5.6). Signatures and constants
 * mirror the real generated header (Generated_Source/PSoC5/CySpc.h,
 * cystatus is 32-bit on PSoC 5LP per cytypes.h:651) so the adapter source
 * is identical on host and target. Implementations live in mock_cyspc.c and
 * record the ordered call sequence; test instrumentation is in
 * mock_cyspc.h. Never include this from firmware that targets the device.
 */
#ifndef MOCK_CYSPC_CYSPC_H
#define MOCK_CYSPC_CYSPC_H

#include <stdint.h>

#include "mock_cyspc.h"

/* PSoC 5LP cystatus is a 32-bit return (cytypes.h: "ARM naturally returns
 * 32 bit value"). */
typedef uint32_t cystatus;

#define CYRET_SUCCESS (0x00u)
#define CYRET_LOCKED (0x04u)
#define CYRET_STARTED (0x07u)
#define CYRET_UNKNOWN (0xFFFFFFFFu)

/* Embedded EEPROM array id (real CySpc.h:68). */
#define CY_SPC_FIRST_EE_ARRAYID (0x40u)

/* Status codes the post-command status read can report (subset). */
#define CY_SPC_STATUS_SUCCESS (0x00u)
#define CY_SPC_STATUS_ROW_ID (0x0Cu)
#define CY_SPC_STATUS_BUSY (0xFFu)

/* Mocked command surface (real CySpc.h prototypes, Creator uint8/uint16
 * spelled as the identical stdint types). */
cystatus CySpcLock(void);
void CySpcUnlock(void);
cystatus CySpcLoadRow(uint8_t array, const uint8_t buffer[], uint16_t size);
cystatus CySpcWriteRow(uint8_t array, uint16_t address, uint8_t tempPolarity,
                       uint8_t tempMagnitude);
cystatus CySpcEraseRow(uint8_t array, uint16_t address, uint8_t tempPolarity,
                       uint8_t tempMagnitude);

/* Real-header macros (register reads on target); the mock backs them with
 * the recording model — an accepted command completes immediately, and the
 * status read reports success unless SITE_STATUS injection is armed. */
#define CY_SPC_BUSY (0u != mock_cyspc_is_busy())
#define CY_SPC_READ_STATUS ((uint8_t)mock_cyspc_read_status())

#endif /* MOCK_CYSPC_CYSPC_H */
