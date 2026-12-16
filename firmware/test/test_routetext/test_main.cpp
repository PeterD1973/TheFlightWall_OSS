/*
Host tests for core/RouteText.h: the route line's text, and when an airline flight
with no complete route may still be shown.

Run with:  pio test -e native
*/
#include <unity.h>
#include "core/RouteText.h"

void setUp() {}
void tearDown() {}

void test_a_complete_route_is_origin_dash_destination()
{
    TEST_ASSERT_EQUAL_STRING("LHR-JFK", formatRoute("LHR", "JFK").c_str());
    TEST_ASSERT_EQUAL_STRING("EGLL-KJFK", formatRoute("EGLL", "KJFK").c_str());
}

void test_half_a_route_marks_the_missing_end_with_a_question_mark()
{
    TEST_ASSERT_EQUAL_STRING("LHR-?", formatRoute("LHR", "").c_str());
    TEST_ASSERT_EQUAL_STRING("?-LHR", formatRoute("", "LHR").c_str());
}

void test_no_route_is_empty_so_the_caller_can_say_so()
{
    TEST_ASSERT_TRUE(formatRoute("", "").empty());
}

void test_airline_with_a_complete_route_is_always_shown()
{
    TEST_ASSERT_TRUE(airlineRouteDisplayable(true, true,  false));
    TEST_ASSERT_TRUE(airlineRouteDisplayable(true, false, false));
    TEST_ASSERT_TRUE(airlineRouteDisplayable(true, true,  true));
}

void test_airline_with_no_route_follows_show_ga_once_the_lookup_finished()
{
    TEST_ASSERT_TRUE (airlineRouteDisplayable(false, true, true));
    TEST_ASSERT_FALSE(airlineRouteDisplayable(false, true, false));
}

void test_airline_whose_lookup_has_not_finished_stays_hidden()
{
    // Failed in transit, or never attempted: it may have a route a retry away.
    TEST_ASSERT_FALSE(airlineRouteDisplayable(false, false, true));
    TEST_ASSERT_FALSE(airlineRouteDisplayable(false, false, false));
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_complete_route_is_origin_dash_destination);
    RUN_TEST(test_half_a_route_marks_the_missing_end_with_a_question_mark);
    RUN_TEST(test_no_route_is_empty_so_the_caller_can_say_so);
    RUN_TEST(test_airline_with_a_complete_route_is_always_shown);
    RUN_TEST(test_airline_with_no_route_follows_show_ga_once_the_lookup_finished);
    RUN_TEST(test_airline_whose_lookup_has_not_finished_stays_hidden);
    return UNITY_END();
}
