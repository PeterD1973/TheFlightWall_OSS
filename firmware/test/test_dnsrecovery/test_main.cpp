/*
Host tests for utils/DnsRecovery.h: when a failed DNS lookup suppresses the next one,
and how repeated failures escalate (other servers, then a WiFi reconnect).

Run with:  pio test -e native
*/
#include <unity.h>
#include "utils/DnsRecovery.h"

typedef DnsRecovery::Action Action;
typedef DnsRecovery::Probe  Probe;

void setUp() {}
void tearDown() {}

void test_a_fresh_instance_never_skips()
{
    DnsRecovery r;
    TEST_ASSERT_FALSE(r.shouldSkip(0));
    TEST_ASSERT_FALSE(r.shouldSkip(1000000));
    TEST_ASSERT_FALSE(r.lastFailed());
}

void test_after_a_failure_lookups_are_skipped_for_the_backoff_then_allowed()
{
    DnsRecovery r;                       // backoff 15 s
    r.onFailure(100000);
    TEST_ASSERT_TRUE (r.lastFailed());
    TEST_ASSERT_TRUE (r.shouldSkip(100000));
    TEST_ASSERT_TRUE (r.shouldSkip(114999));
    TEST_ASSERT_FALSE(r.shouldSkip(115000));
    TEST_ASSERT_TRUE (r.lastFailed());   // still failing until something succeeds
}

void test_a_success_clears_the_failure_and_the_skip()
{
    DnsRecovery r;
    r.onFailure(1000);
    r.onSuccess();
    TEST_ASSERT_FALSE(r.lastFailed());
    TEST_ASSERT_FALSE(r.shouldSkip(1001));
    TEST_ASSERT_EQUAL_UINT8(0, r.consecutiveFailures());
}

void test_the_first_failure_does_nothing_the_second_tries_other_servers()
{
    DnsRecovery r;                       // fallbackAfter 2
    TEST_ASSERT_EQUAL(Action::None,               r.onFailure(0));
    TEST_ASSERT_EQUAL(Action::SetFallbackServers, r.onFailure(30000));
}

void test_other_servers_are_tried_once_per_episode()
{
    DnsRecovery r;
    r.onFailure(0);
    TEST_ASSERT_EQUAL(Action::SetFallbackServers, r.onFailure(30000));
    TEST_ASSERT_EQUAL(Action::None,               r.onFailure(60000));   // 3rd: already applied
}

void test_the_fourth_failure_reconnects_wifi_and_restarts_the_ladder()
{
    DnsRecovery r;
    r.onFailure(0);
    r.onFailure(30000);
    r.onFailure(60000);
    TEST_ASSERT_EQUAL(Action::ReconnectWifi, r.onFailure(90000));
    TEST_ASSERT_EQUAL_UINT8(0, r.consecutiveFailures());
    // a new association gets its own chance at the fallback servers
    r.onFailure(100000);
    TEST_ASSERT_EQUAL(Action::SetFallbackServers, r.onFailure(130000));
}

void test_reconnects_are_rate_limited()
{
    DnsRecovery::Config cfg;
    cfg.minReconnectGapMs = 120000;
    DnsRecovery r(cfg);
    for (int i = 0; i < 3; ++i) r.onFailure(i * 10000);
    TEST_ASSERT_EQUAL(Action::ReconnectWifi, r.onFailure(30000));        // 4th

    // The next four failures arrive inside the gap: no second reconnect.
    r.onFailure(40000);
    r.onFailure(50000);
    r.onFailure(60000);
    TEST_ASSERT_EQUAL(Action::None, r.onFailure(70000));
    // Past the gap the ladder is allowed to reconnect again.
    TEST_ASSERT_EQUAL(Action::ReconnectWifi, r.onFailure(30000 + 120000));
}

void test_a_success_midway_restarts_the_ladder()
{
    DnsRecovery r;
    r.onFailure(0);
    r.onSuccess();
    TEST_ASSERT_EQUAL(Action::None,               r.onFailure(10000));   // counts as the first again
    TEST_ASSERT_EQUAL(Action::SetFallbackServers, r.onFailure(40000));
}

void test_skip_window_survives_a_millis_wrap()
{
    DnsRecovery r;
    const uint32_t nearWrap = 0xFFFFFFFFu - 5000u;
    r.onFailure(nearWrap);
    TEST_ASSERT_TRUE (r.shouldSkip(nearWrap + 10000u));   // wrapped to a small number
    TEST_ASSERT_FALSE(r.shouldSkip(nearWrap + 16000u));
}

void test_a_dead_gateway_reconnects_at_the_first_failure()
{
    DnsRecovery r;
    TEST_ASSERT_EQUAL(Action::ReconnectWifi, r.onFailure(0, Probe::GatewayDead));
    TEST_ASSERT_EQUAL_UINT8(0, r.consecutiveFailures());
}

void test_a_dead_gateway_skips_the_other_servers_rung()
{
    DnsRecovery r;
    r.onFailure(0, Probe::GatewayDead);                 // reconnects
    // Still dead soon after: no second reconnect inside the gap, and certainly no
    // pointless switch of DNS servers.
    TEST_ASSERT_EQUAL(Action::None, r.onFailure(30000, Probe::GatewayDead));
    TEST_ASSERT_EQUAL(Action::None, r.onFailure(60000, Probe::GatewayDead));
}

void test_a_dead_gateway_reconnects_again_once_the_gap_has_passed()
{
    DnsRecovery r;
    r.onFailure(0, Probe::GatewayDead);
    TEST_ASSERT_EQUAL(Action::None,          r.onFailure(60000,  Probe::GatewayDead));
    TEST_ASSERT_EQUAL(Action::ReconnectWifi, r.onFailure(120000, Probe::GatewayDead));
}

void test_a_dead_upstream_leaves_everything_alone_however_long_it_lasts()
{
    DnsRecovery r;
    for (int i = 0; i < 10; ++i)
        TEST_ASSERT_EQUAL(Action::None, r.onFailure(i * 30000u, Probe::InternetDown));
    TEST_ASSERT_EQUAL_UINT8(10, r.consecutiveFailures());
    TEST_ASSERT_TRUE(r.lastFailed());
}

void test_a_working_network_with_a_failed_lookup_climbs_the_ladder()
{
    DnsRecovery r;
    TEST_ASSERT_EQUAL(Action::None,               r.onFailure(0,     Probe::InternetUp));
    TEST_ASSERT_EQUAL(Action::SetFallbackServers, r.onFailure(30000, Probe::InternetUp));
}

void test_a_link_problem_found_by_a_failed_connect_reconnects_without_suppressing_lookups()
{
    DnsRecovery r;
    TEST_ASSERT_EQUAL(Action::ReconnectWifi, r.onLinkProblem(1000, Probe::GatewayDead));
    TEST_ASSERT_FALSE(r.lastFailed());            // lookups were not what failed
    TEST_ASSERT_FALSE(r.shouldSkip(1001));
}

void test_a_link_problem_that_is_only_upstream_does_nothing()
{
    DnsRecovery r;
    TEST_ASSERT_EQUAL(Action::None, r.onLinkProblem(0, Probe::InternetDown));
    TEST_ASSERT_EQUAL(Action::None, r.onLinkProblem(0, Probe::InternetUp));
}

void test_a_probe_is_fresh_only_for_its_window_and_a_reconnect_discards_it()
{
    DnsRecovery r;
    TEST_ASSERT_FALSE(r.probeFresh(0, 10000));
    r.recordProbe(5000, Probe::InternetDown);
    TEST_ASSERT_TRUE (r.probeFresh(14999, 10000));
    TEST_ASSERT_FALSE(r.probeFresh(15000, 10000));
    TEST_ASSERT_TRUE (r.networkDown(6000, 10000));

    r.recordProbe(20000, Probe::InternetUp);
    TEST_ASSERT_FALSE(r.networkDown(20001, 10000));   // a healthy probe is not "down"

    r.recordProbe(30000, Probe::GatewayDead);
    TEST_ASSERT_TRUE(r.networkDown(30001, 10000));
    r.onLinkProblem(30001, Probe::GatewayDead);       // reconnects
    TEST_ASSERT_FALSE(r.probeFresh(30002, 10000));    // the old association's verdict is gone
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_fresh_instance_never_skips);
    RUN_TEST(test_after_a_failure_lookups_are_skipped_for_the_backoff_then_allowed);
    RUN_TEST(test_a_success_clears_the_failure_and_the_skip);
    RUN_TEST(test_the_first_failure_does_nothing_the_second_tries_other_servers);
    RUN_TEST(test_other_servers_are_tried_once_per_episode);
    RUN_TEST(test_the_fourth_failure_reconnects_wifi_and_restarts_the_ladder);
    RUN_TEST(test_reconnects_are_rate_limited);
    RUN_TEST(test_a_success_midway_restarts_the_ladder);
    RUN_TEST(test_skip_window_survives_a_millis_wrap);
    RUN_TEST(test_a_dead_gateway_reconnects_at_the_first_failure);
    RUN_TEST(test_a_dead_gateway_skips_the_other_servers_rung);
    RUN_TEST(test_a_dead_gateway_reconnects_again_once_the_gap_has_passed);
    RUN_TEST(test_a_dead_upstream_leaves_everything_alone_however_long_it_lasts);
    RUN_TEST(test_a_working_network_with_a_failed_lookup_climbs_the_ladder);
    RUN_TEST(test_a_link_problem_found_by_a_failed_connect_reconnects_without_suppressing_lookups);
    RUN_TEST(test_a_link_problem_that_is_only_upstream_does_nothing);
    RUN_TEST(test_a_probe_is_fresh_only_for_its_window_and_a_reconnect_discards_it);
    return UNITY_END();
}
