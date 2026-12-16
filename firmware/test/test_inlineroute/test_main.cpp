/*
Host tests for the inline-route decision (core/InlineRoute.h): when a route that came in the
position feed is believed, when it is dropped for the normal lookups to replace, and what
happens when an airport is unknown.  Run with:  pio test -e native
*/
#include <unity.h>
#include <map>
#include <string>
#include "core/InlineRoute.h"

using namespace InlineRoute;
using RoutePlausibility::GeoPoint;

void setUp() {}
void tearDown() {}

static const std::map<std::string, std::string> kIata = {
    {"LHR", "EGLL"}, {"JFK", "KJFK"}, {"AMS", "EHAM"}, {"LGW", "EGKK"}, {"ZZZ", "XXXX"},
};
static const std::map<std::string, GeoPoint> kPos = {
    {"EGLL", {51.4706, -0.4619}}, {"KJFK", {40.6398, -73.7789}},
    {"EHAM", {52.3086, 4.7639}},  {"EGKK", {51.1481, -0.1903}},
    // XXXX deliberately has an ICAO code but no position
};

static bool toIcao(const std::string &iata, std::string &icao)
{
    auto it = kIata.find(iata);
    if (it == kIata.end()) return false;
    icao = it->second;
    return true;
}
static bool position(const std::string &icao, GeoPoint &out)
{
    auto it = kPos.find(icao);
    if (it == kPos.end()) return false;
    out = it->second;
    return true;
}

static Decision judgeAt(const char *from, const char *to, double lat, double lon, double hdg = NAN)
{
    GeoPoint at; at.lat = lat; at.lon = lon;
    return judge(from, to, at, hdg, toIcao, position);
}

void test_a_route_the_aircraft_is_flying_is_accepted_with_icao_codes()
{
    // LHR -> JFK, over the north Atlantic
    const Decision d = judgeAt("LHR", "JFK", 56.0, -30.0, 280);
    TEST_ASSERT_EQUAL(Verdict::Accepted, d.verdict);
    TEST_ASSERT_EQUAL_STRING("EGLL", d.originIcao.c_str());
    TEST_ASSERT_EQUAL_STRING("KJFK", d.destinationIcao.c_str());
}

void test_a_route_far_from_the_aircraft_is_rejected()
{
    // The schedule says LHR -> JFK, but the aircraft is over southern Spain.
    const Decision d = judgeAt("LHR", "JFK", 37.0, -4.0, 90);
    TEST_ASSERT_EQUAL(Verdict::Rejected, d.verdict);
    TEST_ASSERT_TRUE(d.note.find("km off") != std::string::npos);
}

void test_a_short_hop_flown_as_scheduled_is_accepted()
{
    TEST_ASSERT_EQUAL(Verdict::Accepted, judgeAt("LGW", "AMS", 51.8, 1.3, 60).verdict);
}

void test_the_heading_alone_never_rejects()
{
    // Departing or holding aircraft point anywhere: only the distance test judges here,
    // as for a single-source lookup.
    TEST_ASSERT_EQUAL(Verdict::Accepted, judgeAt("LGW", "AMS", 51.3, 0.5, 250).verdict);
}

void test_no_route_in_the_feed_is_no_route()
{
    TEST_ASSERT_EQUAL(Verdict::NoRoute, judgeAt("", "", 51.0, 0.0).verdict);
    TEST_ASSERT_EQUAL(Verdict::NoRoute, judgeAt("LHR", "", 51.0, 0.0).verdict);
    TEST_ASSERT_EQUAL(Verdict::NoRoute, judgeAt("", "JFK", 51.0, 0.0).verdict);
}

void test_the_same_airport_both_ends_is_rejected()
{
    TEST_ASSERT_EQUAL(Verdict::Rejected, judgeAt("LHR", "LHR", 51.5, -0.4).verdict);
}

void test_an_airport_with_no_icao_code_is_accepted_unchecked()
{
    const Decision d = judgeAt("LHR", "QQQ", 56.0, -30.0, 280);       // QQQ is not in the table
    TEST_ASSERT_EQUAL(Verdict::Accepted, d.verdict);
    TEST_ASSERT_EQUAL_STRING("EGLL", d.originIcao.c_str());           // what could be resolved is kept
    TEST_ASSERT_EQUAL_STRING("", d.destinationIcao.c_str());
    TEST_ASSERT_TRUE(d.note.find("QQQ") != std::string::npos);
}

void test_an_airport_with_no_position_is_accepted_unchecked()
{
    // ZZZ -> XXXX resolves to an ICAO code but there is no position for it
    const Decision d = judgeAt("LHR", "ZZZ", 37.0, -4.0, 90);          // would fail if it could be judged
    TEST_ASSERT_EQUAL(Verdict::Accepted, d.verdict);
    TEST_ASSERT_EQUAL_STRING("XXXX", d.destinationIcao.c_str());
}

void test_an_aircraft_with_no_position_is_accepted_unchecked()
{
    const Decision d = judge("LHR", "JFK", GeoPoint(), NAN, toIcao, position);
    TEST_ASSERT_EQUAL(Verdict::Accepted, d.verdict);
    TEST_ASSERT_EQUAL_STRING("EGLL", d.originIcao.c_str());
}

void test_a_missing_reverse_lookup_still_accepts_the_route()
{
    // An old iata.bin with no index: every lookup misses, the route is shown by its IATA codes.
    GeoPoint at; at.lat = 56.0; at.lon = -30.0;
    const Decision d = judge("LHR", "JFK", at, 280, IataToIcao(), position);
    TEST_ASSERT_EQUAL(Verdict::Accepted, d.verdict);
    TEST_ASSERT_EQUAL_STRING("", d.originIcao.c_str());
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_route_the_aircraft_is_flying_is_accepted_with_icao_codes);
    RUN_TEST(test_a_route_far_from_the_aircraft_is_rejected);
    RUN_TEST(test_a_short_hop_flown_as_scheduled_is_accepted);
    RUN_TEST(test_the_heading_alone_never_rejects);
    RUN_TEST(test_no_route_in_the_feed_is_no_route);
    RUN_TEST(test_the_same_airport_both_ends_is_rejected);
    RUN_TEST(test_an_airport_with_no_icao_code_is_accepted_unchecked);
    RUN_TEST(test_an_airport_with_no_position_is_accepted_unchecked);
    RUN_TEST(test_an_aircraft_with_no_position_is_accepted_unchecked);
    RUN_TEST(test_a_missing_reverse_lookup_still_accepts_the_route);
    return UNITY_END();
}
