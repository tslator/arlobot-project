/* adapters/sim/wdt.h — sim watchdog-timer monitor (safety-v0 §3
 * "watchdog expiry" + §5 case S5).
 *
 * Models the PSoC watchdog: a supervisor independent of the main loop.
 * The superloop must call wdt_feed() at least once per timeout window;
 * if it stops feeding (a full hang), the monitor fires the expiry
 * callback exactly once to signal the simulated WDT expiry.
 *
 * The callback runs on the monitor thread and should only signal expiry;
 * the main loop performs simulated reset handling when it resumes. A
 * hardware watchdog resets the MCU rather than invoking this callback.
 *
 * Thread safety: no internal locking. wdt_start/stop/feed/expired form
 * the control API and must be called from the single thread that
 * controls the monitor (the superloop); only the feed timestamp and
 * status flags cross into the monitor thread.
 */
#ifndef ARLO_SIM_WDT_H
#define ARLO_SIM_WDT_H

#include <stdbool.h>
#include <stdint.h>

typedef void (*wdt_expired_fn)(void *user);

/* Start the monitor: expiry fires when timeout_ms elapses without a
 * wdt_feed(). timeout_ms is in milliseconds; on_expiry may be NULL (no
 * callback on expiry); user is passed back to the callback and must stay
 * valid until the monitor thread has exited (wdt_stop returns or expiry
 * fired). Returns 0 on success; on failure returns -1 with errno set to
 * the pthread_create error (the caller may report it with strerror).
 * Calling it again while running restarts the monitor. */
int wdt_start(uint32_t timeout_ms, wdt_expired_fn on_expiry, void *user);

/* Feed the watchdog (called from the 20 ms control tick). Restarts the
 * timeout window; does not clear a latched expiry. */
void wdt_feed(void);

/* 1 once expiry has fired (latches until wdt_start). */
bool wdt_expired(void);

/* Stop the monitor and join its thread. Safe to call when not running.
 * Blocks up to the monitor's 5 ms poll interval; after it returns the
 * expiry callback cannot run again. */
void wdt_stop(void);

#endif /* ARLO_SIM_WDT_H */
