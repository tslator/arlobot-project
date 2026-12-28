/* project.h — host-test mock of the Creator-generated `project.h`, limited
 * to the USBUART CDC surface link_usbuart.c uses (bead arlobot-v1o.2.4.1;
 * L2 layer, docs/design/psoc5-adapter-mapping.md §11). Signatures mirror the
 * real generated headers (USBUART.h:302-306, USBUART_cdc.h:34-44; Creator
 * uint8/uint16 spelled as the identical stdint types, per the mock_cyspc
 * precedent) so the adapter source is identical on host and target.
 * Implementations live in mock_usbuart.c; test instrumentation is in
 * mock_usbuart.h. Never include this from firmware that targets the device.
 */
#ifndef MOCK_PSOC5USB_PROJECT_H
#define MOCK_PSOC5USB_PROJECT_H

#include <stdint.h>

/* PSoC Creator system types (real project.h gets these from cytypes.h). */
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef int16_t int16;
typedef int32_t int32;

/* USBFS v3.20 device start (USBUART.h:302,305-306). */
void USBUART_Start(uint8 device, uint8 mode);
uint8 USBUART_GetConfiguration(void);
uint8 USBUART_IsConfigurationChanged(void);

/* CDC class API (USBUART_cdc.h:34-44) — the subset link_usbuart.c uses,
 * plus GetChar: the adapter must NEVER call it (§11.2: unsafe for
 * multi-byte packets), and the suite asserts the mock records zero calls. */
uint8 USBUART_CDC_Init(void);
void USBUART_PutData(const uint8 *pData, uint16 length);
uint8 USBUART_CDCIsReady(void);
uint8 USBUART_DataIsReady(void);
uint16 USBUART_GetAll(uint8 *pData);
uint8 USBUART_GetChar(void);

/* Power-mode constant for Start (real USBUART.h:445). */
#define USBUART_5V_OPERATION (0x01u)

#endif /* MOCK_PSOC5USB_PROJECT_H */
