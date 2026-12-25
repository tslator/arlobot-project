/* test_wdt.c — Unity suite for the sim WDT monitor: feeding prevents
 * expiry; a silent loop expires exactly once and fires the callback;
 * restart clears the latch.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#include "unity.h"
#include "wdt.h"

static volatile int g_cb_count;

/* Sleeps ms milliseconds via nanosleep; used to advance past a watchdog
 * timeout window. Touches no test state. */
static void sleep_ms(uint32_t ms) {
    struct timespec ts = {(time_t)(ms / 1000U), (long)(ms % 1000U) * 1000000L};
    nanosleep(&ts, NULL);
}

/* Watchdog expiry callback: increments g_cb_count so tests can count
 * firings. Runs on the monitor thread (see wdt.h), so it touches only the
 * one volatile counter. */
static void expiry_cb(void *user) {
    (void)user;
    g_cb_count++;
}

void setUp(void) {
    g_cb_count = 0;
}

void tearDown(void) {
    wdt_stop();
}

/* A fed watchdog never expires (models the healthy 50 Hz superloop). */
void test_feeding_prevents_expiry(void) {
    TEST_ASSERT_EQUAL_INT(0, wdt_start(100, expiry_cb, NULL));
    for (int i = 0; i < 40; i++) {
        wdt_feed();
        sleep_ms(10);
    }
    TEST_ASSERT_FALSE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(0, g_cb_count);
}

/* A silent watchdog expires once and fires the callback once. */
void test_expiry_without_feed(void) {
    TEST_ASSERT_EQUAL_INT(0, wdt_start(60, expiry_cb, NULL));
    sleep_ms(300);
    TEST_ASSERT_TRUE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(1, g_cb_count);
    sleep_ms(100);
    TEST_ASSERT_EQUAL_INT(1, g_cb_count); /* exactly once, not per-poll */
}

/* Restarting re-arms: the latch clears and a fresh window starts. */
void test_restart_clears_latch(void) {
    TEST_ASSERT_EQUAL_INT(0, wdt_start(50, expiry_cb, NULL));
    sleep_ms(200);
    TEST_ASSERT_TRUE(wdt_expired());
    TEST_ASSERT_EQUAL_INT(0, wdt_start(500, expiry_cb, NULL));
    TEST_ASSERT_FALSE(wdt_expired());
    sleep_ms(100);
    TEST_ASSERT_FALSE(wdt_expired()); /* still within the new window */
    TEST_ASSERT_EQUAL_INT(1, g_cb_count);
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_feeding_prevents_expiry);
    RUN_CASE(test_expiry_without_feed);
    RUN_CASE(test_restart_clears_latch);
    return (int)UNITY_END();
}
