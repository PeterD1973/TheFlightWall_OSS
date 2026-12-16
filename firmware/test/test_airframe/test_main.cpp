/*
Host tests for core/AirframeCache.h: how long an airframe lookup's answer is kept, the
bound on the cache, and which aircraft need a lookup at all.  The addresses and airframes
are real, taken from live adsbdb / hexdb.io answers.

Run with:  pio test -e native
*/
#include <unity.h>
#include "core/AirframeCache.h"

using namespace Airframe;

void setUp() {}
void tearDown() {}

static const unsigned long kHour = 60UL * 60UL * 1000UL;

void test_an_unknown_address_has_no_entry()
{
    Cache c;
    TEST_ASSERT_NULL(c.find("403297", 1000));
}

void test_a_found_airframe_keeps_its_registration_and_type()
{
    Cache c;
    c.put("403297", Kind::Found, "G-RVRY", "PA38", 5000);      // Piper PA-38 Tomahawk, Ravenair
    const Entry *e = c.find("403297", 6000);
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_TRUE(e->kind == Kind::Found);
    TEST_ASSERT_EQUAL_STRING("G-RVRY", e->registration.c_str());
    TEST_ASSERT_EQUAL_STRING("PA38", e->type.c_str());
}

void test_a_university_air_squadron_g115_is_found_the_same_way()
{
    Cache c;
    c.put("400E9E", Kind::Found, "G-BYXA", "G115", 0);         // UAM23
    const Entry *e = c.find("400E9E", 1);
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_STRING("G115", e->type.c_str());
}

void test_found_lasts_twelve_hours()
{
    Cache c;
    c.put("403297", Kind::Found, "G-RVRY", "PA38", 0);
    TEST_ASSERT_NOT_NULL(c.find("403297", 12 * kHour - 1));
    TEST_ASSERT_NULL    (c.find("403297", 12 * kHour));
}

void test_not_found_lasts_an_hour_and_carries_no_fields()
{
    Cache c;
    // Whatever the caller passes, only a Found entry keeps registration and type.
    c.put("ADF7C8", Kind::NotFound, "X", "Y", 0);
    const Entry *e = c.find("ADF7C8", kHour - 1);
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_TRUE(e->kind == Kind::NotFound);
    TEST_ASSERT_TRUE(e->registration.empty());
    TEST_ASSERT_TRUE(e->type.empty());
    TEST_ASSERT_NULL(c.find("ADF7C8", kHour));
}

void test_a_failed_lookup_is_retried_after_a_minute()
{
    Cache c;
    c.put("403297", Kind::Failed, "", "", 10000);
    TEST_ASSERT_NOT_NULL(c.find("403297", 10000 + 59999));     // still pausing
    TEST_ASSERT_NULL    (c.find("403297", 10000 + 60000));     // ask again
}

void test_a_later_answer_replaces_a_failed_one()
{
    Cache c;
    c.put("403297", Kind::Failed, "", "", 0);
    c.put("403297", Kind::Found, "G-RVRY", "PA38", 70000);
    const Entry *e = c.find("403297", 70001);
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_TRUE(e->kind == Kind::Found);
    TEST_ASSERT_EQUAL(1, (int)c.size());
}

void test_expiry_survives_the_millis_counter_wrapping()
{
    Cache c;
    const unsigned long nearWrap = 0xFFFFFFFFUL - 1000UL;      // 1 s before millis() rolls over
    c.put("403297", Kind::Failed, "", "", nearWrap);           // expires 59 s after the wrap
    TEST_ASSERT_NOT_NULL(c.find("403297", 2000));              // 3 s after the wrap
    TEST_ASSERT_NULL    (c.find("403297", 60000));
}

void test_a_full_cache_drops_what_has_expired_first()
{
    Cache c;
    for (size_t i = 0; i < Cache::kMaxEntries; ++i)
        c.put("A" + std::to_string(i), Kind::Failed, "", "", 0);     // all expire at 60 s
    c.put("403297", Kind::Found, "G-RVRY", "PA38", 100000);          // by now they have
    TEST_ASSERT_EQUAL(1, (int)c.size());
    TEST_ASSERT_NOT_NULL(c.find("403297", 100001));
}

void test_a_full_cache_of_live_entries_starts_again_rather_than_growing()
{
    Cache c;
    for (size_t i = 0; i < Cache::kMaxEntries; ++i)
        c.put("A" + std::to_string(i), Kind::Found, "G-AAAA", "C172", 0);
    TEST_ASSERT_EQUAL((int)Cache::kMaxEntries, (int)c.size());
    c.put("403297", Kind::Found, "G-RVRY", "PA38", 1000);
    TEST_ASSERT_EQUAL(1, (int)c.size());
    TEST_ASSERT_NOT_NULL(c.find("403297", 1001));
}

void test_overwriting_a_known_address_in_a_full_cache_evicts_nothing()
{
    Cache c;
    for (size_t i = 0; i < Cache::kMaxEntries; ++i)
        c.put("A" + std::to_string(i), Kind::Found, "G-AAAA", "C172", 0);
    c.put("A0", Kind::Found, "G-BBBB", "PA28", 1000);
    TEST_ASSERT_EQUAL((int)Cache::kMaxEntries, (int)c.size());
    TEST_ASSERT_EQUAL_STRING("G-BBBB", c.find("A0", 1001)->registration.c_str());
}

void test_only_an_aircraft_with_a_gap_and_an_address_needs_a_lookup()
{
    TEST_ASSERT_TRUE (wantsLookup(false, false, true));     // OpenSky: neither field
    TEST_ASSERT_TRUE (wantsLookup(true,  false, true));     // adsb.lol: registration, no type
    TEST_ASSERT_TRUE (wantsLookup(false, true,  true));
    TEST_ASSERT_FALSE(wantsLookup(true,  true,  true));     // the feed already told us
    TEST_ASSERT_FALSE(wantsLookup(false, false, false));    // nothing to look up by
}

void test_the_per_cycle_budget_is_small_but_not_zero()
{
    TEST_ASSERT_TRUE(kLookupsPerCycle >= 1);
    TEST_ASSERT_TRUE(kLookupsPerCycle <= 5);
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_an_unknown_address_has_no_entry);
    RUN_TEST(test_a_found_airframe_keeps_its_registration_and_type);
    RUN_TEST(test_a_university_air_squadron_g115_is_found_the_same_way);
    RUN_TEST(test_found_lasts_twelve_hours);
    RUN_TEST(test_not_found_lasts_an_hour_and_carries_no_fields);
    RUN_TEST(test_a_failed_lookup_is_retried_after_a_minute);
    RUN_TEST(test_a_later_answer_replaces_a_failed_one);
    RUN_TEST(test_expiry_survives_the_millis_counter_wrapping);
    RUN_TEST(test_a_full_cache_drops_what_has_expired_first);
    RUN_TEST(test_a_full_cache_of_live_entries_starts_again_rather_than_growing);
    RUN_TEST(test_overwriting_a_known_address_in_a_full_cache_evicts_nothing);
    RUN_TEST(test_only_an_aircraft_with_a_gap_and_an_address_needs_a_lookup);
    RUN_TEST(test_the_per_cycle_budget_is_small_but_not_zero);
    return UNITY_END();
}
