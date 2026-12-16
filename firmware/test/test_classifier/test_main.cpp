/*
Host tests for AircraftClassifier: which traffic is airline, military or GA.

Run with:  pio test -e native
*/
#include <unity.h>
#include <stdio.h>
#include "core/AircraftClassifier.cpp"   // no Arduino dependency, so compile it in directly

void setUp() {}
void tearDown() {}

void test_university_air_squadron_callsigns_are_military()
{
    // Civil-registered Grob G115s on civil (400xxx) addresses, with no database flag:
    // their callsigns are shaped like airline ones, so only the callsign table catches them.
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("400eca", "UAM05", 0));   // G-BYUF
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("400eac", "UAM29", 0));   // G-BYXO
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("400ea8", "UAA276", 0));
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("400ea8", "UAD12", -1));
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("400ea8", "UAH03", -1));
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("400ea8", "UAJ41", -1));
}

void test_every_uk_mod_designator_is_military()
{
    // Each prefix with a flight number, on a civil address and with no database flag.
    const char *const prefixes[] = {
        "UAA","UAD","UAH","UAI","UAJ","UAM","UAO","UAQ","UAS","UAU","UAV","UAW","UAX","UAY",
        "AAC","NVY","RFR","RRF","KRF","TKF","SAK","DEV","SHF","ISF","VGL","VLL","AKG","NOH",
        "WYT","RRS","NWO","STN","BKH","CBY","CFN","CWL","KIN","LEE","LOP","LOS","MRH","SYO",
        "SYS","TOF","VYT","WAD","WIT","KNY","LCS","PDK","RIN","SMZ","THL","UPV",
    };
    for (const char *p : prefixes)
    {
        char cs[16];
        snprintf(cs, sizeof cs, "%s12", p);
        TEST_ASSERT_EQUAL_MESSAGE(FLIGHT_CATEGORY_MILITARY, classifyAircraft("400ea8", cs, 0), cs);
    }
}

void test_designators_shared_with_other_operators_are_not_matched()
{
    // GLS, KRT and SMX are also held by foreign airlines (see AircraftClassifier.cpp), and
    // BDN, BWY, WTN, MET are contractor or civil.  None may turn civil traffic military.
    const char *const left_out[] = { "GLS", "KRT", "SMX", "BDN", "BWY", "WTN", "MET", "TEE" };
    for (const char *p : left_out)
    {
        char cs[16];
        snprintf(cs, sizeof cs, "%s12", p);
        TEST_ASSERT_EQUAL_MESSAGE(FLIGHT_CATEGORY_AIRLINE, classifyAircraft("400ea8", cs, 0), cs);
    }
}

void test_the_database_flag_alone_is_enough()
{
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("400ea8", "XYZ12", 1));
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("400ea8", "", 1));
    // Bit 1 ("interesting") is not military.
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_AIRLINE, classifyAircraft("400ea8", "XYZ12", 2));
}

void test_real_airlines_that_share_the_ua_prefix_stay_airline()
{
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_AIRLINE, classifyAircraft("a1b2c3", "UAL123", 0));   // United
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_AIRLINE, classifyAircraft("896001", "UAE5", 0));     // Emirates
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_AIRLINE, classifyAircraft("1234ab", "UAB77", 0));    // United Arabian
}

void test_prefix_needs_a_digit_after_it()
{
    // A word that merely starts with a military designator is not matched.
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_GA, classifyAircraft("400ea8", "UAMX", 0));
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_GA, classifyAircraft("400ea8", "UAM", 0));
}

void test_existing_military_signals_still_work()
{
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("43c8cb", "VYT99", 0));   // RAF address block
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("ae07dc", "XYZ1", 0));    // US military block
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_MILITARY, classifyAircraft("123456", "RCH804", 0));
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_AIRLINE,  classifyAircraft("400000", "BAW117", 0));
    TEST_ASSERT_EQUAL(FLIGHT_CATEGORY_GA,       classifyAircraft("400000", "GBIZG", 0));
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_university_air_squadron_callsigns_are_military);
    RUN_TEST(test_every_uk_mod_designator_is_military);
    RUN_TEST(test_designators_shared_with_other_operators_are_not_matched);
    RUN_TEST(test_the_database_flag_alone_is_enough);
    RUN_TEST(test_real_airlines_that_share_the_ua_prefix_stay_airline);
    RUN_TEST(test_prefix_needs_a_digit_after_it);
    RUN_TEST(test_existing_military_signals_still_work);
    return UNITY_END();
}
