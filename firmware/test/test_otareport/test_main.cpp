/*
Host tests for the status report (utils/OtaReport.h).  Run with:  pio test -e native
The body format is checked against what server/src/Report.php accepts (see tools/ and
docs/OTA-PLAN.md phase 5 for the cross-check run against the PHP code itself).
*/
#include <string>
#include <unity.h>
#include <ArduinoJson.h>
#include "utils/OtaReport.h"

using namespace OtaReport;

void setUp() {}
void tearDown() {}

static const char *kId = "0123456789abcdef0123456789abcdef";

static Input sample()
{
    Input in;
    in.id = kId;
    in.event = "poll";
    in.build = 118;
    in.version = "abc1234";
    in.target = "esp32dev";
    in.partition = "app0";
    in.imageState = "valid";
    in.resetReason = "poweron";
    in.uptimeS = 3600;
    in.heapFree = 150000;
    in.heapMin = 90000;
    in.stackLeft = 4000;
    in.haveRssi = true;
    in.rssi = -61;
    in.haveFs = true;
    in.fsFree = 61440;
    in.otaSeq = 7;
    return in;
}

// ── small rules ──────────────────────────────────────────────────────────────
void test_events_are_exactly_the_servers_seven()
{
    for (const char *e : {"poll", "boot", "update_started", "installed", "asset_installed", "failed", "rolled_back"})
        TEST_ASSERT_TRUE(validEvent(e));
    for (const char *e : {"", "Poll", "update", "installed ", "reboot"})
        TEST_ASSERT_FALSE(validEvent(e));
    TEST_ASSERT_FALSE(validEvent(nullptr));
}

void test_only_installed_and_rolled_back_must_survive_a_reboot()
{
    TEST_ASSERT_TRUE(isLifecycle("installed"));
    TEST_ASSERT_TRUE(isLifecycle("rolled_back"));
    TEST_ASSERT_FALSE(isLifecycle("poll"));
    TEST_ASSERT_FALSE(isLifecycle("failed"));
    TEST_ASSERT_FALSE(isLifecycle(nullptr));
}

void test_key_rules()
{
    TEST_ASSERT_TRUE(validKey("0123456789abcdef0123456789abcdef0123456789abcdef"));   // what setup.php makes
    TEST_ASSERT_TRUE(validKey("12345678"));
    TEST_ASSERT_FALSE(validKey("1234567"));
    TEST_ASSERT_FALSE(validKey("has space inside"));
    TEST_ASSERT_FALSE(validKey("tab\there123"));
    TEST_ASSERT_FALSE(validKey("caf\xC3\xA9" "12345"));
    TEST_ASSERT_FALSE(validKey(""));
    TEST_ASSERT_FALSE(validKey(nullptr));
    std::string longKey(65, 'a');
    TEST_ASSERT_FALSE(validKey(longKey.c_str()));
    TEST_ASSERT_TRUE(validKey(std::string(64, 'a').c_str()));
}

void test_device_id_is_32_lowercase_hex_and_accepted()
{
    const uint32_t r[4] = {0x0123abcdu, 0xdeadbeefu, 0x00000000u, 0xffffffffu};
    char id[33];
    deviceIdFromRandom(r, id);
    TEST_ASSERT_EQUAL_STRING("0123abcddeadbeef00000000ffffffff", id);
    TEST_ASSERT_TRUE(validDeviceId(id));
}

void test_device_id_rules_match_the_server()
{
    TEST_ASSERT_TRUE(validDeviceId("0123456789abcdef"));          // 16: the shortest the server takes
    TEST_ASSERT_FALSE(validDeviceId("0123456789abcde"));
    TEST_ASSERT_FALSE(validDeviceId("0123456789abcdef0123456789abcdef0"));   // 33
    TEST_ASSERT_FALSE(validDeviceId("0123456789ABCDEF"));         // upper case refused by the server
    TEST_ASSERT_FALSE(validDeviceId("0123456789abcdeg"));
}

void test_hex_of_a_signature()
{
    const uint8_t b[4] = {0x00, 0x0f, 0xa5, 0xff};
    char out[9];
    hexOf(b, 4, out);
    TEST_ASSERT_EQUAL_STRING("000fa5ff", out);
}

void test_clean_text_is_printable_ascii_cut_and_trimmed()
{
    char out[16];
    cleanText(out, sizeof out, "a\nb\tc\xC3\xA9 ");
    TEST_ASSERT_EQUAL_STRING("a b c", out);          // each odd byte a space, trailing spaces trimmed
    cleanText(out, sizeof out, "0123456789abcdefghij");
    TEST_ASSERT_EQUAL_STRING("0123456789abcde", out);
    cleanText(out, sizeof out, nullptr);
    TEST_ASSERT_EQUAL_STRING("", out);
}

// ── the body ─────────────────────────────────────────────────────────────────
void test_body_carries_the_fields_the_server_reads()
{
    char buf[1024];
    const size_t n = build(sample(), buf, sizeof buf);
    TEST_ASSERT_TRUE(n > 0 && n == strlen(buf));
    JsonDocument d;
    TEST_ASSERT_TRUE(deserializeJson(d, buf) == DeserializationError::Ok);
    TEST_ASSERT_EQUAL_STRING(kId, d["id"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("poll", d["event"].as<const char *>());
    TEST_ASSERT_EQUAL_UINT32(118, d["fw"]["build"].as<uint32_t>());
    TEST_ASSERT_EQUAL_STRING("abc1234", d["fw"]["version"].as<const char *>());
    TEST_ASSERT_TRUE(d["fw"]["dirty"].is<bool>());
    TEST_ASSERT_EQUAL_STRING("esp32dev", d["fw"]["target"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("app0", d["image"]["partition"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("valid", d["image"]["state"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("poweron", d["boot"]["reset_reason"].as<const char *>());
    TEST_ASSERT_EQUAL_UINT32(3600, d["boot"]["uptime_s"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(150000, d["heap"]["free"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(90000, d["heap"]["min_free"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(4000, d["heap"]["loop_stack_left"].as<uint32_t>());
    TEST_ASSERT_EQUAL_INT(-61, d["wifi"]["rssi"].as<int>());
    TEST_ASSERT_EQUAL_UINT32(61440, d["fs"]["free"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(7, d["ota"]["seq"].as<uint32_t>());
}

void test_every_number_is_an_integer_because_the_server_rejects_floats()
{
    char buf[1024];
    build(sample(), buf, sizeof buf);
    TEST_ASSERT_NULL(strchr(buf, '.'));      // no "123.0", and no version text with a dot in the sample
}

void test_optional_parts_are_left_out_when_unknown()
{
    Input in = sample();
    in.haveRssi = false;
    in.haveFs = false;
    in.stackLeft = 0;
    char buf[1024];
    TEST_ASSERT_TRUE(build(in, buf, sizeof buf) > 0);
    JsonDocument d;
    deserializeJson(d, buf);
    TEST_ASSERT_TRUE(d["wifi"].isNull());
    TEST_ASSERT_TRUE(d["fs"].isNull());
    TEST_ASSERT_TRUE(d["heap"]["loop_stack_left"].isNull());
    TEST_ASSERT_TRUE(d["assets"].isNull());
    TEST_ASSERT_TRUE(d["logos"].isNull());
    TEST_ASSERT_TRUE(d["detail"].isNull());
}

void test_assets_logos_detail_and_ota_result_go_in()
{
    const Asset as[] = {{"aircraft.bin", 3}, {"owners.bin", 0}};
    Input in = sample();
    in.event = "failed";
    in.detail = "SHA-256 does not match";
    in.assets = as;
    in.assetCount = 2;
    in.haveLogos = true;
    in.logosVer = 2;
    in.otaResult = "failed";
    in.otaError = "short download";
    char buf[1024];
    TEST_ASSERT_TRUE(build(in, buf, sizeof buf) > 0);
    JsonDocument d;
    deserializeJson(d, buf);
    TEST_ASSERT_EQUAL_UINT32(3, d["assets"]["aircraft.bin"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(0, d["assets"]["owners.bin"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(2, d["logos"].as<uint32_t>());
    TEST_ASSERT_EQUAL_STRING("SHA-256 does not match", d["detail"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("failed", d["ota"]["result"].as<const char *>());
    TEST_ASSERT_EQUAL_STRING("short download", d["ota"]["error"].as<const char *>());
}

void test_a_bad_id_or_event_builds_nothing()
{
    char buf[1024];
    Input in = sample();
    in.id = "NOTHEX";
    TEST_ASSERT_EQUAL(0, build(in, buf, sizeof buf));
    in = sample();
    in.event = "reboot";
    TEST_ASSERT_EQUAL(0, build(in, buf, sizeof buf));
}

void test_assets_are_dropped_before_the_body_is_refused()
{
    const Asset as[] = {{"aircraft.bin", 3}, {"airlines.bin", 3}, {"airports.bin", 3}, {"iata.bin", 3}, {"owners.bin", 3}};
    Input in = sample();
    in.assets = as;
    in.assetCount = 5;
    char big[1024];
    const size_t full = build(in, big, sizeof big);
    in.assetCount = 0;
    const size_t bare = build(in, big, sizeof big);
    TEST_ASSERT_TRUE(bare > 0 && full > bare);
    in.assets = as;
    in.assetCount = 5;
    char tight[1024];
    const size_t n = build(in, tight, bare + 5);    // room for the bare body only
    TEST_ASSERT_EQUAL(bare, n);
    JsonDocument d;
    deserializeJson(d, tight);
    TEST_ASSERT_TRUE(d["assets"].isNull());
    TEST_ASSERT_EQUAL(0, build(in, tight, 20));      // nothing fits
}

void test_a_typical_body_is_well_under_the_servers_cap()
{
    const Asset as[] = {{"aircraft.bin", 3}, {"airlines.bin", 3}, {"airports.bin", 3}, {"iata.bin", 3}, {"owners.bin", 3}};
    Input in = sample();
    in.assets = as;
    in.assetCount = 5;
    in.haveLogos = true;
    in.detail = "build 1203 installed; some detail text that is fairly long, up to 100 characters or so, to be safe!!";
    char buf[2048];
    const size_t n = build(in, buf, sizeof buf);
    TEST_ASSERT_TRUE(n > 0 && n < 900);
}

void test_the_body_has_nothing_private_in_it()
{
    char buf[1024];
    build(sample(), buf, sizeof buf);
    for (const char *w : {"ssid", "password", "key", "url", "http", "lat", "lon", "ip"})
        TEST_ASSERT_NULL_MESSAGE(strstr(buf, w), w);
}

// ── the queue ────────────────────────────────────────────────────────────────
static const uint32_t S = 1000;

void test_an_empty_box_is_never_due()
{
    Outbox o;
    TEST_ASSERT_FALSE(o.due(0));
    TEST_ASSERT_NULL(o.front());
}

void test_events_leave_in_order_with_a_gap_between()
{
    Outbox o;
    o.push("boot", "poweron");
    o.push("installed", "build 5");
    TEST_ASSERT_EQUAL(2, o.size());
    TEST_ASSERT_TRUE(o.due(100));
    TEST_ASSERT_EQUAL_STRING("boot", o.front()->name);
    o.sent(100);
    TEST_ASSERT_EQUAL_STRING("installed", o.front()->name);
    TEST_ASSERT_FALSE(o.due(100 + Outbox::kGapMs - 1));
    TEST_ASSERT_TRUE(o.due(100 + Outbox::kGapMs));
}

void test_unknown_events_are_refused()
{
    Outbox o;
    TEST_ASSERT_FALSE(o.push("explode", ""));
    TEST_ASSERT_TRUE(o.empty());
}

void test_a_poll_is_only_queued_once_and_newer_wins()
{
    Outbox o;
    o.push("poll", "first");
    o.push("failed", "x");
    o.push("poll", "second");
    TEST_ASSERT_EQUAL(2, o.size());
    TEST_ASSERT_EQUAL_STRING("second", o.front()->detail);
}

void test_a_full_box_drops_the_oldest_poll_then_the_oldest_event()
{
    Outbox o;
    o.push("poll", "p");
    for (size_t i = 0; i < Outbox::kCap - 1; ++i)
        o.push("failed", "f");
    TEST_ASSERT_EQUAL(Outbox::kCap, o.size());
    o.push("installed", "i");                    // no room: the poll goes
    TEST_ASSERT_EQUAL(Outbox::kCap, o.size());
    TEST_ASSERT_EQUAL_STRING("failed", o.front()->name);
    for (size_t i = 0; i < Outbox::kCap; ++i)
        o.push("boot", "b");                     // no polls left: oldest events go
    TEST_ASSERT_EQUAL(Outbox::kCap, o.size());
    TEST_ASSERT_EQUAL_STRING("boot", o.front()->name);
}

void test_a_failed_send_waits_1_2_4_8_then_15_minutes()
{
    Outbox o;
    o.push("installed", "i");        // a lifecycle event is never dropped for retries
    uint32_t now = 0;
    const uint32_t expect[] = {60 * S, 120 * S, 240 * S, 480 * S, 900 * S, 900 * S, 900 * S};
    for (uint32_t w : expect)
    {
        o.failed(now, false);
        TEST_ASSERT_FALSE(o.due(now + w - 1));
        TEST_ASSERT_TRUE(o.due(now + w));
        now += w;
    }
    TEST_ASSERT_EQUAL(1, o.size());
}

void test_a_routine_event_is_dropped_after_six_failures()
{
    Outbox o;
    o.push("asset_installed", "a");
    o.push("installed", "i");
    uint32_t now = 0;
    for (int i = 0; i < Outbox::kMaxTries; ++i)
    {
        o.failed(now, false);
        now += 20UL * 60 * S;
    }
    TEST_ASSERT_EQUAL(1, o.size());
    TEST_ASSERT_EQUAL_STRING("installed", o.front()->name);
}

void test_a_permanent_refusal_drops_that_event_only()
{
    Outbox o;
    o.push("failed", "x");
    o.push("boot", "y");
    o.failed(0, true);
    TEST_ASSERT_EQUAL(1, o.size());
    TEST_ASSERT_EQUAL_STRING("boot", o.front()->name);
}

void test_a_send_resets_the_retry_count()
{
    Outbox o;
    o.push("installed", "i");
    o.failed(0, false);
    o.failed(0, false);
    TEST_ASSERT_EQUAL(2, o.tries());
    o.sent(0);
    o.push("installed", "j");
    o.failed(0, false);
    TEST_ASSERT_EQUAL(1, o.tries());
}

void test_deferring_costs_no_try()
{
    Outbox o;
    o.push("boot", "b");
    o.deferred(0, 30 * S);
    TEST_ASSERT_FALSE(o.due(30 * S - 1));
    TEST_ASSERT_TRUE(o.due(30 * S));
    TEST_ASSERT_EQUAL(0, o.tries());
}

void test_due_survives_the_clock_wrapping()
{
    Outbox o;
    o.push("boot", "b");
    const uint32_t near = 0xFFFFFFFFu - 2 * S;
    o.sent(near);                                   // pops it
    o.push("boot", "c");
    TEST_ASSERT_FALSE(o.due(near + 3 * S));         // 3 s later, past the wrap: still inside the 6 s gap
    TEST_ASSERT_TRUE(o.due(near + 6 * S));
}

void test_polls_can_be_dropped_before_an_install()
{
    Outbox o;
    o.push("poll", "p");
    o.push("failed", "f");
    o.dropPolls();
    TEST_ASSERT_EQUAL(1, o.size());
    TEST_ASSERT_EQUAL_STRING("failed", o.front()->name);
    o.dropPolls();
    TEST_ASSERT_EQUAL(1, o.size());
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_events_are_exactly_the_servers_seven);
    RUN_TEST(test_only_installed_and_rolled_back_must_survive_a_reboot);
    RUN_TEST(test_key_rules);
    RUN_TEST(test_device_id_is_32_lowercase_hex_and_accepted);
    RUN_TEST(test_device_id_rules_match_the_server);
    RUN_TEST(test_hex_of_a_signature);
    RUN_TEST(test_clean_text_is_printable_ascii_cut_and_trimmed);
    RUN_TEST(test_body_carries_the_fields_the_server_reads);
    RUN_TEST(test_every_number_is_an_integer_because_the_server_rejects_floats);
    RUN_TEST(test_optional_parts_are_left_out_when_unknown);
    RUN_TEST(test_assets_logos_detail_and_ota_result_go_in);
    RUN_TEST(test_a_bad_id_or_event_builds_nothing);
    RUN_TEST(test_assets_are_dropped_before_the_body_is_refused);
    RUN_TEST(test_a_typical_body_is_well_under_the_servers_cap);
    RUN_TEST(test_the_body_has_nothing_private_in_it);
    RUN_TEST(test_an_empty_box_is_never_due);
    RUN_TEST(test_events_leave_in_order_with_a_gap_between);
    RUN_TEST(test_unknown_events_are_refused);
    RUN_TEST(test_a_poll_is_only_queued_once_and_newer_wins);
    RUN_TEST(test_a_full_box_drops_the_oldest_poll_then_the_oldest_event);
    RUN_TEST(test_a_failed_send_waits_1_2_4_8_then_15_minutes);
    RUN_TEST(test_a_routine_event_is_dropped_after_six_failures);
    RUN_TEST(test_a_permanent_refusal_drops_that_event_only);
    RUN_TEST(test_a_send_resets_the_retry_count);
    RUN_TEST(test_deferring_costs_no_try);
    RUN_TEST(test_due_survives_the_clock_wrapping);
    RUN_TEST(test_polls_can_be_dropped_before_an_install);
    return UNITY_END();
}
