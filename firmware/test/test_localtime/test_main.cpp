/*
Host tests for utils/LocalTime.h: every zone offered in the web UI must produce the right
offset in January and in July, the UK changeover must land on the right instant, and a saved
fixed UTC offset from an earlier build must carry over as a zone that keeps the same local time.

The expected offsets are the real ones for 2026: northern-hemisphere zones are an hour
ahead of their January offset in July, southern ones an hour ahead in January.

Run with:  pio test -e native
*/
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include "utils/LocalTime.h"

void setUp() {}
void tearDown() { LocalTime::apply(""); }

// 2026-01-15 12:00:00 UTC and 2026-07-15 12:00:00 UTC.
static const time_t kJan = 1768478400;
static const time_t kJul = 1784116800;

struct Expect { const char *tz; int jan; int jul; };    // offsets from UTC, in minutes
static const Expect kExpected[] = {
    {"UTC0",                              0,    0},
    {"GMT0BST,M3.5.0/1,M10.5.0",          0,   60},
    {"WET0WEST,M3.5.0/1,M10.5.0",         0,   60},
    {"CET-1CEST,M3.5.0,M10.5.0/3",       60,  120},
    {"EET-2EEST,M3.5.0/3,M10.5.0/4",    120,  180},
    {"MSK-3",                           180,  180},
    {"GST-4",                           240,  240},
    {"IST-5:30",                        330,  330},
    {"ICT-7",                           420,  420},
    {"AWST-8",                          480,  480},
    {"JST-9",                           540,  540},
    {"ACST-9:30ACDT,M10.1.0,M4.1.0/3",  630,  570},
    {"AEST-10AEDT,M10.1.0,M4.1.0/3",    660,  600},
    {"AEST-10",                         600,  600},
    {"NZST-12NZDT,M9.5.0,M4.1.0/3",     780,  720},
    {"SAST-2",                          120,  120},
    {"BRT3",                           -180, -180},
    {"NST3:30NDT,M3.2.0,M11.1.0",      -210, -150},
    {"AST4ADT,M3.2.0,M11.1.0",         -240, -180},
    {"EST5EDT,M3.2.0,M11.1.0",         -300, -240},
    {"CST6CDT,M3.2.0,M11.1.0",         -360, -300},
    {"CST6",                           -360, -360},
    {"MST7MDT,M3.2.0,M11.1.0",         -420, -360},
    {"MST7",                           -420, -420},
    {"PST8PDT,M3.2.0,M11.1.0",         -480, -420},
    {"AKST9AKDT,M3.2.0,M11.1.0",       -540, -480},
    {"HST10",                          -600, -600},
};

static int offsetMinutes(time_t utc, const char *tz)
{
    LocalTime::apply(tz);
    struct tm t;
    TEST_ASSERT_TRUE(LocalTime::convert(utc, t));
    return (int)(t.tm_gmtoff / 60);
}

void test_every_preset_has_an_expectation_and_vice_versa()
{
    TEST_ASSERT_EQUAL(sizeof(kExpected) / sizeof(kExpected[0]), LocalTime::kPresetCount);
    for (size_t i = 0; i < LocalTime::kPresetCount; ++i)
        TEST_ASSERT_EQUAL_STRING(kExpected[i].tz, LocalTime::kPresets[i].tz);
}

void test_every_preset_gives_the_right_winter_and_summer_offset()
{
    for (size_t i = 0; i < LocalTime::kPresetCount; ++i)
    {
        char msg[96];
        snprintf(msg, sizeof msg, "%s January", LocalTime::kPresets[i].label);
        TEST_ASSERT_EQUAL_INT_MESSAGE(kExpected[i].jan, offsetMinutes(kJan, kExpected[i].tz), msg);
        snprintf(msg, sizeof msg, "%s July", LocalTime::kPresets[i].label);
        TEST_ASSERT_EQUAL_INT_MESSAGE(kExpected[i].jul, offsetMinutes(kJul, kExpected[i].tz), msg);
    }
}

void test_presets_are_safe_to_put_in_an_html_attribute()
{
    for (size_t i = 0; i < LocalTime::kPresetCount; ++i)
        TEST_ASSERT_NULL_MESSAGE(strpbrk(LocalTime::kPresets[i].tz, "\"'<>&"), LocalTime::kPresets[i].label);
}

void test_uk_clocks_change_at_0100_utc_on_the_last_sunday_of_march()
{
    const char *uk = "GMT0BST,M3.5.0/1,M10.5.0";
    LocalTime::apply(uk);
    struct tm t;
    // 2026-03-29 00:59:59 UTC is still GMT; one second later it is 02:00 BST.
    TEST_ASSERT_TRUE(LocalTime::convert(1774745999, t));
    TEST_ASSERT_EQUAL(0, t.tm_isdst);
    TEST_ASSERT_EQUAL(0, t.tm_hour);
    TEST_ASSERT_EQUAL(59, t.tm_min);
    TEST_ASSERT_TRUE(LocalTime::convert(1774746000, t));
    TEST_ASSERT_EQUAL(1, t.tm_isdst);
    TEST_ASSERT_EQUAL(2, t.tm_hour);
    TEST_ASSERT_EQUAL(0, t.tm_min);
}

void test_local_midnight_rolls_the_day_not_just_the_hour()
{
    LocalTime::apply("JST-9");
    struct tm t;
    // 2026-01-15 20:30 UTC is 05:30 on the 16th in Tokyo.
    TEST_ASSERT_TRUE(LocalTime::convert(kJan + 8 * 3600 + 30 * 60, t));
    TEST_ASSERT_EQUAL(16, t.tm_mday);
    TEST_ASSERT_EQUAL(5, t.tm_hour);
    TEST_ASSERT_EQUAL(30, t.tm_min);
}

// ── carrying over the old "UTC offset" setting ──────────────────────────────
static void checkFixed(int offsetMin, const char *expectZone)
{
    char z[24];
    LocalTime::fixedOffsetZone(offsetMin, z, sizeof z);
    TEST_ASSERT_EQUAL_STRING(expectZone, z);
    // The point of the carry-over: the zone gives exactly the old local time, in
    // winter and in summer (a fixed offset has no daylight saving).
    TEST_ASSERT_EQUAL_INT(offsetMin, offsetMinutes(kJan, z));
    TEST_ASSERT_EQUAL_INT(offsetMin, offsetMinutes(kJul, z));
}

void test_fixed_offsets_carry_over_unchanged()
{
    checkFixed(0,    "UTC0");
    checkFixed(60,   "UTC-1");        // POSIX counts west, so east of UTC is negative
    checkFixed(-300, "UTC5");
    checkFixed(330,  "UTC-5:30");
    checkFixed(-210, "UTC3:30");
    checkFixed(765,  "UTC-12:45");
    checkFixed(840,  "UTC-14");
}

void test_absurd_saved_offsets_are_clamped_not_trusted()
{
    char z[24];
    LocalTime::fixedOffsetZone(5000, z, sizeof z);   TEST_ASSERT_EQUAL_STRING("UTC-14", z);
    LocalTime::fixedOffsetZone(-5000, z, sizeof z);  TEST_ASSERT_EQUAL_STRING("UTC12", z);
}

void test_an_empty_zone_is_utc()
{
    LocalTime::apply("");
    struct tm t;
    TEST_ASSERT_TRUE(LocalTime::convert(kJul, t));
    TEST_ASSERT_EQUAL(12, t.tm_hour);
    TEST_ASSERT_EQUAL(0, (int)(t.tm_gmtoff));
}

void test_an_unset_clock_is_unknown_not_midnight()
{
    struct tm t;
    TEST_ASSERT_FALSE(LocalTime::convert(0, t));              // the 1970 epoch an un-synced ESP32 reports
    TEST_ASSERT_FALSE(LocalTime::convert(100000, t));
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_every_preset_has_an_expectation_and_vice_versa);
    RUN_TEST(test_every_preset_gives_the_right_winter_and_summer_offset);
    RUN_TEST(test_presets_are_safe_to_put_in_an_html_attribute);
    RUN_TEST(test_uk_clocks_change_at_0100_utc_on_the_last_sunday_of_march);
    RUN_TEST(test_local_midnight_rolls_the_day_not_just_the_hour);
    RUN_TEST(test_fixed_offsets_carry_over_unchanged);
    RUN_TEST(test_absurd_saved_offsets_are_clamped_not_trusted);
    RUN_TEST(test_an_empty_zone_is_utc);
    RUN_TEST(test_an_unset_clock_is_unknown_not_midnight);
    return UNITY_END();
}
