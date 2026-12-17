/*
Host tests for the proving window (utils/ProvingWindow.h).  Run with:  pio test -e native
*/
#include <unity.h>
#include "utils/ProvingWindow.h"

void setUp() {}
void tearDown() {}

void test_a_proven_or_cable_flashed_image_never_expires()
{
    // unproven=false covers both an image already marked valid and a build
    // flashed over a cable, which owes the bootloader nothing.
    TEST_ASSERT_FALSE(unprovenImageExpired(false, false, 0));
    TEST_ASSERT_FALSE(unprovenImageExpired(false, true, 24UL * 3600UL * 1000UL));
}

void test_offline_deadline_is_three_minutes()
{
    TEST_ASSERT_FALSE(unprovenImageExpired(true, false, kProveOfflineMs - 1));
    TEST_ASSERT_TRUE(unprovenImageExpired(true, false, kProveOfflineMs));
}

void test_online_deadline_is_fifteen_minutes()
{
    TEST_ASSERT_FALSE(unprovenImageExpired(true, true, kProveOnlineMs - 1));
    TEST_ASSERT_TRUE(unprovenImageExpired(true, true, kProveOnlineMs));
}

void test_joining_late_earns_the_longer_window()
{
    // Past the offline limit but now online: still within the online window.
    const uint32_t t = kProveOfflineMs + 1000;
    TEST_ASSERT_TRUE(unprovenImageExpired(true, false, t));
    TEST_ASSERT_FALSE(unprovenImageExpired(true, true, t));
}

void test_the_online_window_is_longer_than_the_offline_one()
{
    TEST_ASSERT_TRUE(kProveOnlineMs > kProveOfflineMs);
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_proven_or_cable_flashed_image_never_expires);
    RUN_TEST(test_offline_deadline_is_three_minutes);
    RUN_TEST(test_online_deadline_is_fifteen_minutes);
    RUN_TEST(test_joining_late_earns_the_longer_window);
    RUN_TEST(test_the_online_window_is_longer_than_the_offline_one);
    return UNITY_END();
}
