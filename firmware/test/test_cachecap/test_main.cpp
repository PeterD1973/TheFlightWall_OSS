/*
Host tests for core/CacheCap.h: the bound on the enriched-flight cache and which entries go first.

Run with:  pio test -e native
*/
#include <unity.h>
#include <map>
#include <string>
#include "core/CacheCap.h"

struct E { unsigned long expiryMs = 0; unsigned long lastSeenMs = 0; };
using M = std::map<std::string, E>;

void setUp() {}
void tearDown() {}

// Insert as the fetcher does: make room, then store with lastSeen = now.
static void put(M &m, const std::string &k, unsigned long expiry, unsigned long now, size_t cap)
{
    CacheCap::makeRoom(m, k, cap, now);
    m[k].expiryMs = expiry;
    m[k].lastSeenMs = now;
}

static void touch(M &m, const std::string &k, unsigned long now) { m[k].lastSeenMs = now; }

static const unsigned long kGood = 30UL * 60UL * 1000UL;
static const unsigned long kFailed = 5UL * 60UL * 1000UL;

void test_it_never_grows_past_the_cap()
{
    M m;
    for (int i = 0; i < 100; ++i)
        put(m, "F" + std::to_string(i), 10000UL + i, 1000 + i, 8);
    TEST_ASSERT_EQUAL(8, (int)m.size());
}

void test_the_least_recently_seen_goes_first()
{
    M m;
    put(m, "A", 90000, 1000, 3);
    put(m, "B", 90000, 2000, 3);
    put(m, "C", 90000, 3000, 3);
    put(m, "D", 90000, 4000, 3);
    TEST_ASSERT_EQUAL(3, (int)m.size());
    TEST_ASSERT_TRUE(m.find("A") == m.end());
    TEST_ASSERT_TRUE(m.find("B") != m.end() && m.find("C") != m.end() && m.find("D") != m.end());
}

void test_a_flight_still_in_range_keeps_its_entry_however_soon_it_expires()
{
    // The bug this replaced: a route-less flight (5 min life) overhead right now was thrown out
    // before a good entry (30 min) for a flight that had left, and looked up again.
    M m;
    const unsigned long t0 = 100000;
    put(m, "GONE1", t0 + kGood, t0, 3);          // good lookups for flights that have since left
    put(m, "GONE2", t0 + kGood, t0 + 1000, 3);
    put(m, "OVERHEAD", t0 + 2000 + kFailed, t0 + 2000, 3);   // no route: short life
    const unsigned long now = t0 + 60000;
    touch(m, "OVERHEAD", now);                   // seen again this cycle
    put(m, "NEW", now + kGood, now, 3);
    TEST_ASSERT_TRUE(m.find("OVERHEAD") != m.end());
    TEST_ASSERT_TRUE(m.find("GONE1") == m.end());
    TEST_ASSERT_EQUAL(3, (int)m.size());
}

void test_repeated_inserts_never_evict_an_entry_touched_every_cycle()
{
    M m;
    put(m, "STAY", 1000 + kFailed, 1000, 4);
    unsigned long now = 1000;
    for (int i = 0; i < 200; ++i)
    {
        now += 5000;                              // one fetch cycle
        touch(m, "STAY", now);
        put(m, "PASSING" + std::to_string(i), now + kGood, now, 4);
        TEST_ASSERT_TRUE(m.find("STAY") != m.end());
    }
    TEST_ASSERT_EQUAL(4, (int)m.size());
}

void test_equal_age_evicts_the_one_nearer_expiry()
{
    M m;
    put(m, "LONG", 1000 + kGood, 1000, 2);
    put(m, "SHORT", 1000 + kFailed, 1000, 2);
    put(m, "NEW", 2000 + kGood, 2000, 2);
    TEST_ASSERT_TRUE(m.find("SHORT") == m.end());
    TEST_ASSERT_TRUE(m.find("LONG") != m.end());
}

void test_overwriting_a_present_key_evicts_nothing()
{
    M m;
    put(m, "A", 5000, 1000, 2);
    put(m, "B", 6000, 1000, 2);
    TEST_ASSERT_EQUAL(0, (int)CacheCap::makeRoom(m, std::string("A"), 2, 1000));
    TEST_ASSERT_EQUAL(2, (int)m.size());
}

void test_it_still_orders_correctly_after_the_millis_counter_wraps()
{
    M m;
    const unsigned long now = 0xFFFFFF00UL;                 // just before the wrap
    put(m, "OLD", now + 0x20000UL, now, 2);                 // seen before the wrap
    put(m, "NEWER", now + 0x20000UL, now + 0x200UL, 2);     // seen after it: 0x200 wraps past zero
    put(m, "NEW", now + 0x30000UL, now + 0x300UL, 2);
    TEST_ASSERT_TRUE(m.find("OLD") == m.end());
    TEST_ASSERT_TRUE(m.find("NEWER") != m.end());
}

void test_a_cap_of_zero_means_unbounded_rather_than_clearing()
{
    M m;
    for (int i = 0; i < 5; ++i)
        put(m, "F" + std::to_string(i), 9000, 1000, 0);
    TEST_ASSERT_EQUAL(5, (int)m.size());
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_it_never_grows_past_the_cap);
    RUN_TEST(test_the_least_recently_seen_goes_first);
    RUN_TEST(test_a_flight_still_in_range_keeps_its_entry_however_soon_it_expires);
    RUN_TEST(test_repeated_inserts_never_evict_an_entry_touched_every_cycle);
    RUN_TEST(test_equal_age_evicts_the_one_nearer_expiry);
    RUN_TEST(test_overwriting_a_present_key_evicts_nothing);
    RUN_TEST(test_it_still_orders_correctly_after_the_millis_counter_wraps);
    RUN_TEST(test_a_cap_of_zero_means_unbounded_rather_than_clearing);
    return UNITY_END();
}
