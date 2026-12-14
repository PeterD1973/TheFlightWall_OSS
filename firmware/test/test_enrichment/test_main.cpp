/*
Host tests for the Arduino-free parts of the enrichment path:
  - parseFirstLeg (utils/RouteUtils.h) — derived from TheFlightWall_OSS by Charles
    Schwartz (chaim354), Apache-2.0; cases here are this project's own.
  - the ArduinoJson filters (utils/EnrichmentFilters.h), run against response
    bodies captured from the live APIs on 2026-12-13.  A mistyped filter key drops
    a field without any error, so each one is checked to keep what the fetchers read
    and to discard what they do not.

Run with:  pio test -e native
*/
#include <unity.h>
#include <string>
#include "utils/RouteUtils.h"
#include "utils/EnrichmentFilters.h"

void setUp() {}
void tearDown() {}

// ── parseFirstLeg ───────────────────────────────────────────────────────────
static bool leg(const char *route, std::string &o, std::string &d)
{
    char ob[8], db[8];
    const bool ok = parseFirstLeg(route, ob, sizeof ob, db, sizeof db);
    o = ob; d = db;
    return ok;
}

void test_single_leg()
{
    std::string o, d;
    TEST_ASSERT_TRUE(leg("EGKK-EHAM", o, d));
    TEST_ASSERT_EQUAL_STRING("EGKK", o.c_str());
    TEST_ASSERT_EQUAL_STRING("EHAM", d.c_str());
}

void test_rotation_takes_first_leg_not_the_tail()
{
    // The old split-at-first-dash left "KDFW-KLAX" as the destination.
    std::string o, d;
    TEST_ASSERT_TRUE(leg("KLAX-KDFW-KLAX", o, d));
    TEST_ASSERT_EQUAL_STRING("KLAX", o.c_str());
    TEST_ASSERT_EQUAL_STRING("KDFW", d.c_str());
}

void test_rejects_unusable_routes()
{
    std::string o, d;
    TEST_ASSERT_FALSE(leg("EGLL", o, d));            // no separator
    TEST_ASSERT_FALSE(leg("KLAX-KLAX", o, d));       // not a leg
    TEST_ASSERT_FALSE(leg("-EGLL", o, d));           // empty origin
    TEST_ASSERT_FALSE(leg("EGLL-", o, d));           // empty destination
    TEST_ASSERT_FALSE(leg("", o, d));
    TEST_ASSERT_FALSE(leg("EGKKXXXXXX-EHAM", o, d)); // would not fit: rejected, not truncated
    TEST_ASSERT_EQUAL_STRING("", o.c_str());         // outputs are cleared on failure
    TEST_ASSERT_EQUAL_STRING("", d.c_str());
}

void test_trims_whitespace()
{
    std::string o, d;
    TEST_ASSERT_TRUE(leg(" EGKK - EHAM\r\n", o, d));
    TEST_ASSERT_EQUAL_STRING("EGKK", o.c_str());
    TEST_ASSERT_EQUAL_STRING("EHAM", d.c_str());
}

// ── filters ─────────────────────────────────────────────────────────────────
static const char *kAdsbdbRoute =
    "{\"response\":{\"flightroute\":{\"callsign\":\"BAW117\",\"callsign_icao\":\"BAW117\","
    "\"callsign_iata\":\"BA117\",\"airline\":{\"name\":\"British Airways\",\"icao\":\"BAW\","
    "\"iata\":\"BA\",\"country\":\"United Kingdom\",\"country_iso\":\"GB\",\"callsign\":\"SPEEDBIRD\"},"
    "\"origin\":{\"country_iso_name\":\"GB\",\"country_name\":\"United Kingdom\",\"elevation\":83,"
    "\"iata_code\":\"LHR\",\"icao_code\":\"EGLL\",\"latitude\":51.4706,\"longitude\":-0.46194,"
    "\"municipality\":\"London\",\"name\":\"London Heathrow Airport\"},"
    "\"destination\":{\"country_iso_name\":\"US\",\"country_name\":\"United States\",\"elevation\":13,"
    "\"iata_code\":\"JFK\",\"icao_code\":\"KJFK\",\"latitude\":40.6398,\"longitude\":-73.7789,"
    "\"municipality\":\"New York\",\"name\":\"John F Kennedy International Airport\"}}}}";

static const char *kAdsbdbAircraft =
    "{\"response\":{\"aircraft\":{\"type\":\"A321 231SL\",\"icao_type\":\"A321\",\"manufacturer\":\"Airbus\","
    "\"mode_s\":\"A0F1BB\",\"registration\":\"N160AN\",\"registered_owner_country_iso_name\":\"US\","
    "\"registered_owner_country_name\":\"United States\",\"registered_owner_operator_flag_code\":\"AAL\","
    "\"registered_owner\":\"American Airlines\",\"url_photo\":\"https://image.airport-data.com/x.jpg\","
    "\"url_photo_thumbnail\":\"https://airport-data.com/y.jpg\"}}}";

// A private aircraft: no operator flag code (JSON null) and no photo.
static const char *kAdsbdbAircraftNullFlag =
    "{\"response\":{\"aircraft\":{\"type\":\"328-100\",\"icao_type\":\"D328\",\"manufacturer\":\"Dornier\","
    "\"mode_s\":\"400D5F\",\"registration\":\"G-CJAC\",\"registered_owner_operator_flag_code\":null,"
    "\"registered_owner\":\"CORPORATE JET SERVICES LTD\",\"url_photo\":null}}}";

static const char *kHexdbAircraft =
    "{\"ModeS\": \"A0F1BB\", \"Registration\": \"N160AN\", \"Manufacturer\": \"Airbus\", "
    "\"ICAOTypeCode\": \"A321\", \"Type\": \"A321 231SL\", \"RegisteredOwners\": \"American Airlines\", "
    "\"OperatorFlagCode\": \"AAL\"}";

static const char *kHexdbRoute  = "{\"flight\": \"QFA12\", \"route\": \"KLAX-YSSY\", \"updatetime\": 1542484457}";
static const char *kHexdbAirport =
    "{\"country_code\": \"GB\", \"region_name\": \"England\", \"iata\": \"LHR\", \"icao\": \"EGLL\", "
    "\"airport\": \"Heathrow Airport\", \"latitude\": 51.4775, \"longitude\": -0.461389}";

static JsonDocument parse(const char *json, void (*buildFilter)(JsonDocument &))
{
    JsonDocument filter;
    buildFilter(filter);
    JsonDocument doc;
    const DeserializationError err =
        deserializeJson(doc, json, DeserializationOption::Filter(filter));
    TEST_ASSERT_FALSE_MESSAGE(err, err.c_str());
    return doc;
}

void test_adsbdb_route_filter()
{
    JsonDocument doc = parse(kAdsbdbRoute, EnrichmentFilters::adsbdbRoute);
    JsonVariantConst fr = doc.as<JsonVariantConst>()["response"]["flightroute"];

    TEST_ASSERT_EQUAL_STRING("British Airways", fr["airline"]["name"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("BAW",  fr["airline"]["icao"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("EGLL", fr["origin"]["icao_code"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("LHR",  fr["origin"]["iata_code"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("KJFK", fr["destination"]["icao_code"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("JFK",  fr["destination"]["iata_code"].as<const char *>());

    // Discarded: nothing reads these, and the callsign IATA form ("BA117") must not
    // reach the display.
    TEST_ASSERT_TRUE(fr["callsign_iata"].isNull());
    TEST_ASSERT_TRUE(fr["airline"]["iata"].isNull());
    TEST_ASSERT_TRUE(fr["origin"]["latitude"].isNull());
    TEST_ASSERT_TRUE(fr["origin"]["name"].isNull());
    TEST_ASSERT_TRUE(fr["destination"]["country_name"].isNull());
}

void test_adsbdb_aircraft_filter()
{
    JsonDocument doc = parse(kAdsbdbAircraft, EnrichmentFilters::adsbdbAircraft);
    JsonVariantConst ac = doc.as<JsonVariantConst>()["response"]["aircraft"];

    TEST_ASSERT_EQUAL_STRING("A321",             ac["icao_type"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("N160AN",           ac["registration"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("AAL",              ac["registered_owner_operator_flag_code"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("American Airlines", ac["registered_owner"].as<const char *>());
    TEST_ASSERT_TRUE(ac["url_photo"].isNull());
    TEST_ASSERT_TRUE(ac["manufacturer"].isNull());
}

void test_adsbdb_aircraft_null_flag_code_is_not_text()
{
    JsonDocument doc = parse(kAdsbdbAircraftNullFlag, EnrichmentFilters::adsbdbAircraft);
    JsonVariantConst ac = doc.as<JsonVariantConst>()["response"]["aircraft"];

    TEST_ASSERT_FALSE(ac["registered_owner_operator_flag_code"].is<const char *>());
    TEST_ASSERT_EQUAL_STRING("D328", ac["icao_type"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("G-CJAC", ac["registration"].as<const char *>());
}

void test_hexdb_filters()
{
    JsonDocument a = parse(kHexdbAircraft, EnrichmentFilters::hexdbAircraft);
    TEST_ASSERT_EQUAL_STRING("N160AN",           a["Registration"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("A321",             a["ICAOTypeCode"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("AAL",              a["OperatorFlagCode"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("American Airlines", a["RegisteredOwners"].as<const char *>());
    TEST_ASSERT_TRUE(a["Manufacturer"].isNull());
    TEST_ASSERT_TRUE(a["ModeS"].isNull());

    JsonDocument r = parse(kHexdbRoute, EnrichmentFilters::hexdbRoute);
    TEST_ASSERT_EQUAL_STRING("KLAX-YSSY", r["route"].as<const char *>());
    TEST_ASSERT_TRUE(r["updatetime"].isNull());

    JsonDocument ap = parse(kHexdbAirport, EnrichmentFilters::hexdbAirport);
    TEST_ASSERT_EQUAL_STRING("LHR", ap["iata"].as<const char *>());
    TEST_ASSERT_TRUE(ap["latitude"].isNull());
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_single_leg);
    RUN_TEST(test_rotation_takes_first_leg_not_the_tail);
    RUN_TEST(test_rejects_unusable_routes);
    RUN_TEST(test_trims_whitespace);
    RUN_TEST(test_adsbdb_route_filter);
    RUN_TEST(test_adsbdb_aircraft_filter);
    RUN_TEST(test_adsbdb_aircraft_null_flag_code_is_not_text);
    RUN_TEST(test_hexdb_filters);
    return UNITY_END();
}
