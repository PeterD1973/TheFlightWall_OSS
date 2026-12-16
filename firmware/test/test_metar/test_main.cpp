/*
Host tests for utils/MetarFeed.h: reading METAR rows and choosing the station.

The rows are real ones captured from aviationweather.gov on 2026-12-15 (field order and
values as served; rawOb, receiptTime and qcField dropped).  They were picked for the
awkward cases: EGNM is fog with a vertical-visibility sky and an empty cloud list,
EGLL reports visibility as the string "6+", KJFK is US (sub-mile visibility, two
cloud layers, a fractional pressure), and NCPL reports nothing but the time and has
no coordinates.

Run with:  pio test -e native
*/
#include <unity.h>
#include <math.h>
#include <string.h>
#include "utils/MetarFeed.h"

void setUp() {}
void tearDown() {}

static const char *kEGNM =
    "{\"icaoId\":\"EGNM\",\"obsTime\":1797331800,\"temp\":11,\"dewp\":11,\"wdir\":150,\"wspd\":4,"
    "\"visib\":0.68,\"altim\":1015,\"wxString\":\"-DZ BR\",\"lat\":53.862,\"lon\":-1.665,"
    "\"name\":\"Leeds Bradford Intl, EN, GB\",\"cover\":\"OVX\",\"clouds\":[],\"fltCat\":\"LIFR\"}";
static const char *kEGLL =
    "{\"icaoId\":\"EGLL\",\"obsTime\":1797331800,\"temp\":13,\"dewp\":10,\"wdir\":210,\"wspd\":13,"
    "\"visib\":\"6+\",\"altim\":1022,\"lat\":51.477,\"lon\":-0.461,\"name\":\"London Heathrow, EN, GB\","
    "\"cover\":\"BKN\",\"clouds\":[{\"cover\":\"SCT\",\"base\":2000},{\"cover\":\"BKN\",\"base\":3200}],"
    "\"fltCat\":\"VFR\"}";
static const char *kKJFK =
    "{\"icaoId\":\"KJFK\",\"obsTime\":1797331860,\"temp\":13.3,\"dewp\":13.3,\"wdir\":190,\"wspd\":5,"
    "\"visib\":0.25,\"altim\":1002.5,\"wxString\":\"BR\",\"lat\":40.6392,\"lon\":-73.7639,"
    "\"name\":\"New York/JF Kennedy Intl, NY, US\",\"cover\":\"OVC\","
    "\"clouds\":[{\"cover\":\"BKN\",\"base\":200},{\"cover\":\"OVC\",\"base\":1200}],\"fltCat\":\"LIFR\"}";
static const char *kEGPH =
    "{\"icaoId\":\"EGPH\",\"obsTime\":1797331800,\"temp\":11,\"dewp\":6,\"wdir\":230,\"wspd\":6,"
    "\"visib\":\"6+\",\"altim\":1012,\"lat\":55.952,\"lon\":-3.36,\"cover\":\"CAVOK\",\"clouds\":[],\"fltCat\":\"VFR\"}";
static const char *kNCPL =
    "{\"icaoId\":\"NCPL\",\"obsTime\":1797332400,\"temp\":26,\"dewp\":22,\"wdir\":80,\"wspd\":8,\"altim\":1012,"
    "\"name\":\"null, , null\"}";

static JsonDocument parse(const char *json)
{
    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, json);
    TEST_ASSERT_FALSE_MESSAGE(err, err.c_str());
    return doc;
}

static Metar::Observation obs(const char *json)
{
    JsonDocument doc = parse(json);
    Metar::Observation o;
    TEST_ASSERT_TRUE(Metar::parseObservation(doc.as<JsonObjectConst>(), o));
    return o;
}

// ── a fog report ────────────────────────────────────────────────────────────
void test_fog_station_reads_in_full()
{
    const Metar::Observation o = obs(kEGNM);
    TEST_ASSERT_EQUAL_STRING("EGNM", o.icao);
    TEST_ASSERT_EQUAL_STRING("Leeds Bradford Intl", o.name);     // up to the first comma
    TEST_ASSERT_EQUAL(Metar::Category::LIFR, o.category);
    TEST_ASSERT_TRUE(o.hasWind);
    TEST_ASSERT_EQUAL(150, o.windDirDeg);
    TEST_ASSERT_EQUAL(4, o.windKt);
    TEST_ASSERT_EQUAL(0, o.gustKt);
    TEST_ASSERT_TRUE(o.hasVis);
    TEST_ASSERT_FALSE(o.visAtLeast);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 1.0943f, o.visKm);           // 0.68 SM = 1100 m
    TEST_ASSERT_EQUAL_STRING("-DZ BR", o.wx);
    TEST_ASSERT_EQUAL_UINT32(1797331800u, o.obsTime);
}

void test_vertical_visibility_with_no_height_is_an_obscured_sky_not_a_clear_one()
{
    const Metar::Observation o = obs(kEGNM);                      // "cover":"OVX","clouds":[]
    TEST_ASSERT_TRUE(o.skyObscured);
    TEST_ASSERT_FALSE(o.skyClear);
    TEST_ASSERT_EQUAL(-1, o.ceilingFt);
    char b[32];
    Metar::formatSky(o, b, sizeof b);     TEST_ASSERT_EQUAL_STRING("Sky obscured", b);
    Metar::formatCeiling(o, b, sizeof b); TEST_ASSERT_EQUAL_STRING("Ceiling VV", b);
}

void test_vertical_visibility_layer_with_a_height_is_the_ceiling()
{
    const Metar::Observation o = obs(
        "{\"icaoId\":\"XXXX\",\"cover\":\"OVX\",\"clouds\":[{\"cover\":\"OVX\",\"base\":100}]}");
    TEST_ASSERT_TRUE(o.skyObscured);
    TEST_ASSERT_EQUAL(100, o.ceilingFt);
    char b[32];
    Metar::formatCeiling(o, b, sizeof b); TEST_ASSERT_EQUAL_STRING("Ceiling VV 100ft", b);
}

// ── visibility ──────────────────────────────────────────────────────────────
void test_six_plus_is_a_floor_not_six_miles()
{
    const Metar::Observation o = obs(kEGLL);
    TEST_ASSERT_TRUE(o.hasVis);
    TEST_ASSERT_TRUE(o.visAtLeast);
    char b[32];
    Metar::formatVisibility(o, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("Vis 10km+", b);
}

void test_visibility_formats()
{
    char b[32];
    Metar::formatVisibility(obs(kEGNM), b, sizeof b);   TEST_ASSERT_EQUAL_STRING("Vis 1100m", b);
    Metar::formatVisibility(obs(kKJFK), b, sizeof b);   TEST_ASSERT_EQUAL_STRING("Vis 400m", b);
    Metar::formatVisibility(obs("{\"icaoId\":\"X\",\"visib\":3}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("Vis 4800m", b);
    Metar::formatVisibility(obs("{\"icaoId\":\"X\",\"visib\":5}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("Vis 8km", b);
    Metar::formatVisibility(obs("{\"icaoId\":\"X\",\"visib\":10}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("Vis 16km", b);
}

void test_missing_visibility_is_not_fog()
{
    const Metar::Observation o = obs(kNCPL);
    TEST_ASSERT_FALSE(o.hasVis);
    char b[32];
    Metar::formatVisibility(o, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("", b);
}

// ── wind ────────────────────────────────────────────────────────────────────
void test_wind_formats()
{
    char b[32];
    Metar::formatWind(obs(kEGNM), b, sizeof b);   TEST_ASSERT_EQUAL_STRING("Wind 150/4kt", b);
    Metar::formatWind(obs("{\"icaoId\":\"X\",\"wdir\":\"VRB\",\"wspd\":3}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("Wind VRB/3kt", b);
    Metar::formatWind(obs("{\"icaoId\":\"X\",\"wdir\":0,\"wspd\":0}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("Wind calm", b);
    Metar::formatWind(obs("{\"icaoId\":\"X\",\"wdir\":270,\"wspd\":18,\"wgst\":31}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("Wind 270/18kt G31", b);
    Metar::formatWind(obs("{\"icaoId\":\"X\",\"wdir\":5,\"wspd\":9}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("Wind 005/9kt", b);                  // leading zeros, as read on a METAR
}

void test_no_wind_report_prints_nothing()
{
    char b[32];
    Metar::formatWind(obs("{\"icaoId\":\"X\"}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("", b);
}

// ── cloud and ceiling ───────────────────────────────────────────────────────
void test_ceiling_is_lowest_broken_or_overcast_not_lowest_cloud()
{
    Metar::Observation o = obs(
        "{\"icaoId\":\"X\",\"clouds\":[{\"cover\":\"FEW\",\"base\":500},{\"cover\":\"BKN\",\"base\":3200},"
        "{\"cover\":\"OVC\",\"base\":5000}]}");
    TEST_ASSERT_EQUAL(3200, o.ceilingFt);
    char b[32];
    Metar::formatSky(o, b, sizeof b);     TEST_ASSERT_EQUAL_STRING("FEW005 BKN032 OVC050", b);
    Metar::formatCeiling(o, b, sizeof b); TEST_ASSERT_EQUAL_STRING("Ceiling 3200ft", b);
}

void test_few_and_scattered_are_no_ceiling()
{
    const Metar::Observation o = obs(kEGLL);                      // SCT020 BKN032 → ceiling 3200
    TEST_ASSERT_EQUAL(3200, o.ceilingFt);
    const Metar::Observation s = obs(
        "{\"icaoId\":\"X\",\"clouds\":[{\"cover\":\"FEW\",\"base\":2000},{\"cover\":\"SCT\",\"base\":4000}]}");
    TEST_ASSERT_EQUAL(-1, s.ceilingFt);
    char b[32];
    Metar::formatCeiling(s, b, sizeof b); TEST_ASSERT_EQUAL_STRING("Ceiling none", b);
}

void test_us_overcast_reads_lowest_ceiling()
{
    const Metar::Observation o = obs(kKJFK);                      // BKN002 OVC012
    TEST_ASSERT_EQUAL(200, o.ceilingFt);
    char b[32];
    Metar::formatSky(o, b, sizeof b);     TEST_ASSERT_EQUAL_STRING("BKN002 OVC012", b);
}

void test_cavok_and_clear_are_clear_not_unknown()
{
    char b[32];
    Metar::Observation o = obs(kEGPH);
    TEST_ASSERT_TRUE(o.skyClear);
    Metar::formatSky(o, b, sizeof b);     TEST_ASSERT_EQUAL_STRING("Sky clear", b);
    Metar::formatCeiling(o, b, sizeof b); TEST_ASSERT_EQUAL_STRING("Ceiling none", b);
    o = obs("{\"icaoId\":\"X\",\"clouds\":[{\"cover\":\"CLR\",\"base\":null}]}");
    TEST_ASSERT_TRUE(o.skyClear);
}

void test_silent_about_cloud_prints_nothing()
{
    const Metar::Observation o = obs(kNCPL);                      // no cover, no clouds
    char b[32];
    Metar::formatSky(o, b, sizeof b);     TEST_ASSERT_EQUAL_STRING("", b);
    Metar::formatCeiling(o, b, sizeof b); TEST_ASSERT_EQUAL_STRING("", b);
}

void test_layer_with_null_base_is_kept_without_a_height()
{
    const Metar::Observation o = obs("{\"icaoId\":\"X\",\"clouds\":[{\"cover\":\"BKN\",\"base\":null}]}");
    TEST_ASSERT_EQUAL(1, o.layerCount);
    TEST_ASSERT_EQUAL(-1, o.layers[0].baseFt);
    TEST_ASSERT_EQUAL(-1, o.ceilingFt);                           // no height, so no ceiling to quote
}

// ── temperature and pressure ────────────────────────────────────────────────
void test_temperature_and_pressure()
{
    char b[32];
    Metar::formatTempPressure(obs(kEGNM), b, sizeof b);  TEST_ASSERT_EQUAL_STRING("11/11C Q1015", b);
    Metar::formatTempPressure(obs(kKJFK), b, sizeof b);  TEST_ASSERT_EQUAL_STRING("13/13C Q1003", b);  // 1002.5 rounds up
    Metar::formatTempPressure(obs("{\"icaoId\":\"X\",\"temp\":-4,\"dewp\":-7,\"altim\":988}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("-4/-7C Q988", b);
}

void test_zero_degrees_is_a_reading_and_absent_is_not()
{
    char b[32];
    Metar::formatTempPressure(obs("{\"icaoId\":\"X\",\"temp\":0,\"dewp\":0}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("0/0C", b);
    Metar::formatTempPressure(obs("{\"icaoId\":\"X\"}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("", b);
    Metar::formatTempPressure(obs("{\"icaoId\":\"X\",\"altim\":1013}"), b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("Q1013", b);                         // pressure alone, no stray leading space
}

void test_implausible_pressure_is_dropped()
{
    TEST_ASSERT_FALSE(obs("{\"icaoId\":\"X\",\"altim\":29.92}").hasPressure);   // inHg, not hPa
    TEST_ASSERT_FALSE(obs("{\"icaoId\":\"X\",\"altim\":0}").hasPressure);
}

// ── rows with no identity, categories ───────────────────────────────────────
void test_row_without_identifier_is_rejected()
{
    JsonDocument d = parse("{\"temp\":10}");
    Metar::Observation o;
    TEST_ASSERT_FALSE(Metar::parseObservation(d.as<JsonObjectConst>(), o));
    d = parse("{\"icaoId\":\"\"}");
    TEST_ASSERT_FALSE(Metar::parseObservation(d.as<JsonObjectConst>(), o));
}

void test_categories()
{
    TEST_ASSERT_EQUAL(Metar::Category::VFR,  Metar::parseCategory("VFR"));
    TEST_ASSERT_EQUAL(Metar::Category::MVFR, Metar::parseCategory("MVFR"));
    TEST_ASSERT_EQUAL(Metar::Category::IFR,  Metar::parseCategory("IFR"));
    TEST_ASSERT_EQUAL(Metar::Category::LIFR, Metar::parseCategory("LIFR"));
    TEST_ASSERT_EQUAL(Metar::Category::Unknown, Metar::parseCategory("vfr"));
    TEST_ASSERT_EQUAL(Metar::Category::Unknown, Metar::parseCategory(nullptr));
    TEST_ASSERT_EQUAL(Metar::Category::Unknown, obs(kNCPL).category);
}

// ── risk levels ─────────────────────────────────────────────────────────────
static Metar::Category visCat(double sm)
{
    char json[64];
    snprintf(json, sizeof json, "{\"icaoId\":\"X\",\"visib\":%g}", sm);
    return Metar::visibilityCategory(obs(json));
}

void test_visibility_category_boundaries_follow_the_flight_categories()
{
    TEST_ASSERT_EQUAL(Metar::Category::VFR,  visCat(10));
    TEST_ASSERT_EQUAL(Metar::Category::VFR,  visCat(5.1));
    TEST_ASSERT_EQUAL(Metar::Category::MVFR, visCat(5));      // exactly 5 SM is not "more than 5"
    TEST_ASSERT_EQUAL(Metar::Category::MVFR, visCat(3));
    TEST_ASSERT_EQUAL(Metar::Category::IFR,  visCat(2.9));
    TEST_ASSERT_EQUAL(Metar::Category::IFR,  visCat(1));
    TEST_ASSERT_EQUAL(Metar::Category::LIFR, visCat(0.9));
    TEST_ASSERT_EQUAL(Metar::Category::LIFR, visCat(0));      // zero visibility is a reading, and the worst one
}

void test_visibility_floor_reads_as_good()
{
    TEST_ASSERT_EQUAL(Metar::Category::VFR, Metar::visibilityCategory(obs(kEGLL)));   // "6+"
}

void test_missing_visibility_has_no_category()
{
    TEST_ASSERT_EQUAL(Metar::Category::Unknown, Metar::visibilityCategory(obs(kNCPL)));
}

static Metar::Category ceilCat(int ft)
{
    char json[96];
    snprintf(json, sizeof json, "{\"icaoId\":\"X\",\"clouds\":[{\"cover\":\"BKN\",\"base\":%d}]}", ft);
    return Metar::ceilingCategory(obs(json));
}

void test_ceiling_category_boundaries_follow_the_flight_categories()
{
    TEST_ASSERT_EQUAL(Metar::Category::VFR,  ceilCat(3100));
    TEST_ASSERT_EQUAL(Metar::Category::MVFR, ceilCat(3000));   // exactly 3000 is not "above 3000"
    TEST_ASSERT_EQUAL(Metar::Category::MVFR, ceilCat(1000));
    TEST_ASSERT_EQUAL(Metar::Category::IFR,  ceilCat(900));
    TEST_ASSERT_EQUAL(Metar::Category::IFR,  ceilCat(500));
    TEST_ASSERT_EQUAL(Metar::Category::LIFR, ceilCat(400));
    TEST_ASSERT_EQUAL(Metar::Category::LIFR, ceilCat(0));
}

void test_no_ceiling_is_good_and_a_hidden_sky_is_not()
{
    TEST_ASSERT_EQUAL(Metar::Category::VFR,  Metar::ceilingCategory(obs(kEGPH)));          // CAVOK
    TEST_ASSERT_EQUAL(Metar::Category::VFR,  Metar::ceilingCategory(obs(
        "{\"icaoId\":\"X\",\"clouds\":[{\"cover\":\"FEW\",\"base\":300}]}")));    // few at 300 ft is not a ceiling
    TEST_ASSERT_EQUAL(Metar::Category::LIFR, Metar::ceilingCategory(obs(kEGNM)));          // OVX, no height
    TEST_ASSERT_EQUAL(Metar::Category::Unknown, Metar::ceilingCategory(obs(kNCPL)));       // said nothing about cloud
}

void test_header_category_is_the_worse_of_the_two_rows()
{
    // The reason the rows use the category boundaries: for every real row, the
    // category the API reports is exactly the worse of the two.
    for (const char *json : { kEGNM, kEGLL, kKJFK, kEGPH })
    {
        const Metar::Observation o = obs(json);
        const Metar::Category v = Metar::visibilityCategory(o);
        const Metar::Category c = Metar::ceilingCategory(o);
        const Metar::Category worst = (uint8_t)v > (uint8_t)c ? v : c;
        TEST_ASSERT_EQUAL_MESSAGE((int)o.category, (int)worst, o.icao);
    }
}

static Metar::WindLevel windLvl(int kt, int gust)
{
    char json[96];
    snprintf(json, sizeof json, "{\"icaoId\":\"X\",\"wdir\":270,\"wspd\":%d,\"wgst\":%d}", kt, gust);
    return Metar::windLevel(obs(json));
}

void test_wind_levels()
{
    TEST_ASSERT_EQUAL(Metar::WindLevel::Low,     windLvl(0, 0));
    TEST_ASSERT_EQUAL(Metar::WindLevel::Low,     windLvl(10, 0));
    TEST_ASSERT_EQUAL(Metar::WindLevel::Caution, windLvl(11, 0));
    TEST_ASSERT_EQUAL(Metar::WindLevel::Caution, windLvl(17, 0));
    TEST_ASSERT_EQUAL(Metar::WindLevel::High,    windLvl(18, 0));
    TEST_ASSERT_EQUAL(Metar::WindLevel::High,    windLvl(24, 0));
    TEST_ASSERT_EQUAL(Metar::WindLevel::Severe,  windLvl(25, 0));
}

void test_a_gust_counts_at_full_strength()
{
    TEST_ASSERT_EQUAL(Metar::WindLevel::Severe, windLvl(12, 31));    // 12 G31 is a severe wind, not a caution one
    TEST_ASSERT_EQUAL(Metar::WindLevel::Low,    windLvl(8, 0));
}

void test_unreported_wind_has_no_level()
{
    TEST_ASSERT_EQUAL(Metar::WindLevel::None, Metar::windLevel(obs("{\"icaoId\":\"X\"}")));
}

// ── choosing the station ────────────────────────────────────────────────────
void test_nearest_station_wins()
{
    char json[2048];
    snprintf(json, sizeof json, "[%s,%s,%s]", kEGLL, kEGNM, kEGPH);
    JsonDocument d = parse(json);
    Metar::Observation o;
    // A wall near Leeds: EGNM is ~25 km away, Heathrow ~270 km.
    TEST_ASSERT_TRUE(Metar::pickNearest(d.as<JsonArrayConst>(), 53.7, -1.5, o));
    TEST_ASSERT_EQUAL_STRING("EGNM", o.icao);
    TEST_ASSERT_TRUE(o.distanceKm > 15 && o.distanceKm < 35);
}

void test_silent_station_does_not_beat_a_reporting_one()
{
    // A station that reports nothing but a time, sitting right on the wall, must not
    // blank the screen when a working one is a bit further off.
    const char *silent =
        "{\"icaoId\":\"EGXX\",\"obsTime\":1797332400,\"lat\":53.70,\"lon\":-1.50,\"name\":\"Silent, EN, GB\"}";
    char json[2048];
    snprintf(json, sizeof json, "[%s,%s]", silent, kEGNM);
    JsonDocument d = parse(json);
    Metar::Observation o;
    TEST_ASSERT_TRUE(Metar::pickNearest(d.as<JsonArrayConst>(), 53.70, -1.50, o));
    TEST_ASSERT_EQUAL_STRING("EGNM", o.icao);
}

void test_silent_station_is_used_when_it_is_all_there_is()
{
    const char *silent =
        "{\"icaoId\":\"EGXX\",\"obsTime\":1797332400,\"lat\":53.70,\"lon\":-1.50}";
    char json[256];
    snprintf(json, sizeof json, "[%s]", silent);
    JsonDocument d = parse(json);
    Metar::Observation o;
    TEST_ASSERT_TRUE(Metar::pickNearest(d.as<JsonArrayConst>(), 53.70, -1.50, o));
    TEST_ASSERT_EQUAL_STRING("EGXX", o.icao);
}

void test_station_without_coordinates_is_skipped()
{
    char json[2048];
    snprintf(json, sizeof json, "[%s]", kNCPL);                   // has readings, but no lat/lon
    JsonDocument d = parse(json);
    Metar::Observation o;
    TEST_ASSERT_FALSE(Metar::pickNearest(d.as<JsonArrayConst>(), 0, 0, o));
}

void test_empty_array_finds_nothing()
{
    JsonDocument d = parse("[]");
    Metar::Observation o;
    TEST_ASSERT_FALSE(Metar::pickNearest(d.as<JsonArrayConst>(), 53.7, -1.5, o));
}

// ── the field filter ────────────────────────────────────────────────────────
void test_filter_keeps_what_is_read_and_drops_the_rest()
{
    JsonDocument f;
    Metar::filter(f);
    JsonDocument d;
    const char *body =
        "[{\"icaoId\":\"EGNM\",\"rawOb\":\"METAR EGNM ...\",\"receiptTime\":\"x\",\"qcField\":0,"
        "\"temp\":11,\"wdir\":150,\"wspd\":4,\"clouds\":[{\"cover\":\"BKN\",\"base\":200}]}]";
    TEST_ASSERT_FALSE(deserializeJson(d, body, DeserializationOption::Filter(f)));
    JsonObjectConst row = d[0];
    TEST_ASSERT_TRUE(row["icaoId"].is<const char *>());
    TEST_ASSERT_TRUE(row["rawOb"].isNull());
    TEST_ASSERT_TRUE(row["receiptTime"].isNull());
    TEST_ASSERT_TRUE(row["qcField"].isNull());
    TEST_ASSERT_EQUAL(1, (int)row["clouds"].size());
    TEST_ASSERT_EQUAL(200, (int)row["clouds"][0]["base"].as<int>());
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_fog_station_reads_in_full);
    RUN_TEST(test_vertical_visibility_with_no_height_is_an_obscured_sky_not_a_clear_one);
    RUN_TEST(test_vertical_visibility_layer_with_a_height_is_the_ceiling);
    RUN_TEST(test_six_plus_is_a_floor_not_six_miles);
    RUN_TEST(test_visibility_formats);
    RUN_TEST(test_missing_visibility_is_not_fog);
    RUN_TEST(test_wind_formats);
    RUN_TEST(test_no_wind_report_prints_nothing);
    RUN_TEST(test_ceiling_is_lowest_broken_or_overcast_not_lowest_cloud);
    RUN_TEST(test_few_and_scattered_are_no_ceiling);
    RUN_TEST(test_us_overcast_reads_lowest_ceiling);
    RUN_TEST(test_cavok_and_clear_are_clear_not_unknown);
    RUN_TEST(test_silent_about_cloud_prints_nothing);
    RUN_TEST(test_layer_with_null_base_is_kept_without_a_height);
    RUN_TEST(test_temperature_and_pressure);
    RUN_TEST(test_zero_degrees_is_a_reading_and_absent_is_not);
    RUN_TEST(test_implausible_pressure_is_dropped);
    RUN_TEST(test_row_without_identifier_is_rejected);
    RUN_TEST(test_categories);
    RUN_TEST(test_visibility_category_boundaries_follow_the_flight_categories);
    RUN_TEST(test_visibility_floor_reads_as_good);
    RUN_TEST(test_missing_visibility_has_no_category);
    RUN_TEST(test_ceiling_category_boundaries_follow_the_flight_categories);
    RUN_TEST(test_no_ceiling_is_good_and_a_hidden_sky_is_not);
    RUN_TEST(test_header_category_is_the_worse_of_the_two_rows);
    RUN_TEST(test_wind_levels);
    RUN_TEST(test_a_gust_counts_at_full_strength);
    RUN_TEST(test_unreported_wind_has_no_level);
    RUN_TEST(test_nearest_station_wins);
    RUN_TEST(test_silent_station_does_not_beat_a_reporting_one);
    RUN_TEST(test_silent_station_is_used_when_it_is_all_there_is);
    RUN_TEST(test_station_without_coordinates_is_skipped);
    RUN_TEST(test_empty_array_finds_nothing);
    RUN_TEST(test_filter_keeps_what_is_read_and_drops_the_rest);
    return UNITY_END();
}
