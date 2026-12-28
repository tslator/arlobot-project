/* test_motor_hw.c — Unity suite for the PSoC 5LP motor adapter (bead
 * arlobot-v1o.2.1): adapters/psoc5/adapters/motor_hw.c compiled on the
 * host against the mocked Creator APIs in test/mocks/psoc5/ (L2 layer,
 * docs/design/psoc5-adapter-mapping.md §12.6). Asserts on the recorded
 * call sequence and last-written values only — never on timing.
 *
 * Coverage (bead acceptance): identity µs→compare mapping with left/right
 * isolation; saturating clamp (999→1000, 2001→2000, negative→1000, band
 * edges pass through); boot order (explicit center compare written after
 * Start, per wheel, both wheels); relay drives both enable pins and is
 * idempotent.
 */
#include "mock_psoc5.h"
#include "motor.h"
#include "motor_hw.h"
#include "unity.h"

void setUp(void) {
    mock_psoc_reset();
}

void tearDown(void) {}

/* Assert the recorded log equals the expected (event, value) pairs. */
static void assert_log(const int (*expected)[2], unsigned n) {
    TEST_ASSERT_EQUAL_UINT_MESSAGE(n, mock_psoc_log_len, "call log length");
    for (unsigned i = 0; i < n; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected[i][0], mock_psoc_log[i].event, "call log event");
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected[i][1], mock_psoc_log[i].value, "call log value");
    }
}

/* --- boot order ----------------------------------------------------------- */

/* Per wheel: Start, then the explicit center compare — the safety §3
 * center-before-active pair, both wheels, nothing else. */
static void test_boot_start_then_center_compare_per_wheel(void) {
    static const int expected[][2] = {
        {MOCK_PSOC_LEFT_PWM_START, -1},
        {MOCK_PSOC_LEFT_PWM_WRITE_COMPARE, MOTOR_PWM_CENTER_US},
        {MOCK_PSOC_RIGHT_PWM_START, -1},
        {MOCK_PSOC_RIGHT_PWM_WRITE_COMPARE, MOTOR_PWM_CENTER_US},
    };
    motor_hw_boot();
    assert_log(expected, 4);
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_CENTER_US, mock_psoc_left_compare);
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_CENTER_US, mock_psoc_right_compare);
    /* Boot must not touch the relay pins (they stay strong-low). */
    TEST_ASSERT_EQUAL_INT(0xFFFF, mock_psoc_left_enable_pin);
    TEST_ASSERT_EQUAL_INT(0xFFFF, mock_psoc_right_enable_pin);
}

/* --- identity mapping + left/right isolation ------------------------------ */

/* The port µs value maps 1:1 to the wheel's compare register (1 MHz PWM
 * clock); the other wheel is untouched. */
static void test_set_pwm_identity_left(void) {
    motor_hw_boot();
    mock_psoc_reset();
    motor_set_pwm(MOTOR_LEFT, 1620);
    static const int expected[][2] = {
        {MOCK_PSOC_LEFT_PWM_WRITE_COMPARE, 1620},
    };
    assert_log(expected, 1);
    TEST_ASSERT_EQUAL_INT(1620, mock_psoc_left_compare);
    TEST_ASSERT_EQUAL_INT(0xFFFF, mock_psoc_right_compare); /* untouched */
}

static void test_set_pwm_identity_right(void) {
    motor_hw_boot();
    mock_psoc_reset();
    motor_set_pwm(MOTOR_RIGHT, 1350);
    static const int expected[][2] = {
        {MOCK_PSOC_RIGHT_PWM_WRITE_COMPARE, 1350},
    };
    assert_log(expected, 1);
    TEST_ASSERT_EQUAL_INT(1350, mock_psoc_right_compare);
    TEST_ASSERT_EQUAL_INT(0xFFFF, mock_psoc_left_compare); /* untouched */
}

/* --- saturating clamp ------------------------------------------------------ */

/* One commanded value through motor_set_pwm; returns the recorded
 * compare value for `wheel`. */
static int command_once(motor_t wheel, int16_t pwm_us) {
    mock_psoc_reset();
    motor_set_pwm(wheel, pwm_us);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1u, mock_psoc_log_len, "one write");
    return wheel == MOTOR_LEFT ? mock_psoc_left_compare : mock_psoc_right_compare;
}

static void test_clamp_below_band_saturates_to_min(void) {
    motor_hw_boot();
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_MIN_US, command_once(MOTOR_LEFT, 999));
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_MIN_US, command_once(MOTOR_RIGHT, 999));
}

static void test_clamp_above_band_saturates_to_max(void) {
    motor_hw_boot();
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_MAX_US, command_once(MOTOR_LEFT, 2001));
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_MAX_US, command_once(MOTOR_RIGHT, 2001));
}

/* A negative int16 (core defect) saturates to the minimum — it must never
 * reach the uint16 register as a wrapped huge value, and must not stall
 * the tick (no assert, no reinterpretation). */
static void test_clamp_negative_saturates_to_min(void) {
    motor_hw_boot();
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_MIN_US, command_once(MOTOR_LEFT, -30000));
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_MIN_US, command_once(MOTOR_RIGHT, -1));
}

/* Band edges are commanded values, not clamp artifacts: they pass
 * through unchanged. */
static void test_clamp_band_edges_pass_through(void) {
    motor_hw_boot();
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_MIN_US, command_once(MOTOR_LEFT, 1000));
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_MAX_US, command_once(MOTOR_LEFT, 2000));
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_MIN_US, command_once(MOTOR_RIGHT, 1000));
    TEST_ASSERT_EQUAL_INT(MOTOR_PWM_MAX_US, command_once(MOTOR_RIGHT, 2000));
}

/* --- relay ----------------------------------------------------------------- */

/* One motor_set_relay call drives both HB-25 enable pins to the bool. */
static void test_relay_drives_both_pins(void) {
    motor_set_relay(true);
    static const int expected_on[][2] = {
        {MOCK_PSOC_LEFT_ENABLE_PIN_WRITE, 1},
        {MOCK_PSOC_RIGHT_ENABLE_PIN_WRITE, 1},
    };
    assert_log(expected_on, 2);
    TEST_ASSERT_EQUAL_INT(1, mock_psoc_left_enable_pin);
    TEST_ASSERT_EQUAL_INT(1, mock_psoc_right_enable_pin);

    motor_set_relay(false);
    TEST_ASSERT_EQUAL_INT(0, mock_psoc_left_enable_pin);
    TEST_ASSERT_EQUAL_INT(0, mock_psoc_right_enable_pin);
}

/* Repeated calls are idempotent: the pins track the bool and never
 * cross-wire; the estop path (false) works from any prior state. */
static void test_relay_idempotent(void) {
    motor_set_relay(true);
    motor_set_relay(true);
    TEST_ASSERT_EQUAL_INT(1, mock_psoc_left_enable_pin);
    TEST_ASSERT_EQUAL_INT(1, mock_psoc_right_enable_pin);
    TEST_ASSERT_EQUAL_UINT(4u, mock_psoc_log_len);

    motor_set_relay(false);
    motor_set_relay(false);
    TEST_ASSERT_EQUAL_INT(0, mock_psoc_left_enable_pin);
    TEST_ASSERT_EQUAL_INT(0, mock_psoc_right_enable_pin);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_boot_start_then_center_compare_per_wheel);
    RUN_TEST(test_set_pwm_identity_left);
    RUN_TEST(test_set_pwm_identity_right);
    RUN_TEST(test_clamp_below_band_saturates_to_min);
    RUN_TEST(test_clamp_above_band_saturates_to_max);
    RUN_TEST(test_clamp_negative_saturates_to_min);
    RUN_TEST(test_clamp_band_edges_pass_through);
    RUN_TEST(test_relay_drives_both_pins);
    RUN_TEST(test_relay_idempotent);
    return (int)UNITY_END();
}
