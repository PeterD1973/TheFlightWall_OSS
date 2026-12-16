/*
Host tests for the Flightradar24 feed reader (utils/Fr24Feed.h).

The fixture is synthetic — made-up aircraft in the layout the live feed had on
2026-12-16 — so no response from FR24 is stored in the repository.

Covers reading one row (units untouched, codes cleaned, junk dropped), and cutting rows
out of a byte stream: any chunking, the metadata scalars, brackets and quotes inside
strings, rows too long to keep, and bodies that are not a feed at all.

Run with:  pio test -e native
*/
#include <unity.h>
#include <string>
#include <vector>
#include "utils/Fr24Feed.h"

void setUp() {}
void tearDown() {}

// id -> row, in the live layout:
// hex, lat, lon, track, alt ft, kt, squawk, receiver, type, reg, ts, from, to, flight no,
// on ground, vrate, callsign, glider, operator
static const char *kRowA = "[\"AB12CD\",51.4770,-0.5405,272,1775,202,\"\",\"T-TEST1\",\"B772\",\"G-TEST\","
                           "1797438687,\"LHR\",\"ATL\",\"XX227\",0,640,\"XXA7TG\",0,\"XXA\"]";
static const char *kRowB = "[\"EF34AB\",51.4156,-0.5194,136,3875,224,\"\",\"T-TEST1\",\"A20N\",\"D-TEST\","
                           "1797438688,\"FRA\",\"LHR\",\"YY914\",0,-512,\"YYB914\",0,\"YYB\"]";

static std::string feed(const std::vector<std::string> &rows)
{
    std::string s = "{\"full_count\":20394,\"version\":4";
    int id = 0;
    for (const std::string &r : rows)
        s += ",\"4301f" + std::to_string(1000 + id++) + "\":" + r;
    return s + "}";
}

static Fr24::Row parse(const char *json, bool expectOk = true)
{
    Fr24::Row r;
    TEST_ASSERT_EQUAL(expectOk, Fr24::parseRow(json, strlen(json), r));
    return r;
}

// Runs the scanner over `body` in pieces of `chunk` bytes, collecting every row it yields.
static std::vector<std::string> scan(const std::string &body, size_t chunk, Fr24::RowScanner &sc)
{
    std::vector<std::string> out;
    for (size_t i = 0; i < body.size(); i += chunk)
        sc.feed((const uint8_t *)body.data() + i, std::min(chunk, body.size() - i),
                [&](const char *j, size_t n) { out.emplace_back(j, n); });
    return out;
}

// ── parseRow ─────────────────────────────────────────────────────────────────

void test_a_row_is_read_with_its_units_untouched()
{
    const Fr24::Row r = parse(kRowA);
    TEST_ASSERT_EQUAL_STRING("ab12cd", r.icao24.c_str());          // lower-cased
    TEST_ASSERT_DOUBLE_WITHIN(0.00001, 51.4770, r.lat);            // ArduinoJson's parser is good to ~1e-6 degrees
    TEST_ASSERT_DOUBLE_WITHIN(0.00001, -0.5405, r.lon);
    TEST_ASSERT_EQUAL_DOUBLE(272, r.trackDeg);
    TEST_ASSERT_EQUAL_DOUBLE(1775, r.altitudeFt);                  // feet, knots, ft/min as FR24 gives them
    TEST_ASSERT_EQUAL_DOUBLE(202, r.speedKt);
    TEST_ASSERT_EQUAL_DOUBLE(640, r.vrateFpm);
    TEST_ASSERT_FALSE(r.onGround);
    TEST_ASSERT_EQUAL_STRING("B772", r.aircraftType.c_str());
    TEST_ASSERT_EQUAL_STRING("G-TEST", r.registration.c_str());
    TEST_ASSERT_EQUAL_STRING("LHR", r.originIata.c_str());
    TEST_ASSERT_EQUAL_STRING("ATL", r.destIata.c_str());
    TEST_ASSERT_EQUAL_STRING("XX227", r.flightNumber.c_str());
    TEST_ASSERT_EQUAL_STRING("XXA7TG", r.callsign.c_str());
    TEST_ASSERT_EQUAL_STRING("XXA", r.airlineIcao.c_str());
}

void test_a_negative_vertical_rate_survives()
{
    TEST_ASSERT_EQUAL_DOUBLE(-512, parse(kRowB).vrateFpm);
}

void test_the_on_ground_flag_is_read()
{
    const Fr24::Row r = parse("[\"AB12CD\",51.4,-0.5,90,0,5,\"\",\"R\",\"A320\",\"G-TEST\",1,\"LHR\",\"\",\"\",1,0,\"XXA1\",0,\"XXA\"]");
    TEST_ASSERT_TRUE(r.onGround);
}

void test_a_row_with_no_position_is_refused()
{
    parse("[\"AB12CD\",null,null,90,1000,5,\"\",\"R\",\"A320\",\"G-T\",1,\"LHR\",\"\",\"\",0,0,\"X\",0,\"X\"]", false);
    parse("[\"AB12CD\",51.4,null,90,1000,5,\"\",\"R\",\"A320\",\"G-T\",1,\"LHR\",\"\",\"\",0,0,\"X\",0,\"X\"]", false);
    parse("[\"AB12CD\",\"north\",-0.5,90,1000,5,\"\",\"R\",\"A320\",\"G-T\",1,\"LHR\",\"\",\"\",0,0,\"X\",0,\"X\"]", false);
}

void test_a_malformed_or_short_row_is_refused()
{
    parse("[\"AB12CD\",51.4,-0.5]", false);                       // too short
    parse("{\"a\":1}", false);                                    // not an array
    parse("[\"AB12CD\",51.4,-0.5,", false);                       // truncated
    parse("", false);
}

void test_missing_numbers_are_unknown_not_zero()
{
    const Fr24::Row r = parse("[\"AB12CD\",51.4,-0.5,null,null,null,\"\",\"R\",\"\",\"\",1,\"\",\"\",\"\",0,null,\"\",0,\"\"]");
    TEST_ASSERT_TRUE(isnan(r.trackDeg));
    TEST_ASSERT_TRUE(isnan(r.altitudeFt));      // not sea level
    TEST_ASSERT_TRUE(isnan(r.speedKt));         // not stationary
    TEST_ASSERT_TRUE(isnan(r.vrateFpm));        // not level flight
}

void test_airport_and_operator_codes_are_cleaned_or_dropped()
{
    // lower case is upper-cased; wrong length, digits and "N/A" are dropped
    Fr24::Row r = parse("[\"AB12CD\",51.4,-0.5,1,1,1,\"\",\"R\",\"A320\",\"G-T\",1,\"lhr\",\"N/A\",\"\",0,0,\"X\",0,\"ba\"]");
    TEST_ASSERT_EQUAL_STRING("LHR", r.originIata.c_str());
    TEST_ASSERT_EQUAL_STRING("", r.destIata.c_str());
    TEST_ASSERT_EQUAL_STRING("", r.airlineIcao.c_str());
    r = parse("[\"AB12CD\",51.4,-0.5,1,1,1,\"\",\"R\",\"A320\",\"G-T\",1,\"L1R\",\"LHRX\",\"\",0,0,\"X\",0,\"B2A\"]");
    TEST_ASSERT_EQUAL_STRING("", r.originIata.c_str());
    TEST_ASSERT_EQUAL_STRING("", r.destIata.c_str());
    TEST_ASSERT_EQUAL_STRING("", r.airlineIcao.c_str());
}

void test_a_callsign_is_trimmed()
{
    const Fr24::Row r = parse("[\"AB12CD\",51.4,-0.5,1,1,1,\"\",\"R\",\"A320\",\"G-T\",1,\"LHR\",\"AMS\",\"\",0,0,\"  XXA12  \",0,\"XXA\"]");
    TEST_ASSERT_EQUAL_STRING("XXA12", r.callsign.c_str());
}

void test_a_row_without_the_operator_field_is_still_read()
{
    // 17 elements: everything up to the callsign.  The operator is simply unknown.
    const Fr24::Row r = parse("[\"AB12CD\",51.4,-0.5,1,1,1,\"\",\"R\",\"A320\",\"G-T\",1,\"LHR\",\"AMS\",\"\",0,0,\"XXA12\"]");
    TEST_ASSERT_EQUAL_STRING("XXA12", r.callsign.c_str());
    TEST_ASSERT_EQUAL_STRING("", r.airlineIcao.c_str());
}

// ── RowScanner ───────────────────────────────────────────────────────────────

void test_rows_come_out_whole_and_metadata_is_skipped()
{
    Fr24::RowScanner sc;
    const std::vector<std::string> rows = scan(feed({kRowA, kRowB}), 100000, sc);
    TEST_ASSERT_TRUE(sc.sawRoot());
    TEST_ASSERT_EQUAL(2, sc.rows());
    TEST_ASSERT_EQUAL(2, rows.size());
    TEST_ASSERT_EQUAL_STRING(kRowA, rows[0].c_str());
    TEST_ASSERT_EQUAL_STRING(kRowB, rows[1].c_str());
}

void test_chunking_makes_no_difference()
{
    const std::string body = feed({kRowA, kRowB, kRowA});
    for (size_t chunk : {1u, 2u, 7u, 64u, 1000u})
    {
        Fr24::RowScanner sc;
        const std::vector<std::string> rows = scan(body, chunk, sc);
        TEST_ASSERT_EQUAL_MESSAGE(3, rows.size(), std::to_string(chunk).c_str());
        TEST_ASSERT_EQUAL_STRING(kRowA, rows[0].c_str());
        TEST_ASSERT_EQUAL_STRING(kRowB, rows[1].c_str());
        TEST_ASSERT_EQUAL_STRING(kRowA, rows[2].c_str());
    }
}

void test_every_yielded_row_parses()
{
    Fr24::RowScanner sc;
    const std::vector<std::string> rows = scan(feed({kRowA, kRowB}), 5, sc);
    Fr24::Row r;
    TEST_ASSERT_TRUE(Fr24::parseRow(rows[1].c_str(), rows[1].size(), r));
    TEST_ASSERT_EQUAL_STRING("D-TEST", r.registration.c_str());
}

void test_brackets_and_quotes_inside_strings_do_not_end_a_row()
{
    const char *tricky = "[\"AB12CD\",51.4,-0.5,1,1,1,\"\",\"R]\\\"[\",\"A320\",\"G-T\",1,\"LHR\",\"AMS\","
                         "\"\",0,0,\"A]B\",0,\"XXA\"]";
    Fr24::RowScanner sc;
    const std::vector<std::string> rows = scan(feed({tricky, kRowA}), 3, sc);
    TEST_ASSERT_EQUAL(2, rows.size());
    TEST_ASSERT_EQUAL_STRING(tricky, rows[0].c_str());
    Fr24::Row r;
    TEST_ASSERT_TRUE(Fr24::parseRow(rows[0].c_str(), rows[0].size(), r));
    TEST_ASSERT_EQUAL_STRING("A]B", r.callsign.c_str());
}

void test_a_key_that_looks_like_json_is_not_a_row()
{
    Fr24::RowScanner sc;
    const std::string body = "{\"[1,2]\":3,\"x{\":\"[\",\"id\":" + std::string(kRowA) + "}";
    const std::vector<std::string> rows = scan(body, 4, sc);
    TEST_ASSERT_EQUAL(1, rows.size());
    TEST_ASSERT_EQUAL_STRING(kRowA, rows[0].c_str());
}

void test_a_non_array_member_is_skipped_whole()
{
    Fr24::RowScanner sc;
    const std::string body = "{\"stats\":{\"total\":{\"ads-b\":[1,2,3]}},\"id\":" + std::string(kRowA) + "}";
    const std::vector<std::string> rows = scan(body, 6, sc);
    TEST_ASSERT_EQUAL(1, rows.size());            // the array inside "stats" is not a flight
    TEST_ASSERT_EQUAL_STRING(kRowA, rows[0].c_str());
}

void test_an_over_long_row_is_dropped_and_the_next_is_kept()
{
    const std::string huge = "[\"AB12CD\",51.4,-0.5,1,1,1,\"\",\"" + std::string(Fr24::kMaxRowBytes, 'x') +
                             "\",\"A320\",\"G-T\",1,\"LHR\",\"AMS\",\"\",0,0,\"X\",0,\"XXA\"]";
    Fr24::RowScanner sc;
    const std::vector<std::string> rows = scan(feed({kRowA, huge, kRowB}), 9, sc);
    TEST_ASSERT_EQUAL(2, rows.size());
    TEST_ASSERT_EQUAL(1, sc.oversized());
    TEST_ASSERT_EQUAL_STRING(kRowA, rows[0].c_str());
    TEST_ASSERT_EQUAL_STRING(kRowB, rows[1].c_str());
}

void test_an_empty_feed_is_a_feed_with_no_aircraft()
{
    Fr24::RowScanner sc;
    const std::vector<std::string> rows = scan("{\"full_count\":0,\"version\":4}", 5, sc);
    TEST_ASSERT_TRUE(sc.sawRoot());
    TEST_ASSERT_EQUAL(0, rows.size());
}

void test_a_body_that_is_not_a_feed_is_not_taken_for_one()
{
    Fr24::RowScanner sc;
    scan("<html><body>Access denied [403]</body></html>", 8, sc);
    TEST_ASSERT_FALSE(sc.sawRoot());
    TEST_ASSERT_EQUAL(0, sc.rows());

    Fr24::RowScanner arr;
    scan("[1,2,3]", 2, arr);                          // an array, not an object
    TEST_ASSERT_FALSE(arr.sawRoot());
    TEST_ASSERT_EQUAL(0, arr.rows());
}

void test_a_truncated_body_yields_only_the_complete_rows()
{
    std::string body = feed({kRowA, kRowB});
    body.resize(body.size() - 40);                   // cut inside the second row
    Fr24::RowScanner sc;
    const std::vector<std::string> rows = scan(body, 11, sc);
    TEST_ASSERT_EQUAL(1, rows.size());
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_row_is_read_with_its_units_untouched);
    RUN_TEST(test_a_negative_vertical_rate_survives);
    RUN_TEST(test_the_on_ground_flag_is_read);
    RUN_TEST(test_a_row_with_no_position_is_refused);
    RUN_TEST(test_a_malformed_or_short_row_is_refused);
    RUN_TEST(test_missing_numbers_are_unknown_not_zero);
    RUN_TEST(test_airport_and_operator_codes_are_cleaned_or_dropped);
    RUN_TEST(test_a_callsign_is_trimmed);
    RUN_TEST(test_a_row_without_the_operator_field_is_still_read);
    RUN_TEST(test_rows_come_out_whole_and_metadata_is_skipped);
    RUN_TEST(test_chunking_makes_no_difference);
    RUN_TEST(test_every_yielded_row_parses);
    RUN_TEST(test_brackets_and_quotes_inside_strings_do_not_end_a_row);
    RUN_TEST(test_a_key_that_looks_like_json_is_not_a_row);
    RUN_TEST(test_a_non_array_member_is_skipped_whole);
    RUN_TEST(test_an_over_long_row_is_dropped_and_the_next_is_kept);
    RUN_TEST(test_an_empty_feed_is_a_feed_with_no_aircraft);
    RUN_TEST(test_a_body_that_is_not_a_feed_is_not_taken_for_one);
    RUN_TEST(test_a_truncated_body_yields_only_the_complete_rows);
    return UNITY_END();
}
