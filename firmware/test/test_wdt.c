/* test_wdt.c — Unity suite for the sim WDT monitor.

 * Two build variants share this file:
 * - test_wdt (default): wall-clock tests of the real timedwait path —
 *   feeding prevents expiry, a silent loop expires exactly once, restart
 *   re-arms. Timeouts carry 5-10x margins; define ARLO_WDT_TEST_SCALE=n
 *   to scale all wall-clock durations for sanitizer slowdown.
 * - test_wdt_seam (-DARLO_WDT_TEST_SEAM): deterministic tests that drive
 *   every monitor decision through the wdt.h test seam (fake clock +
 *   park handshake) — no wall-clock sleeps in the timing logic. Covers
 *   the strict-window boundaries (deadline-1 defeats, deadline+1 does
 *   not — the late-feed regression), stop-vs-expiry, and the
 *   callback/user lifetime contract (join waits for the callback).
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "unity.h"
#include "wdt.h"

#ifndef ARLO_WDT_TEST_SCALE
#define ARLO_WDT_TEST_SCALE 1
#endif
#define TEST_MS(x) ((x) * ARLO_WDT_TEST_SCALE)

/* Callback firing counter: incremented on the monitor thread, read on
 * the test thread — must be atomic (the plain volatile it replaces was
 * the same D1 data race the monitor fix removed). */
static _Atomic int g_cb_count;

#ifdef ARLO_WDT_TEST_SEAM

/* ---- deterministic seam tests: no wall-clock timing ---- */

/* Bounded wait on a test condvar: returns true when *flag reaches want
 * within `limit_ms` of wall-clock time. This is event synchronization
 * (never a timing assumption): a healthy monitor signals instantly; the
 * bound only converts a broken monitor into a test failure instead of a
 * hang. The condvar must use a CLOCK_MONOTONIC condattr. */
static bool cond_wait_until(pthread_mutex_t *m, pthread_cond_t *c, const int *flag, int want,
                            long limit_ms) {
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += limit_ms / 1000;
    deadline.tv_nsec += (limit_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000L;
    }
    while (*flag != want) {
        if (pthread_cond_timedwait(c, m, &deadline) == ETIMEDOUT) {
            return false;
        }
    }
    return true;
}

/* Callback/user-data lifetime fixture: the callback signals "entered",
 * blocks until released, then performs its LAST write through the user
 * pointer before returning. The test frees the user object only after
 * wdt_stop() returns, so if the join ever failed to wait for the
 * callback, the final write races the free (ASan/UBSan catch it) and
 * ctx.finished would still be 0 when asserted right after stop. */
typedef struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    int entered;
    int release;
    int finished;
} cb_ctx;

/* The live ctx (if any) so tearDown can release a blocked callback even
 * when an assertion longjmp'd past the test's own release — otherwise
 * wdt_stop's join would hang and mask the real failure. */
static cb_ctx *g_live_ctx;

static void blocking_cb(void *user) {
    cb_ctx *ctx = user;
    atomic_fetch_add(&g_cb_count, 1);
    pthread_mutex_lock(&ctx->m);
    ctx->entered = 1;
    pthread_cond_broadcast(&ctx->c);
    while (!ctx->release) {
        pthread_cond_wait(&ctx->c, &ctx->m);
    }
    ctx->finished = 1; /* last touch of user, after release */
    pthread_cond_broadcast(&ctx->c);
    pthread_mutex_unlock(&ctx->m);
}

static void ctx_init(cb_ctx *ctx) {
    pthread_condattr_t attr;
    pthread_mutex_init(&ctx->m, NULL);
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&ctx->c, &attr);
    pthread_condattr_destroy(&attr);
    ctx->entered = 0;
    ctx->release = 0;
    ctx->finished = 0;
    g_live_ctx = ctx;
}

static void ctx_release(cb_ctx *ctx) {
    pthread_mutex_lock(&ctx->m);
    ctx->release = 1;
    pthread_cond_broadcast(&ctx->c);
    pthread_mutex_unlock(&ctx->m);
    g_live_ctx = NULL;
}

static void ctx_wait_entered(cb_ctx *ctx) {
    pthread_mutex_lock(&ctx->m);
    int ok = cond_wait_until(&ctx->m, &ctx->c, &ctx->entered, 1, 5000);
    pthread_mutex_unlock(&ctx->m);
    TEST_ASSERT_TRUE_MESSAGE(ok, "callback never entered");
}

#endif /* ARLO_WDT_TEST_SEAM */

void setUp(void) {
    atomic_store(&g_cb_count, 0);
}

void tearDown(void) {
#ifdef ARLO_WDT_TEST_SEAM
    if (g_live_ctx != NULL) {
        ctx_release(g_live_ctx); /* unblock a callback left by a failed assert */
    }
#endif
    wdt_stop();
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

#ifdef ARLO_WDT_TEST_SEAM

/* Advance the fake clock (0 = no advance) and force the monitor to
 * re-evaluate; then wait until it has parked `parks` times, proving the
 * expiry decision ran against the new clock. */
static void poke_and_park(uint32_t advance_ms, unsigned parks) {
    if (advance_ms != 0U) {
        wdt_test_clock_advance(advance_ms);
    }
    wdt_test_poke();
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, wdt_test_wait_parked(parks), "monitor never parked");
}

/* No feed: expiry fires exactly at the timeout boundary (delta ==
 * timeout), latches, and the callback runs exactly once. */
void test_seam_no_feed_expires_at_exact_timeout(void) {
    cb_ctx ctx;
    ctx_init(&ctx);
    wdt_test_clock_enable(5000);
    TEST_ASSERT_EQUAL_INT(0, wdt_start(1000, blocking_cb, &ctx));
    TEST_ASSERT_EQUAL_INT(0, wdt_test_wait_parked(1));

    poke_and_park(999, 2);
    TEST_ASSERT_FALSE(wdt_expired()); /* one ms short: still open */

    poke_and_park(1, 0); /* delta == timeout exactly: monitor latches and exits */
    ctx_wait_entered(&ctx);
    TEST_ASSERT_TRUE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(1, atomic_load(&g_cb_count));

    ctx_release(&ctx);
    wdt_stop();
    TEST_ASSERT_EQUAL_INT(1, ctx.finished);
    /* Dead monitor: poking cannot fire a second callback. */
    wdt_test_clock_advance(10000);
    wdt_test_poke();
    TEST_ASSERT_EQUAL_INT(1, atomic_load(&g_cb_count));
}

/* Strict window: a feed at deadline-1 restarts the window and defeats
 * expiry at the old deadline; the new deadline still fires. */
void test_seam_feed_at_deadline_minus_1_defeats(void) {
    cb_ctx ctx;
    ctx_init(&ctx);
    wdt_test_clock_enable(0);
    TEST_ASSERT_EQUAL_INT(0, wdt_start(1000, blocking_cb, &ctx));
    TEST_ASSERT_EQUAL_INT(0, wdt_test_wait_parked(1));

    poke_and_park(999, 2); /* one ms before the deadline */
    wdt_feed();            /* inside the window: accepted, re-arms */
    TEST_ASSERT_EQUAL_INT(0, wdt_test_wait_parked(3));

    poke_and_park(1, 4); /* old deadline: delta is 1 against the feed */
    TEST_ASSERT_FALSE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(0, atomic_load(&g_cb_count));

    poke_and_park(999, 0); /* new last_feed + timeout: fires */
    ctx_wait_entered(&ctx);
    TEST_ASSERT_TRUE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(1, atomic_load(&g_cb_count));

    ctx_release(&ctx);
    wdt_stop();
    TEST_ASSERT_EQUAL_INT(1, ctx.finished);
}

/* Late-feed regression (plan §1 D2 / §2 D-A): a feed timestamped after
 * the window closed must NOT defeat expiry, even while the monitor is
 * still parked on its stale clock view (the interleaving that used to
 * wrap the unsigned delta). If the feed wrongly re-armed the window,
 * the callback would never enter and the bounded wait fails the test. */
void test_seam_feed_at_deadline_plus_1_does_not_defeat(void) {
    cb_ctx ctx;
    ctx_init(&ctx);
    wdt_test_clock_enable(0);
    TEST_ASSERT_EQUAL_INT(0, wdt_start(1000, blocking_cb, &ctx));
    TEST_ASSERT_EQUAL_INT(0, wdt_test_wait_parked(1));

    wdt_test_clock_advance(1001); /* window closed; monitor not yet woken */
    wdt_feed();                   /* strict window: rejected, no broadcast */

    wdt_test_poke(); /* monitor now sees delta 1001 >= timeout */
    ctx_wait_entered(&ctx);
    TEST_ASSERT_TRUE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(1, atomic_load(&g_cb_count));

    ctx_release(&ctx);
    wdt_stop();
    TEST_ASSERT_EQUAL_INT(1, ctx.finished);
}

/* Counts firings without touching user: safe where the callback must
 * NOT fire even if the monitor misbehaves. */
static void count_cb(void *user) {
    (void)user;
    atomic_fetch_add(&g_cb_count, 1);
}

/* Stop-wins: clearing the clock past the deadline but stopping BEFORE
 * the monitor is ever woken means the monitor exits on running==0 —
 * no latch, no callback. */
void test_seam_stop_before_wake_is_clean(void) {
    wdt_test_clock_enable(0);
    TEST_ASSERT_EQUAL_INT(0, wdt_start(1000, count_cb, NULL));
    TEST_ASSERT_EQUAL_INT(0, wdt_test_wait_parked(1));

    wdt_test_clock_advance(1000); /* deadline reached, monitor never poked */
    wdt_stop();
    TEST_ASSERT_FALSE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(0, atomic_load(&g_cb_count));
}

/* Expiry-wins: once the callback has entered, stop() must wait it out
 * (join outside the lock), and exactly one legal outcome occurred —
 * latch + callback, never the clean-stop shape. */
void test_seam_stop_after_expiry_waits_callback(void) {
    cb_ctx ctx;
    ctx_init(&ctx);
    wdt_test_clock_enable(0);
    TEST_ASSERT_EQUAL_INT(0, wdt_start(1000, blocking_cb, &ctx));
    TEST_ASSERT_EQUAL_INT(0, wdt_test_wait_parked(1));

    poke_and_park(1000, 0);
    ctx_wait_entered(&ctx);
    TEST_ASSERT_TRUE(wdt_expired()); /* expiry won: latch is set */

    ctx_release(&ctx);
    wdt_stop(); /* join waits for the in-flight callback */
    TEST_ASSERT_EQUAL_INT(1, ctx.finished);
    TEST_ASSERT_EQUAL_INT(1, atomic_load(&g_cb_count));
    TEST_ASSERT_TRUE(wdt_expired()); /* still latched after stop */
}

/* Callback/user lifetime: user data is freed only after wdt_stop()
 * returns; the callback's final write through the pointer must have
 * completed by then (join outside the lock). Heap-allocated so ASan
 * catches a use-after-free if the join ever stops waiting. */
void test_seam_callback_lifetime_join_waits(void) {
    cb_ctx *ctx = calloc(1, sizeof(*ctx));
    TEST_ASSERT_NOT_NULL(ctx);
    ctx_init(ctx);
    wdt_test_clock_enable(0);
    TEST_ASSERT_EQUAL_INT(0, wdt_start(1000, blocking_cb, ctx));
    TEST_ASSERT_EQUAL_INT(0, wdt_test_wait_parked(1));

    poke_and_park(1000, 0);
    ctx_wait_entered(ctx);

    ctx_release(ctx);
    wdt_stop();
    TEST_ASSERT_EQUAL_INT(1, ctx->finished); /* callback completed pre-join-return */
    free(ctx);                               /* safe only because the join waited */
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_seam_no_feed_expires_at_exact_timeout);
    RUN_CASE(test_seam_feed_at_deadline_minus_1_defeats);
    RUN_CASE(test_seam_feed_at_deadline_plus_1_does_not_defeat);
    RUN_CASE(test_seam_stop_before_wake_is_clean);
    RUN_CASE(test_seam_stop_after_expiry_waits_callback);
    RUN_CASE(test_seam_callback_lifetime_join_waits);
    return (int)UNITY_END();
}

#else /* !ARLO_WDT_TEST_SEAM — wall-clock tests of the real timedwait path */

static void plain_cb(void *user) {
    (void)user;
    atomic_fetch_add(&g_cb_count, 1);
}

/* Sleeps ms milliseconds via nanosleep; used to advance past a watchdog
 * timeout window. Touches no test state. */
static void sleep_ms(uint32_t ms) {
    struct timespec ts = {(time_t)(ms / 1000U), (long)(ms % 1000U) * 1000000L};
    nanosleep(&ts, NULL);
}

/* A fed watchdog never expires (models the healthy 50 Hz superloop). */
void test_feeding_prevents_expiry(void) {
    TEST_ASSERT_EQUAL_INT(0, wdt_start(TEST_MS(100), plain_cb, NULL));
    for (int i = 0; i < 40; i++) {
        wdt_feed();
        sleep_ms(TEST_MS(10));
    }
    TEST_ASSERT_FALSE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(0, atomic_load(&g_cb_count));
}

/* A silent watchdog expires once and fires the callback once. */
void test_expiry_without_feed(void) {
    TEST_ASSERT_EQUAL_INT(0, wdt_start(TEST_MS(60), plain_cb, NULL));
    sleep_ms(TEST_MS(300));
    TEST_ASSERT_TRUE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(1, atomic_load(&g_cb_count));
    sleep_ms(TEST_MS(100));
    TEST_ASSERT_EQUAL_INT(1, atomic_load(&g_cb_count)); /* exactly once, not per-poll */
}

/* Restarting re-arms: the latch clears and a fresh window starts. */
void test_restart_clears_latch(void) {
    TEST_ASSERT_EQUAL_INT(0, wdt_start(TEST_MS(50), plain_cb, NULL));
    sleep_ms(TEST_MS(200));
    TEST_ASSERT_TRUE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(0, wdt_start(TEST_MS(500), plain_cb, NULL));
    TEST_ASSERT_FALSE(wdt_expired());
    sleep_ms(TEST_MS(100));
    TEST_ASSERT_FALSE(wdt_expired()); /* still within the new window */
    TEST_ASSERT_EQUAL_INT(1, atomic_load(&g_cb_count));
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_feeding_prevents_expiry);
    RUN_CASE(test_expiry_without_feed);
    RUN_CASE(test_restart_clears_latch);
    return (int)UNITY_END();
}

#endif /* ARLO_WDT_TEST_SEAM */
