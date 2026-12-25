/* test_config.c — Unity suite for the core config store (protocol §7,
 * safety-v0 §7 ROM bounds, store-level scenario cases).
 *
 * The edge cases iterate the generated arlo_config_keys[] table itself,
 * so the suite cannot drift from the spec table: for every one of the 19
 * keys it checks the default on a fresh store, that min and max are
 * accepted inclusive, and that the adjacent float just outside each bound
 * (nextafterf) is rejected with the §7 action for that key family —
 * RATE_LIMIT for telem.*, BAD_PAYLOAD for everything else — leaving the
 * live value untouched (atomic reject).
 *
 * Also covered: unknown keys (incl. a telem-shaped but unknown id) ->
 * BAD_PAYLOAD on get and set; NaN rejected; explicit telem.* over-cap
 * RATE_LIMIT case; rejected sets leave every other key unchanged;
 * reset-to-defaults restores all 19 ROM defaults after arbitrary writes;
 * NULL-safety contract.
 *
 * Links libm ("m") for nextafterf only — host test binaries may link it;
 * arlobot_core itself never does.
 *
 * Spec scenario IDs: S14
 * Plan/decision IDs: A6
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "arlobot_codec.h"
#include "config.h"
#include "unity.h"

static arlo_config_t cfg;

/* The §7 action for a key family's bound violation: RATE_LIMIT for the
 * telem.* family (0x05xx), BAD_PAYLOAD elsewhere (safety-v0 §7). */
static arlo_cfg_result expected_reject(uint16_t key) {
    if ((key & 0xFF00U) == 0x0500U) {
        return ARLO_CFG_RATE_LIMIT;
    }
    return ARLO_CFG_BAD_PAYLOAD;
}

void setUp(void) {
    arlo_config_init(&cfg);
}

void tearDown(void) {}

/* ------------------------------------------------------------- defaults */

void test_defaults_match_generated_table(void) {
    for (size_t i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        float got = -1.0f;
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            ARLO_CFG_OK, arlo_config_get(&cfg, arlo_config_keys[i].key, &got), "get default");
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(arlo_config_keys[i].default_value, got,
                                        "fresh store holds ROM default");
    }
}

/* ------------------------------------------------- bound edges, all keys */

void test_bound_edges_in_out_per_key(void) {
    for (size_t i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        const arlo_config_key_t *k = &arlo_config_keys[i];
        arlo_cfg_result rej = expected_reject(k->key);
        float got = 0.0f;
        char msg[48];

        /* min and max accepted (inclusive bounds). */
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_CFG_OK, arlo_config_set(&cfg, k->key, k->min_value),
                                      "min accepted");
        (void)arlo_config_get(&cfg, k->key, &got);
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(k->min_value, got, "min applied");

        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_CFG_OK, arlo_config_set(&cfg, k->key, k->max_value),
                                      "max accepted");
        (void)arlo_config_get(&cfg, k->key, &got);
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(k->max_value, got, "max applied");

        /* one float below min: rejected, live value (max) untouched. */
        (void)snprintf(msg, sizeof(msg), "key 0x%04X below-min", (unsigned)k->key);
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            rej, arlo_config_set(&cfg, k->key, nextafterf(k->min_value, -INFINITY)), msg);
        (void)arlo_config_get(&cfg, k->key, &got);
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(k->max_value, got, "below-min leaves value");

        /* one float above max: rejected, live value still max. */
        (void)snprintf(msg, sizeof(msg), "key 0x%04X above-max", (unsigned)k->key);
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            rej, arlo_config_set(&cfg, k->key, nextafterf(k->max_value, INFINITY)), msg);
        (void)arlo_config_get(&cfg, k->key, &got);
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(k->max_value, got, "above-max leaves value");
    }
}

/* ---------------------------------------------------------- unknown keys */

void test_unknown_key_bad_payload(void) {
    static const uint16_t unknown[] = {0x0000U, 0x01FFU, 0x02FFU, 0x03FFU,
                                       0x04FFU, 0x05FFU, 0x0600U, 0xFFFFU};
    for (size_t i = 0; i < sizeof(unknown) / sizeof(unknown[0]); i++) {
        float got = 12345.0f;
        char msg[40];
        (void)snprintf(msg, sizeof(msg), "get 0x%04X", (unsigned)unknown[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_CFG_BAD_PAYLOAD, arlo_config_get(&cfg, unknown[i], &got),
                                      msg);
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(12345.0f, got, "get leaves out untouched");
        (void)snprintf(msg, sizeof(msg), "set 0x%04X", (unsigned)unknown[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_CFG_BAD_PAYLOAD, arlo_config_set(&cfg, unknown[i], 1.0f),
                                      msg);
    }
}

/* ------------------------------------------------- telem.* RATE_LIMIT */

void test_telem_over_cap_rate_limit(void) {
    float got = 0.0f;
    /* In-cap write first so the rejection's atomicity is observable. */
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_set(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 50.0f));
    /* Over the 50 Hz cap: RATE_LIMIT (not BAD_PAYLOAD), value untouched. */
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_RATE_LIMIT,
                          arlo_config_set(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 50.5f));
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        ARLO_CFG_OK, arlo_config_get(&cfg, ARLO_CFG_TELEM_STATUS_HZ, &got), "telem get");
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(50.0f, got, "over-cap rejected atomically");
    /* Below the 0 floor: the telem.* action column is RATE_LIMIT for any
     * bound violation. */
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_RATE_LIMIT,
                          arlo_config_set(&cfg, ARLO_CFG_TELEM_ODOM_HZ, -0.25f));
    /* 0 = off is inside bounds and must apply (telem off path). */
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_set(&cfg, ARLO_CFG_TELEM_ODOM_HZ, 0.0f));
    (void)arlo_config_get(&cfg, ARLO_CFG_TELEM_ODOM_HZ, &got);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.0f, got, "telem off applied");
}

/* ------------------------------------------------------ atomic rejects */

void test_rejected_set_leaves_store_untouched(void) {
    float before[ARLO_CFG_KEY_COUNT];
    float now = 0.0f;
    for (size_t i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        before[i] = cfg.values[i];
    }
    /* A valid write to one key... */
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_set(&cfg, ARLO_CFG_KIN_WHEEL_RADIUS, 0.1f));
    /* ...then every rejection kind must change nothing anywhere. */
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_BAD_PAYLOAD,
                          arlo_config_set(&cfg, ARLO_CFG_KIN_WHEEL_RADIUS, -1.0f));
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_BAD_PAYLOAD,
                          arlo_config_set(&cfg, ARLO_CFG_KIN_WHEEL_RADIUS, 0.6f));
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_BAD_PAYLOAD,
                          arlo_config_set(&cfg, ARLO_CFG_KIN_WHEEL_RADIUS, NAN));
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_BAD_PAYLOAD, arlo_config_set(&cfg, 0x7777U, 3.0f));
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_RATE_LIMIT,
                          arlo_config_set(&cfg, ARLO_CFG_TELEM_SAMPLE_HZ, 101.0f));
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(0.1f, cfg.values[arlo_config_index(ARLO_CFG_KIN_WHEEL_RADIUS)],
                                    "rejected set left the one valid write in place");
    cfg.values[arlo_config_index(ARLO_CFG_KIN_WHEEL_RADIUS)] =
        before[arlo_config_index(ARLO_CFG_KIN_WHEEL_RADIUS)];
    for (size_t i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(ARLO_CFG_OK,
                                      arlo_config_get(&cfg, arlo_config_keys[i].key, &now),
                                      "get after rejections");
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(before[i], now, "store fully untouched by rejections");
    }
}

/* ------------------------------------------------------------- reset */

void test_reset_restores_defaults(void) {
    /* Move a spread of keys off their defaults (edges and middles). */
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_set(&cfg, ARLO_CFG_PID_KP_L, 0.0f));
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_set(&cfg, ARLO_CFG_PID_KD_R, 99.5f));
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_set(&cfg, ARLO_CFG_KIN_CPR, 4096.0f));
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_set(&cfg, ARLO_CFG_TMO_CMD_S, 9.9f));
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_OK, arlo_config_set(&cfg, ARLO_CFG_TELEM_STATUS_HZ, 0.0f));
    arlo_config_reset(&cfg);
    for (size_t i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        TEST_ASSERT_EQUAL_FLOAT_MESSAGE(arlo_config_keys[i].default_value, cfg.values[i],
                                        "reset restores ROM default");
    }
}

/* --------------------------------------------------------- null safety */

void test_null_safety(void) {
    float got = 7.0f;
    arlo_config_init(NULL); /* no-op */
    arlo_config_reset(NULL);
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_BAD_PAYLOAD, arlo_config_get(NULL, ARLO_CFG_PID_KP_L, &got));
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_BAD_PAYLOAD, arlo_config_get(&cfg, ARLO_CFG_PID_KP_L, NULL));
    TEST_ASSERT_EQUAL_INT(ARLO_CFG_BAD_PAYLOAD, arlo_config_set(NULL, ARLO_CFG_PID_KP_L, 1.0f));
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(2.95f, cfg.values[arlo_config_index(ARLO_CFG_PID_KP_L)],
                                    "null set touched nothing");
    TEST_ASSERT_EQUAL_INT(-1, arlo_config_index(0xBEEFU));
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_defaults_match_generated_table);
    RUN_CASE(test_bound_edges_in_out_per_key);
    RUN_CASE(test_unknown_key_bad_payload);
    RUN_CASE(test_telem_over_cap_rate_limit);
    RUN_CASE(test_rejected_set_leaves_store_untouched);
    RUN_CASE(test_reset_restores_defaults);
    RUN_CASE(test_null_safety);
    return (int)UNITY_END();
}
