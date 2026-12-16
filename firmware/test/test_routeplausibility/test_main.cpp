/*
Host tests for core/RoutePlausibility.h: judging a route against where the aircraft is.

The cases are real flights from the day this was written (positions from adsb.lol, routes from
adsbdb and hexdb), so each test is a mistake the wall actually made or nearly made.

Run with:  pio test -e native
*/
#include <unity.h>
#include <map>
#include "core/RoutePlausibility.h"

using namespace RoutePlausibility;

void setUp() {}
void tearDown() {}

static const std::map<std::string, GeoPoint> kAirports = {
    {"EGCC", {53.35, -2.28}},  {"EGNS", {54.08, -4.62}},  {"EGHQ", {50.44, -4.99}},
    {"LFPG", {49.01,  2.55}},  {"KDTW", {42.21, -83.35}}, {"KCVG", {39.05, -84.67}},
    {"EGKK", {51.15, -0.19}},  {"EHAM", {52.31,  4.76}},  {"EGPH", {55.95, -3.37}},
    {"LTCI", {39.97, 43.88}},  {"LTFM", {41.26, 28.74}},  {"EGLL", {51.47, -0.46}},
    {"EDDM", {48.35, 11.79}},
};

static const AirportLookup kLookup = [](const std::string &icao, GeoPoint &out) {
    auto it = kAirports.find(icao);
    if (it == kAirports.end()) return false;
    out = it->second;
    return true;
};

static GeoPoint at(double lat, double lon) { GeoPoint p; p.lat = lat; p.lon = lon; return p; }

void test_parse_legs_splits_a_rotation()
{
    auto legs = parseLegs("EGKK-EHAM-EGKK");
    TEST_ASSERT_EQUAL(2, legs.size());
    TEST_ASSERT_EQUAL_STRING("EGKK", legs[0].origin.c_str());
    TEST_ASSERT_EQUAL_STRING("EHAM", legs[0].destination.c_str());
    TEST_ASSERT_EQUAL_STRING("EHAM", legs[1].origin.c_str());
    TEST_ASSERT_EQUAL_STRING("EGKK", legs[1].destination.c_str());
}

void test_parse_legs_drops_junk()
{
    TEST_ASSERT_EQUAL(0, parseLegs("Varies-Varies").size());
    TEST_ASSERT_EQUAL(0, parseLegs("").size());
    TEST_ASSERT_EQUAL(0, parseLegs("EGLL").size());
    TEST_ASSERT_EQUAL(0, parseLegs("LSZH-LSZH").size());      // a leg to where it started
    TEST_ASSERT_EQUAL(1, parseLegs(" egcc - egns ").size());  // case and spaces
    TEST_ASSERT_EQUAL_STRING("EGCC", parseLegs(" egcc - egns ")[0].origin.c_str());
}

void test_logan_28cg_prefers_hexdb_because_adsbdbs_route_is_not_where_the_aircraft_is()
{
    // G-LMTL at 53.55N 2.83W heading 100, 40 km out from Manchester.  adsbdb said
    // Manchester -> Newquay; the flight was Isle of Man -> Manchester.
    const RouteLeg adsbdb{"EGCC", "EGHQ"};
    const Choice c = chooseRoute(&adsbdb, parseLegs("EGNS-EGCC"), at(53.55, -2.83), 100, kLookup);
    TEST_ASSERT_EQUAL(Source::Hexdb, c.source);
    TEST_ASSERT_EQUAL_STRING("EGNS", c.leg.origin.c_str());
    TEST_ASSERT_EQUAL_STRING("EGCC", c.leg.destination.c_str());
}

void test_delta_229_where_both_routes_fit_hexdb_wins()
{
    // N820NW over the Irish Sea heading 301.  Paris -> Cincinnati and Paris -> Detroit both
    // fit the position; hexdb's Detroit was right.
    const RouteLeg adsbdb{"LFPG", "KCVG"};
    const Choice c = chooseRoute(&adsbdb, parseLegs("LFPG-KDTW"), at(53.84, -3.35), 301, kLookup);
    TEST_ASSERT_EQUAL(Source::Hexdb, c.source);
    TEST_ASSERT_EQUAL_STRING("KDTW", c.leg.destination.c_str());
}

void test_sources_that_agree_are_used()
{
    const RouteLeg adsbdb{"EGKK", "EHAM"};
    const Choice c = chooseRoute(&adsbdb, parseLegs("EGKK-EHAM"), at(52.0, 1.5), 60, kLookup);
    TEST_ASSERT_EQUAL(Source::Agreed, c.source);
    TEST_ASSERT_EQUAL_STRING("EHAM", c.leg.destination.c_str());
}

void test_sources_that_agree_are_dropped_when_the_aircraft_is_nowhere_near()
{
    // THY3MQ over England with Igdir -> Istanbul from both sources.
    const RouteLeg adsbdb{"LTCI", "LTFM"};
    const Choice c = chooseRoute(&adsbdb, parseLegs("LTCI-LTFM"), at(52.0, -1.0), 90, kLookup);
    TEST_ASSERT_EQUAL(Source::None, c.source);
    TEST_ASSERT_TRUE(c.note.size() > 0);
}

void test_hexdb_rotation_picks_the_leg_the_aircraft_is_flying()
{
    // Over the North Sea on the way to Amsterdam, then the same spot heading home.
    const auto legs = parseLegs("EGKK-EHAM-EGKK");
    const Choice out = chooseRoute(nullptr, legs, at(52.0, 2.0), 55, kLookup);
    TEST_ASSERT_EQUAL(Source::Hexdb, out.source);
    TEST_ASSERT_EQUAL_STRING("EHAM", out.leg.destination.c_str());

    const Choice back = chooseRoute(nullptr, legs, at(52.0, 2.0), 235, kLookup);
    TEST_ASSERT_EQUAL(Source::Hexdb, back.source);
    TEST_ASSERT_EQUAL_STRING("EGKK", back.leg.destination.c_str());
}

void test_adsbdb_alone_is_kept_when_it_fits_and_dropped_when_it_does_not()
{
    const RouteLeg fits{"EGKK", "EHAM"};
    TEST_ASSERT_EQUAL(Source::Adsbdb,
        chooseRoute(&fits, {}, at(52.0, 1.5), 60, kLookup).source);

    // The same route with the aircraft over Scotland, thousands of km off the line.
    const RouteLeg wrong{"LTCI", "LTFM"};
    TEST_ASSERT_EQUAL(Source::None,
        chooseRoute(&wrong, {}, at(56.0, -3.5), 0, kLookup).source);
}

void test_a_lone_route_is_not_dropped_for_its_heading_alone()
{
    // On the line, but the aircraft is turning away (a hold or a vector): with nothing to
    // compare it with, only distance can reject it.
    const RouteLeg adsbdb{"EGKK", "EHAM"};
    TEST_ASSERT_EQUAL(Source::Adsbdb,
        chooseRoute(&adsbdb, {}, at(52.0, 1.5), 240, kLookup).source);
}

void test_when_neither_route_fits_there_is_no_route()
{
    // Over Manchester, with Gatwick -> Amsterdam from one source and Igdir -> Istanbul from
    // the other: the aircraft is near neither line.
    const RouteLeg adsbdb{"EGKK", "EHAM"};
    const Choice c = chooseRoute(&adsbdb, parseLegs("LTCI-LTFM"), at(53.55, -2.83), 100, kLookup);
    TEST_ASSERT_EQUAL(Source::None, c.source);
    TEST_ASSERT_TRUE(c.note.size() > 0);
}

void test_unknown_airports_or_position_never_reject_a_route()
{
    // EXXX is not in the table, so the route cannot be judged: adsbdb stands, as before.
    const RouteLeg adsbdb{"EGCC", "EXXX"};
    TEST_ASSERT_EQUAL(Source::Adsbdb,
        chooseRoute(&adsbdb, parseLegs("LTCI-LTFM"), at(53.0, -2.0), 0, kLookup).source);

    // No position at all: nothing can be judged, so adsbdb stands.
    GeoPoint nowhere;
    const RouteLeg known{"EGCC", "EGHQ"};
    TEST_ASSERT_EQUAL(Source::Adsbdb,
        chooseRoute(&known, parseLegs("EGNS-EGCC"), nowhere, NAN, kLookup).source);
}

void test_hexdb_alone_with_nothing_to_judge_it_by_uses_the_first_leg()
{
    GeoPoint nowhere;
    const Choice c = chooseRoute(nullptr, parseLegs("EGKK-EHAM-EGKK"), nowhere, NAN, kLookup);
    TEST_ASSERT_EQUAL(Source::Hexdb, c.source);
    TEST_ASSERT_EQUAL_STRING("EHAM", c.leg.destination.c_str());
}

void test_no_routes_at_all_is_none()
{
    TEST_ASSERT_EQUAL(Source::None,
        chooseRoute(nullptr, {}, at(52.0, 1.5), 60, kLookup).source);
}

void test_baw32j_just_after_departure_on_the_wrong_side_of_the_airport_is_not_rejected()
{
    // BAW32J, Heathrow -> Munich, about 6 km due west of Heathrow climbing out on runway 27,
    // so heading west with Munich almost directly behind it.  The heading test read that as
    // "flying away from the destination" and threw the route out.  Near either end of a route
    // the aircraft is in the circuit or a departure turn, and its heading says nothing.
    const RouteLeg adsbdb{"EGLL", "EHAM"};               // a stale route for the callsign
    const Choice c = chooseRoute(&adsbdb, parseLegs("EGLL-EDDM"), at(51.47, -0.55), 270, kLookup);
    TEST_ASSERT_EQUAL(Source::Hexdb, c.source);
    TEST_ASSERT_EQUAL_STRING("EDDM", c.leg.destination.c_str());
}

void test_an_arrival_stacked_or_turning_near_its_destination_is_not_rejected_for_heading()
{
    // The same thing at the other end: 25 km from Heathrow heading away from it while in the hold.
    const RouteLeg adsbdb{"EDDM", "EGLL"};
    const Choice c = chooseRoute(&adsbdb, parseLegs("EHAM-EGLL"), at(51.6, 0.0), 40, kLookup);
    TEST_ASSERT_EQUAL(Source::Hexdb, c.source);
    TEST_ASSERT_EQUAL_STRING("EGLL", c.leg.destination.c_str());
}

void test_heading_is_still_judged_once_the_aircraft_is_clear_of_both_airports()
{
    // 150 km west of Heathrow heading west, with Munich behind it: the route is not the one
    // being flown, and with two routes to choose between it is not believed.
    const RouteLeg adsbdb{"EGLL", "EHAM"};
    const Choice c = chooseRoute(&adsbdb, parseLegs("EGLL-EDDM"), at(51.4, -2.6), 270, kLookup);
    TEST_ASSERT_EQUAL(Source::None, c.source);
}

void test_geometry()
{
    // Manchester to Heathrow is about 243 km, bearing about 149 degrees.
    const double d = distanceKm(kAirports.at("EGCC"), kAirports.at("EGLL"));
    TEST_ASSERT_DOUBLE_WITHIN(6.0, 243.0, d);
    TEST_ASSERT_DOUBLE_WITHIN(3.0, 149.0, bearingDeg(kAirports.at("EGCC"), kAirports.at("EGLL")));
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 20.0, angleDiffDeg(350, 10));
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 180.0, angleDiffDeg(0, 180));
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_parse_legs_splits_a_rotation);
    RUN_TEST(test_parse_legs_drops_junk);
    RUN_TEST(test_logan_28cg_prefers_hexdb_because_adsbdbs_route_is_not_where_the_aircraft_is);
    RUN_TEST(test_delta_229_where_both_routes_fit_hexdb_wins);
    RUN_TEST(test_sources_that_agree_are_used);
    RUN_TEST(test_sources_that_agree_are_dropped_when_the_aircraft_is_nowhere_near);
    RUN_TEST(test_hexdb_rotation_picks_the_leg_the_aircraft_is_flying);
    RUN_TEST(test_adsbdb_alone_is_kept_when_it_fits_and_dropped_when_it_does_not);
    RUN_TEST(test_a_lone_route_is_not_dropped_for_its_heading_alone);
    RUN_TEST(test_when_neither_route_fits_there_is_no_route);
    RUN_TEST(test_unknown_airports_or_position_never_reject_a_route);
    RUN_TEST(test_hexdb_alone_with_nothing_to_judge_it_by_uses_the_first_leg);
    RUN_TEST(test_no_routes_at_all_is_none);
    RUN_TEST(test_baw32j_just_after_departure_on_the_wrong_side_of_the_airport_is_not_rejected);
    RUN_TEST(test_an_arrival_stacked_or_turning_near_its_destination_is_not_rejected_for_heading);
    RUN_TEST(test_heading_is_still_judged_once_the_aircraft_is_clear_of_both_airports);
    RUN_TEST(test_geometry);
    return UNITY_END();
}
