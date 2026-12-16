/*
Host tests for the refusal back-off (utils/SourceBackoff.h).  Run with:  pio test -e native
*/
#include <unity.h>
#include "utils/SourceBackoff.h"

void setUp() {}
void tearDown() {}

static const uint32_t kMin = 60UL * 1000;

void test_a_fresh_source_is_not_blocked()
{
    SourceBackoff b;
    TEST_ASSERT_FALSE(b.blocked(0));
    TEST_ASSERT_EQUAL(0, b.remainingMs(12345));
}

void test_a_refusal_blocks_for_the_first_period_then_lifts()
{
    SourceBackoff b(15 * kMin, 120 * kMin);
    TEST_ASSERT_EQUAL(15 * kMin, b.recordRefused(1000));
    TEST_ASSERT_TRUE(b.blocked(1000));
    TEST_ASSERT_TRUE(b.blocked(1000 + 15 * kMin - 1));
    TEST_ASSERT_EQUAL(1, b.remainingMs(1000 + 15 * kMin - 1));
    TEST_ASSERT_FALSE(b.blocked(1000 + 15 * kMin));
}

void test_a_repeat_refusal_doubles_up_to_the_cap()
{
    SourceBackoff b(15 * kMin, 120 * kMin);
    TEST_ASSERT_EQUAL(15 * kMin,  b.recordRefused(0));
    TEST_ASSERT_EQUAL(30 * kMin,  b.recordRefused(15 * kMin));
    TEST_ASSERT_EQUAL(60 * kMin,  b.recordRefused(45 * kMin));
    TEST_ASSERT_EQUAL(120 * kMin, b.recordRefused(105 * kMin));
    TEST_ASSERT_EQUAL(120 * kMin, b.recordRefused(225 * kMin));    // capped
    TEST_ASSERT_EQUAL(120 * kMin, b.recordRefused(345 * kMin));
}

void test_a_success_resets_the_period_and_lifts_any_block()
{
    SourceBackoff b(15 * kMin, 120 * kMin);
    b.recordRefused(0);
    b.recordRefused(15 * kMin);
    b.recordSuccess();
    TEST_ASSERT_FALSE(b.blocked(15 * kMin + 1));
    TEST_ASSERT_EQUAL(15 * kMin, b.recordRefused(20 * kMin));      // back to the first period
}

void test_a_cap_that_is_not_a_power_of_two_multiple_is_still_honoured()
{
    SourceBackoff b(10 * kMin, 25 * kMin);
    TEST_ASSERT_EQUAL(10 * kMin, b.recordRefused(0));
    TEST_ASSERT_EQUAL(20 * kMin, b.recordRefused(0));
    TEST_ASSERT_EQUAL(25 * kMin, b.recordRefused(0));
    TEST_ASSERT_EQUAL(25 * kMin, b.recordRefused(0));
}

void test_the_clock_wrapping_does_not_end_a_block_early_or_hold_it_forever()
{
    SourceBackoff b(15 * kMin, 120 * kMin);
    const uint32_t start = 0xFFFFFFFFUL - 5 * kMin;                // 5 minutes before the wrap
    b.recordRefused(start);
    TEST_ASSERT_TRUE(b.blocked(start + 10 * kMin));                // past the wrap, still blocked
    TEST_ASSERT_FALSE(b.blocked(start + 15 * kMin));               // and it ends on time
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_fresh_source_is_not_blocked);
    RUN_TEST(test_a_refusal_blocks_for_the_first_period_then_lifts);
    RUN_TEST(test_a_repeat_refusal_doubles_up_to_the_cap);
    RUN_TEST(test_a_success_resets_the_period_and_lifts_any_block);
    RUN_TEST(test_a_cap_that_is_not_a_power_of_two_multiple_is_still_honoured);
    RUN_TEST(test_the_clock_wrapping_does_not_end_a_block_early_or_hold_it_forever);
    return UNITY_END();
}
