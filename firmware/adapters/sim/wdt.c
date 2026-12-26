/* adapters/sim/wdt.c — sim watchdog-timer monitor (contract in wdt.h).
 * Adapters may use libc/POSIX.
 */
#define _POSIX_C_SOURCE 200809L

#include "wdt.h"

#include <errno.h>
#include <pthread.h>
#include <time.h>

/* Monotonic ms clock truncated to uint32 (wraps every ~49.7 days; the
 * timeout compare uses wrap-safe delta math). */
static uint32_t wdt_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000U + (uint64_t)(ts.tv_nsec / 1000000L));
}

static struct {
    pthread_t thread;
    int started;          /* thread is live (owned by wdt_start/wdt_stop) */
    volatile int running; /* thread loop keeps going */
    volatile int expired; /* latches until wdt_start */
    uint32_t timeout_ms;
    volatile uint32_t last_feed_ms;
    wdt_expired_fn on_expiry;
    void *user;
} g_wdt;

/* Monitor loop: polls every 5 ms for a missed feed. On expiry it latches
 * the expired flag and exits; the callback then runs exactly once (NULL
 * on_expiry is skipped). If wdt_stop clears `running` before the expiry
 * check wins, the loop exits without latching and no callback runs. */
static void *wdt_thread(void *arg) {
    (void)arg;
    while (g_wdt.running) {
        uint32_t now = wdt_now_ms();
        if ((uint32_t)(now - g_wdt.last_feed_ms) >= g_wdt.timeout_ms) {
            g_wdt.expired = 1;
            break;
        }
        {
            struct timespec nap = {0, 5 * 1000 * 1000}; /* 5 ms poll */
            nanosleep(&nap, NULL);
        }
    }
    if (g_wdt.expired && g_wdt.on_expiry != NULL) {
        g_wdt.on_expiry(g_wdt.user);
    }
    return NULL;
}

int wdt_start(uint32_t timeout_ms, wdt_expired_fn on_expiry, void *user) {
    int rc;

    wdt_stop();
    g_wdt.timeout_ms = timeout_ms;
    g_wdt.on_expiry = on_expiry;
    g_wdt.user = user;
    g_wdt.expired = 0;
    g_wdt.running = 1;
    g_wdt.last_feed_ms = wdt_now_ms();
    rc = pthread_create(&g_wdt.thread, NULL, wdt_thread, NULL);
    if (rc != 0) {
        g_wdt.running = 0;
        errno = rc; /* pthread_create returns errors instead of setting errno */
        return -1;
    }
    g_wdt.started = 1;
    return 0;
}

void wdt_feed(void) {
    g_wdt.last_feed_ms = wdt_now_ms();
}

bool wdt_expired(void) {
    return g_wdt.expired != 0;
}

void wdt_stop(void) {
    if (!g_wdt.started) {
        return;
    }
    g_wdt.running = 0;
    pthread_join(g_wdt.thread, NULL);
    g_wdt.started = 0;
}
