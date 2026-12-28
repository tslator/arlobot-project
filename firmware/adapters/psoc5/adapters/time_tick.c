/* time_tick.c — PSoC 5LP millisecond-clock adapter (bead arlobot-9ate).
 *
 * Implements the ports/time.h seam (time_ms) on CyLib's SysTick facility:
 * CySysTickStart() configures a 1 ms interrupt from the build-time system
 * clock and dispatches up to five registered callbacks from the SysTick
 * ISR; we own slot 0 and do nothing but increment a counter, so the ISR
 * work is a single load/store and no timing policy leaks into the
 * adapter (mapping §Q8: the PSoC tick is a plain ms uptime counter).
 *
 * The counter is a plain volatile uint32_t: the Cortex-M3 performs
 * 32-bit aligned accesses atomically, so readers (ISR or thread) never
 * see a torn value, and the wrap-safe delta rule in ports/time.h makes
 * the 2^32 ms rollover (~49.7 days) a non-event for consumers.
 */
#include "project.h"

/* Plain include: ..\..\..\ports is on the Creator include path; on the
 * bare-metal target the ports/time.h libc-shadow shim compiles away. */
#include "time.h"

#include "time_tick.h"

/* Monotonic milliseconds since time_boot(). Written only from the SysTick
 * ISR context; read by time_ms() from any context (atomic 32-bit read). */
static volatile uint32_t arlo_ms_counter;

/* SysTick callback slot 0: the entire ISR-side work of this adapter. */
static void time_tick_callback(void) {
    arlo_ms_counter++;
}

uint32_t time_ms(void) {
    return arlo_ms_counter;
}

void time_boot(void) {
    arlo_ms_counter = 0u;
    /* Order matters: CySysTickStart() runs CySysTickInit() on first call,
     * and Init ZEROES the whole callback table — a callback registered
     * before Start is silently wiped (this was the frozen-clock bug:
     * SysTick fired every 1 ms but dispatched nothing). So start first,
     * then claim slot 0 on the initialized table. */
    CySysTickStart();
    (void)CySysTickSetCallback(0u, &time_tick_callback);
}

/* [] END OF FILE */
