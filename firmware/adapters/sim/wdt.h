/* adapters/sim/wdt.h — sim watchdog-timer monitor (bead arlobot-v71.1.3,
 * S1-iii; safety-v0 §3 "watchdog expiry" + §5 code 2, sim case S5).
 *
 * Models the PSoC watchdog: a supervisor independent of the main loop.
 * The superloop must call wdt_feed() at least once per timeout window;
 * if it stops feeding (a full hang), the monitor fires the expiry
 * callback exactly once — the sim's stand-in for the WDT reset.
 *
 * The callback runs on the monitor thread. Keep it minimal (latch a
 * flag); socket work and core re-init stay on the main thread, which is
 * exactly how a hardware WDT behaves (the reset handler runs after the
 * chip restarts, not inside the timer peripheral).
 */
#ifndef ARLO_SIM_WDT_H
#define ARLO_SIM_WDT_H

#include <stdbool.h>
#include <stdint.h>

typedef void (*wdt_expired_fn)(void *user);

/* Start the monitor: expiry fires when timeout_ms elapses without a
 * wdt_feed(). Returns 0 on success, -1 if the thread cannot start.
 * Calling it again while running restarts the monitor. */
int wdt_start(uint32_t timeout_ms, wdt_expired_fn on_expiry, void *user);

/* Feed the watchdog (called from the 20 ms control tick). */
void wdt_feed(void);

/* 1 once expiry has fired (latches until wdt_start). */
bool wdt_expired(void);

/* Stop the monitor and join its thread. Safe to call when not running. */
void wdt_stop(void);

#endif /* ARLO_SIM_WDT_H */
