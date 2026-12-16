/*
Host tests for the position-source logic that has no Arduino dependency:
  - which internet source a saved setting means (utils/PositionSource.h),
  - reading readsb-format rows (utils/ReadsbFeed.h): finite-number-or-unknown, the
    "ground" altitude sentinel, and the adsb.lol field filter.

The rows are real ones captured from api.adsb.lol on 2026-12-14 (field order and
values as served; a few irrelevant fields kept so the filter has something to
discard).

Run with:  pio test -e native
*/
#include <unity.h>
#include <math.h>
#include "utils/PositionSource.h"
#include "utils/ReadsbFeed.h"

void setUp() {}
void tearDown() {}

// ── source selection ────────────────────────────────────────────────────────
void test_default_is_adsblol()
{
    TEST_ASSERT_EQUAL(POSITION_SOURCE_ADSBLOL, resolvePositionSource(POSITION_SOURCE_ADSBLOL));
    TEST_ASSERT_EQUAL(0, POSITION_SOURCE_ADSBLOL);      // the value an unset/zeroed setting holds
}

void test_opensky_only_when_chosen()
{
    TEST_ASSERT_EQUAL(POSITION_SOURCE_OPENSKY, resolvePositionSource(POSITION_SOURCE_OPENSKY));
}

void test_flightradar24_is_value_3_and_only_3()
{
    TEST_ASSERT_EQUAL(3, POSITION_SOURCE_FLIGHTRADAR24);
    TEST_ASSERT_EQUAL(POSITION_SOURCE_FLIGHTRADAR24, resolvePositionSource(3));
    // A stored 2 is the old build's adsb.lol and must never switch a wall onto the scrape.
    TEST_ASSERT_EQUAL(POSITION_SOURCE_ADSBLOL, resolvePositionSource(2));
}

void test_flightradar24_is_never_a_fallback_and_falls_back_to_adsblol()
{
    TEST_ASSERT_EQUAL(POSITION_SOURCE_OPENSKY,  fallbackPositionSource(POSITION_SOURCE_ADSBLOL));
    TEST_ASSERT_EQUAL(POSITION_SOURCE_ADSBLOL,  fallbackPositionSource(POSITION_SOURCE_OPENSKY));
    TEST_ASSERT_EQUAL(POSITION_SOURCE_ADSBLOL,  fallbackPositionSource(POSITION_SOURCE_FLIGHTRADAR24));
    // Whatever is chosen, the source tried second is never Flightradar24.
    for (int v = 0; v < 256; ++v)
        TEST_ASSERT_NOT_EQUAL(POSITION_SOURCE_FLIGHTRADAR24,
                              fallbackPositionSource(resolvePositionSource((uint8_t)v)));
}

void test_retired_and_corrupt_values_fall_to_adsblol()
{
    // The earlier build's 2 (adsb.lol) and anything else out of range.
    TEST_ASSERT_EQUAL(POSITION_SOURCE_ADSBLOL, resolvePositionSource(2));
    TEST_ASSERT_EQUAL(POSITION_SOURCE_ADSBLOL, resolvePositionSource(7));
    TEST_ASSERT_EQUAL(POSITION_SOURCE_ADSBLOL, resolvePositionSource(255));
}

// ── readsb numbers and altitude ─────────────────────────────────────────────
static JsonDocument parse(const char *json)
{
    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, json);
    TEST_ASSERT_FALSE_MESSAGE(err, err.c_str());
    return doc;
}

void test_number_accepts_ints_and_floats_only()
{
    JsonDocument d = parse("{\"i\":512,\"f\":463.3,\"z\":0,\"s\":\"12\",\"b\":true,\"n\":null,\"a\":[1],\"o\":{}}");
    JsonVariantConst v = d.as<JsonVariantConst>();
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 512.0,  Readsb::number(v["i"]));
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 463.3,  Readsb::number(v["f"]));
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 0.0,    Readsb::number(v["z"]));   // zero is a real value
    TEST_ASSERT_TRUE(isnan(Readsb::number(v["s"])));            // numeric string: not a number
    TEST_ASSERT_TRUE(isnan(Readsb::number(v["b"])));            // true must not become 1.0
    TEST_ASSERT_TRUE(isnan(Readsb::number(v["n"])));
    TEST_ASSERT_TRUE(isnan(Readsb::number(v["a"])));            // array/object must not become 0.0
    TEST_ASSERT_TRUE(isnan(Readsb::number(v["o"])));
    TEST_ASSERT_TRUE(isnan(Readsb::number(v["missing"])));
}

void test_altitude_numeric_is_airborne()
{
    JsonDocument d = parse("{\"alt_baro\":20825}");
    bool ground = true;
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 20825.0, Readsb::altitudeFeet(d.as<JsonVariantConst>()["alt_baro"], ground));
    TEST_ASSERT_FALSE(ground);
}

void test_altitude_ground_sentinel_is_flagged_not_read_as_zero()
{
    JsonDocument d = parse("{\"alt_baro\":\"ground\"}");
    bool ground = false;
    const double ft = Readsb::altitudeFeet(d.as<JsonVariantConst>()["alt_baro"], ground);
    TEST_ASSERT_TRUE(ground);
    TEST_ASSERT_TRUE(isnan(ft));    // not 0 — that would read as sea level
}

void test_altitude_missing_or_odd_is_unknown_not_ground()
{
    bool ground = true;
    JsonDocument d = parse("{\"a\":\"unknown\",\"n\":null}");
    JsonVariantConst v = d.as<JsonVariantConst>();

    TEST_ASSERT_TRUE(isnan(Readsb::altitudeFeet(v["a"], ground)));
    TEST_ASSERT_FALSE(ground);                                    // only "ground" means ground
    TEST_ASSERT_TRUE(isnan(Readsb::altitudeFeet(v["n"], ground)));
    TEST_ASSERT_FALSE(ground);
    TEST_ASSERT_TRUE(isnan(Readsb::altitudeFeet(v["missing"], ground)));
    TEST_ASSERT_FALSE(ground);
}

// ── adsb.lol filter against real rows ───────────────────────────────────────
static const char *kResponse =
    "{\"ac\":["
    // airborne airline: every field we read, plus ones we do not
    "{\"hex\":\"600b20\",\"flight\":\"AZG396  \",\"r\":\"4K-SW800\",\"t\":\"B744\",\"lat\":51.643982,"
    "\"lon\":-0.854645,\"alt_baro\":20825,\"alt_geom\":21525,\"gs\":463.3,\"track\":139.64,"
    "\"baro_rate\":512,\"geom_rate\":544,\"seen_pos\":0.03,\"type\":\"adsb_icao\",\"ias\":332,\"tas\":450,"
    "\"mach\":0.728,\"squawk\":\"4741\",\"category\":\"A5\",\"nav_qnh\":1013.6,\"dst\":18.344,\"dir\":304.8},"
    // on the surface, with a callsign, registration and type
    "{\"hex\":\"4d2132\",\"flight\":\"VJT968  \",\"r\":\"9H-VJW\",\"t\":\"GLEX\",\"lat\":51.277439,"
    "\"lon\":-0.780735,\"alt_baro\":\"ground\",\"gs\":3.8,\"seen_pos\":1.095,\"type\":\"adsb_icao\","
    "\"squawk\":\"7532\",\"category\":\"A3\",\"dst\":16.939,\"dir\":227.1},"
    // on the surface, nothing but a position
    "{\"hex\":\"42592e\",\"lat\":51.281212,\"lon\":-0.773773,\"alt_baro\":\"ground\",\"gs\":0.0,"
    "\"seen_pos\":12.106,\"type\":\"adsb_icao_nt\",\"category\":\"C2\"},"
    // flagged military in the feed's database (a University Air Squadron Grob)
    "{\"hex\":\"400ea8\",\"flight\":\"UAA276  \",\"r\":\"G-BYXK\",\"t\":\"G115\",\"dbFlags\":1,"
    "\"lat\":53.6,\"lon\":-3.0,\"alt_baro\":2750,\"gs\":90.5,\"seen_pos\":0.4}"
    "],\"msg\":\"No error\",\"now\":1765739000000,\"total\":4,\"ctime\":1765739000000,\"ptime\":1}";

static JsonDocument filteredResponse()
{
    JsonDocument filter;
    Readsb::adsbLolFilter(filter);
    JsonDocument doc;
    const DeserializationError err =
        deserializeJson(doc, kResponse, DeserializationOption::Filter(filter));
    TEST_ASSERT_FALSE_MESSAGE(err, err.c_str());
    return doc;
}

void test_filter_keeps_every_field_the_fetcher_reads()
{
    JsonDocument doc = filteredResponse();
    JsonArrayConst ac = doc["ac"].as<JsonArrayConst>();
    TEST_ASSERT_EQUAL(4, ac.size());

    JsonObjectConst a = ac[0];
    TEST_ASSERT_EQUAL_STRING("600b20",   a["hex"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("AZG396  ", a["flight"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("4K-SW800", a["r"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("B744",     a["t"].as<const char *>());
    TEST_ASSERT_EQUAL(1, ac[3]["dbFlags"].as<int>());      // the military row
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 51.643982,  a["lat"].as<double>());
    TEST_ASSERT_DOUBLE_WITHIN(0.001, -0.854645,  a["lon"].as<double>());
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 20825.0,    a["alt_baro"].as<double>());
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 21525.0,    a["alt_geom"].as<double>());
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 463.3,      a["gs"].as<double>());
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 139.64,     a["track"].as<double>());
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 512.0,      a["baro_rate"].as<double>());
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 544.0,      a["geom_rate"].as<double>());
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 0.03,       a["seen_pos"].as<double>());
}

void test_filter_discards_fields_nothing_reads()
{
    JsonDocument doc = filteredResponse();
    JsonObjectConst a = doc["ac"][0];
    TEST_ASSERT_TRUE(a["ias"].isNull());
    TEST_ASSERT_TRUE(a["mach"].isNull());
    TEST_ASSERT_TRUE(a["nav_qnh"].isNull());
    TEST_ASSERT_TRUE(a["squawk"].isNull());
    TEST_ASSERT_TRUE(a["dst"].isNull());           // distance is recomputed from our own centre
    TEST_ASSERT_TRUE(doc["msg"].isNull());
    TEST_ASSERT_TRUE(doc["total"].isNull());
}

void test_filtered_ground_rows_still_read_as_ground()
{
    JsonDocument doc = filteredResponse();
    bool ground = false;

    // The ground row that has a callsign...
    Readsb::altitudeFeet(doc["ac"][1]["alt_baro"], ground);
    TEST_ASSERT_TRUE(ground);
    // ...and the bare one that has nothing else.
    ground = false;
    Readsb::altitudeFeet(doc["ac"][2]["alt_baro"], ground);
    TEST_ASSERT_TRUE(ground);

    // The airborne row must not.
    Readsb::altitudeFeet(doc["ac"][0]["alt_baro"], ground);
    TEST_ASSERT_FALSE(ground);
}

void test_row_missing_optional_fields_reads_as_unknown_not_zero()
{
    JsonDocument doc = filteredResponse();
    JsonVariantConst bare = doc["ac"][2];
    TEST_ASSERT_TRUE(isnan(Readsb::number(bare["track"])));
    TEST_ASSERT_TRUE(isnan(Readsb::number(bare["baro_rate"])));
    TEST_ASSERT_TRUE(isnan(Readsb::number(bare["alt_geom"])));
    TEST_ASSERT_TRUE(bare["flight"].isNull());
    TEST_ASSERT_TRUE(bare["r"].isNull());
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_default_is_adsblol);
    RUN_TEST(test_opensky_only_when_chosen);
    RUN_TEST(test_flightradar24_is_value_3_and_only_3);
    RUN_TEST(test_flightradar24_is_never_a_fallback_and_falls_back_to_adsblol);
    RUN_TEST(test_retired_and_corrupt_values_fall_to_adsblol);
    RUN_TEST(test_number_accepts_ints_and_floats_only);
    RUN_TEST(test_altitude_numeric_is_airborne);
    RUN_TEST(test_altitude_ground_sentinel_is_flagged_not_read_as_zero);
    RUN_TEST(test_altitude_missing_or_odd_is_unknown_not_ground);
    RUN_TEST(test_filter_keeps_every_field_the_fetcher_reads);
    RUN_TEST(test_filter_discards_fields_nothing_reads);
    RUN_TEST(test_filtered_ground_rows_still_read_as_ground);
    RUN_TEST(test_row_missing_optional_fields_reads_as_unknown_not_zero);
    return UNITY_END();
}
