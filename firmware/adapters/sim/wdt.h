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
 * Thread safety: all shared state is guarded by one internal mutex, and
 * the monitor waits on a condvar with a CLOCK_MONOTONIC condattr (no
 * polling). Locking rules:
 * - wdt_start/stop/feed/expired may be called from any thread; each
 *   takes the mutex, updates or reads state, and releases it. The
 *   control API (start/stop) is still expected from one control thread
 *   (the superloop).
 * - The expiry callback runs on the monitor thread OUTSIDE the lock, so
 *   it may call wdt_feed()/wdt_expired() freely, but it must NEVER call
 *   wdt_stop(): wdt_stop joins the monitor thread, and a callback that
 *   calls it self-joins and deadlocks.
 * - A feed after the timeout window has closed is ignored (strict
 *   window: it cannot extend a passed deadline) until wdt_start re-arms
 *   the monitor.
 * - Expiry vs stop is well-defined but not predictable: if expiry wins,
 *   the callback may run during wdt_stop() (the join waits for it); if
 *   stop wins, no latch and no callback. Both are legal outcomes.
 * - pthread_join is never performed while holding the lock.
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
 * timeout window only while the current one is still open; a feed after
 * the window closed is ignored until wdt_start re-arms. Does not clear a
 * latched expiry. */
void wdt_feed(void);

/* 1 once expiry has fired (latches until wdt_start). */
bool wdt_expired(void);

/* Stop the monitor and join its thread. Safe to call when not running.
 * If expiry won the race, this waits for the expiry callback to finish;
 * after it returns the expiry callback cannot run again. */
void wdt_stop(void);

#ifdef ARLO_WDT_TEST_SEAM
/* Build-time test seam (compiled only with -DARLO_WDT_TEST_SEAM; not
 * part of the production API). The monitor parks on the condvar instead
 * of computing a timedwait deadline, and wdt_now_ms() reads a fake clock,
 * so a test drives every monitor decision deterministically:
 * - wdt_test_clock_enable(): activate the fake clock at start_ms and
 *   reset the park counter; call before wdt_start.
 * - wdt_test_clock_advance(): move the fake clock forward WITHOUT waking
 *   the monitor (models the monitor holding a stale clock view).
 * - wdt_test_poke(): wake the monitor so it re-evaluates the expiry
 *   predicate against the current fake clock.
 * - wdt_test_wait_parked(n): block until the monitor has parked in the
 *   wait at least n times (proves it re-evaluated); returns 0, or -1 if
 *   an internal 5 s hang guard expires (a test bug, never a race). */
void wdt_test_clock_enable(uint32_t start_ms);
void wdt_test_clock_advance(uint32_t delta_ms);
void wdt_test_poke(void);
int wdt_test_wait_parked(unsigned n);
#endif /* ARLO_WDT_TEST_SEAM */

#endif /* ARLO_SIM_WDT_H */
