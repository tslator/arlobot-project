/* test_encoder_hw.c — Unity suite for the PSoC 5LP encoder adapter (bead
 * arlobot-v1o.2.2): adapters/psoc5/adapters/encoder_hw.c compiled on the
 * host against the mocked Creator APIs in test/mocks/psoc5/ (L2 layer,
 * docs/design/psoc5-adapter-mapping.md §10). Asserts on the recorded
 * call sequence and values only — never on timing.
 *
 * Coverage (bead acceptance): get_counts returns the component value
 * times the per-wheel sign (both +1 until the F4 hand-spin resolves
 * §10.6) with left/right isolation and negative pass-through; clear
 * zeroes only the selected wheel; boot order (Encoder_Clock_Start
 * exactly once before both QuadDec_Start calls, then both INVALID_IN
 * masks); the ISR-marker INVALID_IN counter (encoder_hw_isr_note, the
 * code the generated ..._ISR_END markers call) increments only when
 * the injected ISR status carries the INVALID_IN bit, and that the
 * diagnostic reset clears both wheels.
 */
#include "encoder.h"
#include "encoder_hw.h"
#include "mock_psoc5.h"
#include "project.h"
#include "unity.h"

void setUp(void) {
    mock_psoc_reset();
    encoder_hw_invalid_in_reset();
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

/* Encoder_Clock_Start exactly once, before both QuadDec_Start calls,
 * then the INVALID_IN interrupt mask on both wheels — nothing else.
 * The full-log assertion pins "exactly once" and the ordering. */
static void test_boot_clock_then_both_quaddec_then_masks(void) {
    static const int expected[][2] = {
        {MOCK_PSOC_ENCODER_CLOCK_START, -1},          {MOCK_PSOC_LEFT_QUADDEC_START, -1},
        {MOCK_PSOC_RIGHT_QUADDEC_START, -1},          {MOCK_PSOC_LEFT_QUADDEC_SET_INT_MASK, 0x08},
        {MOCK_PSOC_RIGHT_QUADDEC_SET_INT_MASK, 0x08},
    };
    encoder_hw_boot();
    assert_log(expected, 5);
    TEST_ASSERT_EQUAL_INT(0x08, mock_psoc_left_int_mask);
    TEST_ASSERT_EQUAL_INT(0x08, mock_psoc_right_int_mask);
}

/* --- get_counts: sign application + left/right isolation ------------------ */

/* Positive counts pass through the per-wheel sign (+1 for both wheels
 * until the F4 hand-spin, §10.6); each read takes its own wheel's value
 * — a cross-wire would show up as a value mismatch here. */
static void test_get_counts_positive_per_wheel(void) {
    mock_psoc_left_counter = 12345;
    mock_psoc_right_counter = 678;
    TEST_ASSERT_EQUAL_INT32_MESSAGE(12345, encoder_get_counts(ENCODER_LEFT), "left value");
    TEST_ASSERT_EQUAL_INT32_MESSAGE(678, encoder_get_counts(ENCODER_RIGHT), "right value");
}

/* Negative counter values pass through with the sign applied (sign +1
 * keeps them negative — the port's free-running signed i32). */
static void test_get_counts_negative_pass_through(void) {
    mock_psoc_left_counter = -5678;
    mock_psoc_right_counter = -1;
    TEST_ASSERT_EQUAL_INT32_MESSAGE(-5678, encoder_get_counts(ENCODER_LEFT), "left negative");
    TEST_ASSERT_EQUAL_INT32_MESSAGE(-1, encoder_get_counts(ENCODER_RIGHT), "right negative");
}

/* Extreme snapshot values (raw 16-bit limits are unreachable through
 * the component, but the adapter must not reinterpret anything): the
 * full int32 range passes through. */
static void test_get_counts_extremes_pass_through(void) {
    mock_psoc_left_counter = 2147483647;
    mock_psoc_right_counter = -2147483647 - 1;
    TEST_ASSERT_EQUAL_INT32_MESSAGE(2147483647, encoder_get_counts(ENCODER_LEFT), "left max");
    TEST_ASSERT_EQUAL_INT32_MESSAGE(-2147483647 - 1, encoder_get_counts(ENCODER_RIGHT),
                                    "right min");
}

/* --- clear: only the selected wheel ---------------------------------------- */

/* encoder_clear(LEFT) writes SetCounter(0) to the left component only;
 * the right counter and its call log stay untouched. */
static void test_clear_left_only(void) {
    mock_psoc_right_counter = 777;
    encoder_clear(ENCODER_LEFT);
    static const int expected[][2] = {
        {MOCK_PSOC_LEFT_QUADDEC_SET_COUNTER, 0},
    };
    assert_log(expected, 1);
    TEST_ASSERT_EQUAL_INT(777, mock_psoc_right_counter); /* untouched */
}

static void test_clear_right_only(void) {
    mock_psoc_left_counter = 777;
    encoder_clear(ENCODER_RIGHT);
    static const int expected[][2] = {
        {MOCK_PSOC_RIGHT_QUADDEC_SET_COUNTER, 0},
    };
    assert_log(expected, 1);
    TEST_ASSERT_EQUAL_INT(777, mock_psoc_left_counter); /* untouched */
}

/* --- INVALID_IN ISR-marker counter ----------------------------------------- */

/* The generated ..._ISR_END markers call encoder_hw_isr_note with the
 * status byte the ISR latched from the clear-on-read register. Only a
 * status carrying INVALID_IN (bit 3) increments the matching wheel's
 * counter, observed through encoder_hw_invalid_in_count; overflow-only,
 * underflow-only, and zero statuses do not, and the two wheels never
 * cross-count. */
static void test_invalid_in_marker_counts_only_invalid_bit(void) {
    encoder_hw_isr_note(ENCODER_LEFT, Left_QuadDec_INVALID_IN);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, encoder_hw_invalid_in_count(ENCODER_LEFT),
                                     "left invalid counted");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, encoder_hw_invalid_in_count(ENCODER_RIGHT),
                                     "right untouched");

    /* Overflow-only / underflow-only / reset-only / zero: no increment. */
    encoder_hw_isr_note(ENCODER_LEFT, 0x01);
    encoder_hw_isr_note(ENCODER_LEFT, 0x02);
    encoder_hw_isr_note(ENCODER_LEFT, 0x04);
    encoder_hw_isr_note(ENCODER_LEFT, 0x00);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, encoder_hw_invalid_in_count(ENCODER_LEFT),
                                     "non-INVALID statuses ignored");

    /* INVALID_IN combined with overflow still counts once, on the right
     * wheel only. */
    encoder_hw_isr_note(ENCODER_RIGHT, Right_QuadDec_INVALID_IN | 0x01);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, encoder_hw_invalid_in_count(ENCODER_RIGHT),
                                     "right invalid counted");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1u, encoder_hw_invalid_in_count(ENCODER_LEFT),
                                     "left not cross-counted");
}

/* The diagnostic reset clears both wheels after INVALID_IN increments,
 * which is what setUp() relies on between tests. */
static void test_invalid_in_reset_clears_both(void) {
    encoder_hw_isr_note(ENCODER_LEFT, Left_QuadDec_INVALID_IN);
    encoder_hw_isr_note(ENCODER_RIGHT, Right_QuadDec_INVALID_IN);
    encoder_hw_invalid_in_reset();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, encoder_hw_invalid_in_count(ENCODER_LEFT),
                                     "left cleared");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0u, encoder_hw_invalid_in_count(ENCODER_RIGHT),
                                     "right cleared");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_boot_clock_then_both_quaddec_then_masks);
    RUN_TEST(test_get_counts_positive_per_wheel);
    RUN_TEST(test_get_counts_negative_pass_through);
    RUN_TEST(test_get_counts_extremes_pass_through);
    RUN_TEST(test_clear_left_only);
    RUN_TEST(test_clear_right_only);
    RUN_TEST(test_invalid_in_marker_counts_only_invalid_bit);
    RUN_TEST(test_invalid_in_reset_clears_both);
    return (int)UNITY_END();
}
