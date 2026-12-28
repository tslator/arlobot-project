/* time_tick.h — PSoC 5LP millisecond-clock adapter entry point (bead
 * arlobot-9ate).
 *
 * Binds the frozen ports/time.h seam (time_ms) to the CyLib SysTick 1 ms
 * callback facility; the contract (monotonic uptime counter, wrap-safe
 * deltas, ISR-safe read) lives in ports/time.h and is not restated here.
 * This header only carries the boot-table entry so psoc_main.c (the
 * composition root) can sequence it without pulling in CyLib details.
 */
#ifndef ARLO_PSOC5_TIME_TICK_H
#define ARLO_PSOC5_TIME_TICK_H

/* Start the 1 kHz millisecond clock (safety §3 boot table, position:
 * after the motor and encoder adapters, before WDT enable and NVRAM
 * load). Registers a SysTick callback that increments the ms counter,
 * then starts CyLib's SysTick (CySysTickStart configures the 1 ms
 * interval from the build-time system clock). Call exactly once, from
 * the boot table only, before any consumer reads time_ms(). */
void time_boot(void);

#endif /* ARLO_PSOC5_TIME_TICK_H */
