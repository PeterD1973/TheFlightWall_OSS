/*
Host tests for the automatic update schedule (utils/OtaSchedule.h).  Run with:  pio test -e native
*/
#include <initializer_list>
#include <unity.h>
#include "utils/OtaSchedule.h"

using namespace OtaSchedule;

void setUp() {}
void tearDown() {}

// ── settings ─────────────────────────────────────────────────────────────────
void test_interval_is_clamped_to_one_hour_and_one_week()
{
    TEST_ASSERT_EQUAL_UINT16(1, clampInterval(-5));
    TEST_ASSERT_EQUAL_UINT16(1, clampInterval(0));
    TEST_ASSERT_EQUAL_UINT16(12, clampInterval(12));
    TEST_ASSERT_EQUAL_UINT16(168, clampInterval(168));
    TEST_ASSERT_EQUAL_UINT16(168, clampInterval(100000));
}

void test_an_unknown_mode_falls_back_to_the_safe_default()
{
    TEST_ASSERT_EQUAL_UINT8(AutoCheck, clampAuto(-1));
    TEST_ASSERT_EQUAL_UINT8(AutoCheck, clampAuto(9));
    TEST_ASSERT_EQUAL_UINT8(AutoOff, clampAuto(0));
    TEST_ASSERT_EQUAL_UINT8(AutoAll, clampAuto(3));
    TEST_ASSERT_EQUAL_UINT8(WhenQuiet, clampWhen(7));
    TEST_ASSERT_EQUAL_UINT8(WhenAny, clampWhen(0));
}

void test_what_each_mode_may_install()
{
    TEST_ASSERT_FALSE(mayInstallData(AutoOff));
    TEST_ASSERT_FALSE(mayInstallData(AutoCheck));
    TEST_ASSERT_TRUE(mayInstallData(AutoData));
    TEST_ASSERT_TRUE(mayInstallData(AutoAll));
    TEST_ASSERT_FALSE(mayInstallFirmware(AutoData));
    TEST_ASSERT_TRUE(mayInstallFirmware(AutoAll));
}

// ── jitter ───────────────────────────────────────────────────────────────────
void test_jitter_stays_within_ten_percent()
{
    const uint32_t base = 12 * kHour;
    uint32_t lo = 0xFFFFFFFFu, hi = 0;
    for (uint32_t r = 0; r < 20000; r += 7)
    {
        const uint32_t v = jitteredInterval(12, r);
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    TEST_ASSERT_TRUE(lo >= base / 10 * 9);
    TEST_ASSERT_TRUE(hi <= base / 10 * 11);
    TEST_ASSERT_TRUE(lo < base);
    TEST_ASSERT_TRUE(hi > base);
}

void test_jitter_on_the_longest_interval_does_not_overflow()
{
    // 168 h * 1.1 = 184.8 h = 665,280,000 ms: fits a uint32 (4.29e9) with room to spare.
    const uint32_t v = jitteredInterval(168, 199);
    TEST_ASSERT_TRUE(v > 168UL * kHour);
    TEST_ASSERT_TRUE(v < 190UL * kHour);
}

void test_jitter_clamps_a_silly_interval()
{
    TEST_ASSERT_EQUAL_UINT32(jitteredInterval(1, 5), jitteredInterval(0, 5));
    TEST_ASSERT_EQUAL_UINT32(jitteredInterval(168, 5), jitteredInterval(60000, 5));
}

// ── install window ───────────────────────────────────────────────────────────
void test_any_time_is_always_open()
{
    TEST_ASSERT_TRUE(installWindowOpen(WhenAny, false, true));
}

void test_quiet_waits_while_flights_are_on_show_by_day()
{
    TEST_ASSERT_FALSE(installWindowOpen(WhenQuiet, false, true));
}

void test_quiet_opens_when_no_flight_is_on_show()
{
    TEST_ASSERT_TRUE(installWindowOpen(WhenQuiet, false, false));
}

void test_quiet_opens_in_the_night_window_even_if_the_list_is_stale()
{
    // Screen off at night: fetching is suppressed, so the old flight list is never cleared.
    TEST_ASSERT_TRUE(installWindowOpen(WhenQuiet, true, true));
}

// ── the timer ────────────────────────────────────────────────────────────────
void test_first_check_is_ten_to_twelve_minutes_after_boot()
{
    for (uint32_t r : {0u, 1u, 59999u, 119999u, 120000u, 4000000000u})
    {
        Timer t;
        t.start(1000, false, r);
        TEST_ASSERT_FALSE(t.due(1000 + 10 * kMinute - 1));
        TEST_ASSERT_TRUE(t.due(1000 + 12 * kMinute));
        TEST_ASSERT_TRUE(t.untilDue(1000) >= 10 * kMinute);
        TEST_ASSERT_TRUE(t.untilDue(1000) < 12 * kMinute);
    }
}

void test_an_image_on_probation_checks_within_two_minutes()
{
    for (uint32_t r : {0u, 29999u, 30000u, 4000000000u})
    {
        Timer t;
        t.start(0, true, r);
        TEST_ASSERT_FALSE(t.due(kProbationCheckMs - 1));
        TEST_ASSERT_TRUE(t.due(2 * kMinute));
    }
}

void test_a_good_check_schedules_the_next_one_an_interval_away()
{
    Timer t;
    t.start(0, false, 0);
    t.verified(1000000, 12, 100);   // permille 900 + 100 = 1000: exactly 12 h
    TEST_ASSERT_FALSE(t.due(1000000 + 12 * kHour - 1));
    TEST_ASSERT_TRUE(t.due(1000000 + 12 * kHour));
    TEST_ASSERT_EQUAL_UINT8(0, t.failures());
}

void test_failures_back_off_15_30_60_then_120_minutes()
{
    Timer t;
    t.start(0, false, 0);
    uint32_t now = 20 * kMinute;
    const uint32_t expect[] = {15, 30, 60, 120, 120, 120};
    for (uint32_t m : expect)
    {
        t.failed(now, 168, 100);
        TEST_ASSERT_EQUAL_UINT32(m * kMinute, t.untilDue(now));
        now += m * kMinute;
    }
    TEST_ASSERT_EQUAL_UINT8(6, t.failures());
}

void test_a_success_resets_the_back_off()
{
    Timer t;
    t.start(0, false, 0);
    t.failed(0, 12, 100);
    t.failed(0, 12, 100);
    t.verified(0, 12, 100);
    t.failed(0, 12, 100);
    TEST_ASSERT_EQUAL_UINT32(15 * kMinute, t.untilDue(0));
    TEST_ASSERT_EQUAL_UINT8(1, t.failures());
}

void test_back_off_never_runs_past_the_normal_interval()
{
    // A 1 h interval: the third failure would wait 60 min and the fourth 120, but never more
    // than the interval (+10 %).
    Timer t;
    t.start(0, false, 0);
    for (int i = 0; i < 6; ++i)
        t.failed(0, 1, 0);          // permille 900: cap 54 min
    TEST_ASSERT_EQUAL_UINT32(54 * kMinute, t.untilDue(0));
}

void test_an_image_on_probation_retries_every_two_minutes_not_with_back_off()
{
    Timer t;
    t.start(0, true, 0);
    for (int i = 0; i < 5; ++i)
    {
        t.failed(0, 12, 100);
        TEST_ASSERT_EQUAL_UINT32(kProbationRetryMs, t.untilDue(0));
    }
}

void test_proving_the_image_another_way_ends_the_short_retries()
{
    Timer t;
    t.start(0, true, 0);
    t.proven();
    t.failed(0, 12, 100);
    TEST_ASSERT_EQUAL_UINT32(15 * kMinute, t.untilDue(0));
}

void test_a_verified_check_ends_probation_retries()
{
    Timer t;
    t.start(0, true, 0);
    t.verified(0, 12, 100);
    t.failed(0, 12, 100);
    TEST_ASSERT_EQUAL_UINT32(15 * kMinute, t.untilDue(0));
}

void test_deferring_costs_nothing_and_counts_no_failure()
{
    Timer t;
    t.start(0, false, 0);
    t.deferred(5000);
    TEST_ASSERT_EQUAL_UINT32(kBusyRetryMs, t.untilDue(5000));
    TEST_ASSERT_EQUAL_UINT8(0, t.failures());
    t.failed(5000, 12, 100);
    TEST_ASSERT_EQUAL_UINT32(15 * kMinute, t.untilDue(5000));   // still the FIRST back-off step
}

void test_a_check_by_hand_restarts_the_clock()
{
    Timer t;
    t.start(0, false, 0);
    t.restartAfterManual(3 * kHour, 12, 100);
    TEST_ASSERT_FALSE(t.due(3 * kHour + 11 * kHour));
    TEST_ASSERT_TRUE(t.due(3 * kHour + 12 * kHour));
}

void test_due_survives_the_32_bit_clock_wrapping()
{
    Timer t;
    const uint32_t near = 0xFFFFFFFFu - 5 * kMinute;   // 5 min before the wrap
    t.start(near, false, 0);                           // due in 10 min: after the wrap
    TEST_ASSERT_FALSE(t.due(near));
    TEST_ASSERT_FALSE(t.due(near + 9 * kMinute));
    TEST_ASSERT_TRUE(t.due(near + 10 * kMinute));
    TEST_ASSERT_EQUAL_UINT32(10 * kMinute, t.untilDue(near));
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_interval_is_clamped_to_one_hour_and_one_week);
    RUN_TEST(test_an_unknown_mode_falls_back_to_the_safe_default);
    RUN_TEST(test_what_each_mode_may_install);
    RUN_TEST(test_jitter_stays_within_ten_percent);
    RUN_TEST(test_jitter_on_the_longest_interval_does_not_overflow);
    RUN_TEST(test_jitter_clamps_a_silly_interval);
    RUN_TEST(test_any_time_is_always_open);
    RUN_TEST(test_quiet_waits_while_flights_are_on_show_by_day);
    RUN_TEST(test_quiet_opens_when_no_flight_is_on_show);
    RUN_TEST(test_quiet_opens_in_the_night_window_even_if_the_list_is_stale);
    RUN_TEST(test_first_check_is_ten_to_twelve_minutes_after_boot);
    RUN_TEST(test_an_image_on_probation_checks_within_two_minutes);
    RUN_TEST(test_a_good_check_schedules_the_next_one_an_interval_away);
    RUN_TEST(test_failures_back_off_15_30_60_then_120_minutes);
    RUN_TEST(test_a_success_resets_the_back_off);
    RUN_TEST(test_back_off_never_runs_past_the_normal_interval);
    RUN_TEST(test_an_image_on_probation_retries_every_two_minutes_not_with_back_off);
    RUN_TEST(test_proving_the_image_another_way_ends_the_short_retries);
    RUN_TEST(test_a_verified_check_ends_probation_retries);
    RUN_TEST(test_deferring_costs_nothing_and_counts_no_failure);
    RUN_TEST(test_a_check_by_hand_restarts_the_clock);
    RUN_TEST(test_due_survives_the_32_bit_clock_wrapping);
    return UNITY_END();
}
