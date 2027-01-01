/* link_usbuart.h — PSoC 5LP USB CDC link adapter entry points (bead
 * arlobot-v1o.2.4.1).
 *
 * The adapter binds the frozen ports/link.h seam (link_read / link_write_all
 * / link_flush, defined in link_usbuart.c) to the USBUART component (USBFS
 * v3.20, CDC class, Manual buffer management). This header carries the
 * boot-table entry and the per-iteration service call so psoc_main.c (the
 * composition root) can sequence the link without pulling in the generated
 * USB APIs itself. Normative design:
 * docs/design/psoc5-adapter-mapping.md §11.3–§11.5.
 */
#ifndef ARLO_PSOC5_LINK_USBUART_H
#define ARLO_PSOC5_LINK_USBUART_H

#include <stdint.h>

/* Link-state edge reported by one link_usbuart_service() call. The
 * psoc_main.c shell maps UP/DOWN to arlo_app_link_up()/arlo_app_link_down()
 * (the app.h contract, mapping §11.3); NONE means no configuration edge was
 * observed on this iteration. Wiring that mapping is F2 shell work, not
 * this adapter's contract. */
typedef enum {
    LINK_USBUART_NONE = 0,
    LINK_USBUART_UP = 1,
    LINK_USBUART_DOWN = 2
} link_usbuart_event_t;

/* Bring-up for the USB CDC link (safety §3 boot table, position: LAST,
 * after the NVRAM load — mapping §11.3). Issues
 * USBUART_Start(0u, USBUART_5V_OPERATION) and returns immediately: it
 * never waits for host enumeration (the superloop and the WDT must keep
 * running while the host configures the device). Call exactly once, from
 * the boot table only. */
void link_usbuart_boot(void);

/* Service the link once per superloop iteration, before arlo_app_step():
 * config-edge detection, then the RX pump (endpoint → RX ring), then the
 * TX pump (TX ring → endpoint). This is the ONLY poller of
 * IsConfigurationChanged() (clear-on-read, §11.5 rule 3). Returns the
 * configuration edge observed this call, if any; on an edge the pumps are
 * skipped for that iteration (fresh rings). */
link_usbuart_event_t link_usbuart_service(void);

/* Diagnostic: number of OUT packets dropped because the RX ring was full
 * (§11.3 RX pump rule). Monotonic since boot; a nonzero value means the
 * core is not draining link_read() fast enough. */
uint32_t link_usbuart_rx_drop_count(void);

/* Diagnostic: number of TX frames lost since boot — telemetry slots
 * evicted for a newer frame, frames refused because nothing was
 * evictable, and backlogs discarded by link_flush's 50 ms cap (including
 * the sticky fast-drop path). Frames discarded by a configuration edge
 * are NOT counted: that is a session reset, not backpressure. Monotonic;
 * a nonzero value means the host is not consuming IN fast enough. */
uint32_t link_usbuart_tx_drop_count(void);

#endif /* ARLO_PSOC5_LINK_USBUART_H */
