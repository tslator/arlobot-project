/* adapters/sim/wdt.c — sim watchdog-timer monitor (contract in wdt.h).
 * Adapters may use libc/POSIX.
 *
 * All cross-thread state is guarded by one mutex; the monitor waits on a
 * condvar with a CLOCK_MONOTONIC condattr (no poll loop). The compound
 * {clock read, last_feed read, compare} always happens under the lock, so
 * an interleaved feed can never wrap the unsigned delta (the late-feed
 * defect in docs/design/wdt-sim-race-fix.md §1 D2).
 */
#define _POSIX_C_SOURCE 200809L

#include "wdt.h"

#include <errno.h>
#include <pthread.h>
#include <time.h>

#ifdef ARLO_WDT_TEST_SEAM
/* Build-time test seam (see wdt.h): a fake millisecond clock replaces the
 * real one, and the monitor parks on the condvar instead of computing a
 * timedwait deadline, so tests drive every monitor decision with no
 * wall-clock sleeps. All fields are guarded by g_wdt.mutex (declared
 * below); g_park_cond uses the same CLOCK_MONOTONIC condattr (see
 * wdt_init). */
static int g_fake_clock;
static uint32_t g_fake_now_ms;
static pthread_cond_t g_park_cond;
static unsigned g_park_count;
#endif

/* Monotonic ms clock truncated to uint32 (wraps every ~49.7 days; the
 * timeout compare uses wrap-safe delta math). Under the test seam the
 * caller holds g_wdt.mutex and the fake clock is active (the seam tests
 * always enable it before wdt_start), so reading it here is safe. */
static uint32_t wdt_now_ms(void) {
#ifdef ARLO_WDT_TEST_SEAM
    if (g_fake_clock) {
        return g_fake_now_ms;
    }
#endif
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000U + (uint64_t)(ts.tv_nsec / 1000000L));
}

/* Every field below is guarded by `mutex` except `thread`/`started`,
 * which only the control thread touches (wdt_start/wdt_stop contract)
 * but are kept under the lock for uniformity. */
static struct {
    pthread_mutex_t mutex;
    pthread_cond_t cond; /* CLOCK_MONOTONIC condattr (see wdt_init) */
    pthread_t thread;
    int started; /* thread is live (owned by wdt_start/wdt_stop) */
    int running; /* monitor loop keeps going */
    int expired; /* latches until wdt_start */
    uint32_t timeout_ms;
    uint32_t last_feed_ms;
    wdt_expired_fn on_expiry;
    void *user;
} g_wdt;

static pthread_once_t g_once = PTHREAD_ONCE_INIT;

/* The condvar needs a CLOCK_MONOTONIC condattr so its absolute timeouts
 * share the clock wdt_now_ms() uses; PTHREAD_COND_INITIALIZER cannot
 * carry an attr, so initialize lazily on first public call. */
static void wdt_init(void) {
    pthread_condattr_t attr;
    pthread_mutex_init(&g_wdt.mutex, NULL);
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_wdt.cond, &attr);
#ifdef ARLO_WDT_TEST_SEAM
    pthread_cond_init(&g_park_cond, &attr);
#endif
    pthread_condattr_destroy(&attr);
}

/* Monitor loop: waits until the current deadline (last_feed_ms +
 * timeout_ms) or until wdt_stop clears `running`. Every decision is
 * re-evaluated under the lock after each wake (timeout, feed broadcast,
 * stop broadcast, or spurious). On expiry it latches `expired` under the
 * lock, then invokes the callback exactly once OUTSIDE the lock (NULL
 * on_expiry is skipped). If wdt_stop clears `running` before the expiry
 * check wins, the loop exits without latching and no callback runs;
 * either winner is legal (plan §2 D-B). */
static void *wdt_thread(void *arg) {
    (void)arg;
    int expired = 0;
    wdt_expired_fn cb = NULL;
    void *user = NULL;

    pthread_mutex_lock(&g_wdt.mutex);
    while (g_wdt.running) {
#ifdef ARLO_WDT_TEST_SEAM
        uint32_t now = wdt_now_ms();
        if ((uint32_t)(now - g_wdt.last_feed_ms) >= g_wdt.timeout_ms) {
            g_wdt.expired = 1;
            expired = 1;
            break;
        }
        /* Seam mode: park until the test changes state (clock advance +
         * poke, feed, or stop). The park count + signal let tests prove
         * the monitor re-evaluated the predicate before proceeding. */
        g_park_count++;
        pthread_cond_broadcast(&g_park_cond);
        pthread_cond_wait(&g_wdt.cond, &g_wdt.mutex);
#else
        struct timespec deadline;
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        uint32_t now =
            (uint32_t)((uint64_t)deadline.tv_sec * 1000U + (uint64_t)(deadline.tv_nsec / 1000000L));
        if ((uint32_t)(now - g_wdt.last_feed_ms) >= g_wdt.timeout_ms) {
            g_wdt.expired = 1;
            expired = 1;
            break;
        }
        /* Here delta < timeout, so the wrap-safe remaining time is
         * (last_feed_ms + timeout_ms) - now, which is > 0. Add it to the
         * full-resolution clock reading to get the absolute wake time. */
        uint32_t remaining_ms = (uint32_t)((g_wdt.last_feed_ms + g_wdt.timeout_ms) - now);
        deadline.tv_sec += (time_t)(remaining_ms / 1000U);
        deadline.tv_nsec += (long)(remaining_ms % 1000U) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec += 1;
            deadline.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&g_wdt.cond, &g_wdt.mutex, &deadline);
#endif
    }
    if (expired) {
        cb = g_wdt.on_expiry;
        user = g_wdt.user;
    }
    pthread_mutex_unlock(&g_wdt.mutex);

    if (expired && cb != NULL) {
        cb(user);
    }
    return NULL;
}

int wdt_start(uint32_t timeout_ms, wdt_expired_fn on_expiry, void *user) {
    int rc;

    wdt_stop();
    pthread_once(&g_once, wdt_init);
    pthread_mutex_lock(&g_wdt.mutex);
    g_wdt.timeout_ms = timeout_ms;
    g_wdt.on_expiry = on_expiry;
    g_wdt.user = user;
    g_wdt.expired = 0;
    g_wdt.running = 1;
    g_wdt.last_feed_ms = wdt_now_ms();
    g_wdt.started = 1;
    pthread_mutex_unlock(&g_wdt.mutex);
    rc = pthread_create(&g_wdt.thread, NULL, wdt_thread, NULL);
    if (rc != 0) {
        pthread_mutex_lock(&g_wdt.mutex);
        g_wdt.running = 0;
        g_wdt.started = 0;
        pthread_mutex_unlock(&g_wdt.mutex);
        errno = rc; /* pthread_create returns errors instead of setting errno */
        return -1;
    }
    return 0;
}

/* Strict-window feed (plan §2 D-A): record the timestamp under the lock
 * and only accept it while the current window is still open. A feed that
 * arrives after the window closed cannot extend a passed deadline, even
 * if the monitor has not reached its decision yet — matching hardware,
 * where only a refresh before counter overflow defeats the reset. */
void wdt_feed(void) {
    pthread_once(&g_once, wdt_init);
    pthread_mutex_lock(&g_wdt.mutex);
    if (!g_wdt.expired && g_wdt.running) {
        uint32_t now = wdt_now_ms();
        if ((uint32_t)(now - g_wdt.last_feed_ms) < g_wdt.timeout_ms) {
            g_wdt.last_feed_ms = now;
            pthread_cond_broadcast(&g_wdt.cond);
        }
    }
    pthread_mutex_unlock(&g_wdt.mutex);
}

bool wdt_expired(void) {
    bool expired;
    pthread_once(&g_once, wdt_init);
    pthread_mutex_lock(&g_wdt.mutex);
    expired = g_wdt.expired != 0;
    pthread_mutex_unlock(&g_wdt.mutex);
    return expired;
}

void wdt_stop(void) {
    pthread_once(&g_once, wdt_init);
    pthread_mutex_lock(&g_wdt.mutex);
    if (!g_wdt.started) {
        pthread_mutex_unlock(&g_wdt.mutex);
        return;
    }
    g_wdt.running = 0;
    pthread_cond_broadcast(&g_wdt.cond);
    pthread_mutex_unlock(&g_wdt.mutex);
    /* Join OUTSIDE the lock (plan §2 D-C): if expiry won the race, the
     * callback may still be running; the join waits for it to finish, so
     * after wdt_stop returns the callback cannot run again. */
    pthread_join(g_wdt.thread, NULL);
    pthread_mutex_lock(&g_wdt.mutex);
    g_wdt.started = 0;
    pthread_mutex_unlock(&g_wdt.mutex);
}

#ifdef ARLO_WDT_TEST_SEAM
/* --- test seam (see wdt.h): test-driven monitor decisions, no sleeps --- */

void wdt_test_clock_enable(uint32_t start_ms) {
    pthread_once(&g_once, wdt_init);
    pthread_mutex_lock(&g_wdt.mutex);
    g_fake_clock = 1;
    g_fake_now_ms = start_ms;
    g_park_count = 0;
    pthread_mutex_unlock(&g_wdt.mutex);
}

void wdt_test_clock_advance(uint32_t delta_ms) {
    pthread_mutex_lock(&g_wdt.mutex);
    g_fake_now_ms += delta_ms; /* no broadcast: the monitor keeps its stale view */
    pthread_mutex_unlock(&g_wdt.mutex);
}

void wdt_test_poke(void) {
    pthread_mutex_lock(&g_wdt.mutex);
    pthread_cond_broadcast(&g_wdt.cond);
    pthread_mutex_unlock(&g_wdt.mutex);
}

int wdt_test_wait_parked(unsigned n) {
    struct timespec deadline;
    int rc = 0;
    pthread_mutex_lock(&g_wdt.mutex);
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += 5; /* hang guard only; a healthy seam parks instantly */
    while (g_park_count < n && rc == 0) {
        rc = pthread_cond_timedwait(&g_park_cond, &g_wdt.mutex, &deadline);
    }
    pthread_mutex_unlock(&g_wdt.mutex);
    return rc == 0 ? 0 : -1;
}
#endif /* ARLO_WDT_TEST_SEAM */
