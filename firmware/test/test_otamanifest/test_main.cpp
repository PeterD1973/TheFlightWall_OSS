/*
Host tests for utils/OtaManifest.h.  Run with:  pio test -e native
*/
#include <unity.h>
#include <cstdio>
#include <string>
#include "utils/OtaManifest.h"

using namespace Ota;

void setUp() {}
void tearDown() {}

static const char *kSha = "f00a4401f5c970575bff7655b0a64ba85c682d4a107976b60b5f80347a097c67";
static const uint32_t kSlot = 0x170000;

// What tools/ota_publish.py writes (trimmed to the firmware entry plus one asset, which
// the device ignores): copied from a real release so the parser is tested on real output.
static const char *kRealManifest = R"({
  "format": 1,
  "seq": 2,
  "issued": "2026-12-17T16:00:02Z",
  "channel": "stable",
  "firmware": {
    "esp32dev": {
      "build": 101,
      "version": "fixture101",
      "min_prev_build": 0,
      "file": "fw/esp32dev-101.bin",
      "size": 601,
      "sha256": "f00a4401f5c970575bff7655b0a64ba85c682d4a107976b60b5f80347a097c67"
    }
  },
  "assets": { "aircraft.bin": { "ver": 1, "fmt": 2, "min_fw": 0, "file": "data/aircraft-1.bin", "size": 165,
    "sha256": "dde405654c9bb90926025b83482529b0b5901f29d309f31f600a723c242055cc" } }
})";

static Context ctx(uint32_t running = 100, uint32_t stored = 0, uint32_t bad = 0)
{
    return Context{"esp32dev", running, stored, kSlot, bad};
}

/** A manifest with the given values; `extra` is spliced into the esp32dev entry. */
static std::string manifest(int format, long seq, long build, long minPrev, const char *file,
                            long size, const char *sha, const char *target = "esp32dev")
{
    char b[900];
    snprintf(b, sizeof b,
             R"({"format":%d,"seq":%ld,"issued":"x","firmware":{"%s":{"build":%ld,"version":"v","min_prev_build":%ld,)"
             R"("file":"%s","size":%ld,"sha256":"%s"}}})",
             format, seq, target, build, minPrev, file, size, sha);
    return b;
}

static Result run(const std::string &m, const Context &c)
{
    return evaluate(m.c_str(), m.size(), c);
}

// ---- the real thing

void test_real_manifest_offers_the_update()
{
    const Result r = evaluate(kRealManifest, strlen(kRealManifest), ctx(100));
    TEST_ASSERT_EQUAL((int)Verdict::Update, (int)r.verdict);
    TEST_ASSERT_EQUAL_UINT32(2, r.seq);
    TEST_ASSERT_EQUAL_UINT32(101, r.fw.build);
    TEST_ASSERT_EQUAL_UINT32(601, r.fw.size);
    TEST_ASSERT_EQUAL_STRING("fw/esp32dev-101.bin", r.fw.file.c_str());
    TEST_ASSERT_EQUAL_STRING("fixture101", r.fw.version.c_str());
    TEST_ASSERT_EQUAL_HEX8(0xf0, r.fw.sha256[0]);
    TEST_ASSERT_EQUAL_HEX8(0x67, r.fw.sha256[31]);
}

// ---- build comparison

void test_same_build_is_up_to_date()
{
    TEST_ASSERT_EQUAL((int)Verdict::UpToDate, (int)run(manifest(1, 5, 100, 0, "fw/a.bin", 1000, kSha), ctx(100)).verdict);
}

void test_older_build_is_never_installed()
{
    TEST_ASSERT_EQUAL((int)Verdict::NotNewer, (int)run(manifest(1, 5, 99, 0, "fw/a.bin", 1000, kSha), ctx(100)).verdict);
}

void test_newer_build_is_offered()
{
    TEST_ASSERT_EQUAL((int)Verdict::Update, (int)run(manifest(1, 5, 101, 0, "fw/a.bin", 1000, kSha), ctx(100)).verdict);
}

// ---- anti-replay

void test_lower_seq_is_a_replay()
{
    TEST_ASSERT_EQUAL((int)Verdict::Replay, (int)run(manifest(1, 4, 101, 0, "fw/a.bin", 1000, kSha), ctx(100, 5)).verdict);
}

void test_equal_seq_is_the_same_release_and_allowed()
{
    TEST_ASSERT_EQUAL((int)Verdict::Update, (int)run(manifest(1, 5, 101, 0, "fw/a.bin", 1000, kSha), ctx(100, 5)).verdict);
}

void test_replay_is_reported_before_anything_else_is_examined()
{
    // an old manifest for an unknown board still says "replay", not "no target"
    TEST_ASSERT_EQUAL((int)Verdict::Replay, (int)run(manifest(1, 1, 101, 0, "fw/a.bin", 1000, kSha, "other"), ctx(100, 5)).verdict);
}

void test_seq_must_be_a_positive_integer()
{
    TEST_ASSERT_EQUAL((int)Verdict::BadFormat, (int)run(manifest(1, 0, 101, 0, "fw/a.bin", 1000, kSha), ctx()).verdict);
    const std::string s = R"({"format":1,"seq":"7","firmware":{}})";
    TEST_ASSERT_EQUAL((int)Verdict::BadFormat, (int)run(s, ctx()).verdict);
}

// ---- format and shape

void test_unknown_format_is_refused()
{
    TEST_ASSERT_EQUAL((int)Verdict::BadFormat, (int)run(manifest(2, 5, 101, 0, "fw/a.bin", 1000, kSha), ctx()).verdict);
    TEST_ASSERT_EQUAL((int)Verdict::BadFormat, (int)run(manifest(0, 5, 101, 0, "fw/a.bin", 1000, kSha), ctx()).verdict);
}

void test_garbage_is_refused()
{
    TEST_ASSERT_EQUAL((int)Verdict::BadJson, (int)run("not json", ctx()).verdict);
    TEST_ASSERT_EQUAL((int)Verdict::BadJson, (int)run("[1,2,3]", ctx()).verdict);
    TEST_ASSERT_EQUAL((int)Verdict::BadJson, (int)run("", ctx()).verdict);
    TEST_ASSERT_EQUAL((int)Verdict::BadJson, (int)run(R"({"format":1,"seq":2)", ctx()).verdict);
}

// ---- board gate

void test_manifest_without_this_board_has_no_target()
{
    TEST_ASSERT_EQUAL((int)Verdict::NoTarget, (int)run(manifest(1, 5, 101, 0, "fw/a.bin", 1000, kSha, "esp32s3"), ctx()).verdict);
    const std::string none = R"({"format":1,"seq":5,"firmware":{}})";
    TEST_ASSERT_EQUAL((int)Verdict::NoTarget, (int)run(none, ctx()).verdict);
}

// ---- entry validation

void test_unsafe_file_names_are_refused()
{
    const char *bad[] = {"../fw/a.bin", "fw/../a.bin", "/fw/a.bin", "fw//a.bin", "fw/a.bin/", "fw/a b.bin",
                         "data/a.bin", "http://evil/fw/a.bin", "fw/a.bin?x=1", "", "fw/a%2fb.bin"};
    for (const char *f : bad)
    {
        const Result r = run(manifest(1, 5, 101, 0, f, 1000, kSha), ctx());
        TEST_ASSERT_EQUAL_MESSAGE((int)Verdict::BadEntry, (int)r.verdict, f);
    }
}

void test_bad_hash_is_refused()
{
    const char *bad[] = {"", "abc", "zz0a4401f5c970575bff7655b0a64ba85c682d4a107976b60b5f80347a097c67",
                         "f00a4401f5c970575bff7655b0a64ba85c682d4a107976b60b5f80347a097c6",   // 63
                         "f00a4401f5c970575bff7655b0a64ba85c682d4a107976b60b5f80347a097c678"}; // 65
    for (const char *h : bad)
        TEST_ASSERT_EQUAL_MESSAGE((int)Verdict::BadEntry, (int)run(manifest(1, 5, 101, 0, "fw/a.bin", 1000, h), ctx()).verdict, h);
}

void test_uppercase_hash_is_accepted_and_decoded()
{
    const Result r = run(manifest(1, 5, 101, 0, "fw/a.bin", 1000,
                                  "F00A4401F5C970575BFF7655B0A64BA85C682D4A107976B60B5F80347A097C67"), ctx());
    TEST_ASSERT_EQUAL((int)Verdict::Update, (int)r.verdict);
    TEST_ASSERT_EQUAL_HEX8(0xf0, r.fw.sha256[0]);
}

void test_fields_must_be_integers()
{
    const std::string a = R"({"format":1,"seq":5,"firmware":{"esp32dev":{"build":"101","version":"v","min_prev_build":0,"file":"fw/a.bin","size":1000,"sha256":")" + std::string(kSha) + R"("}}})";
    TEST_ASSERT_EQUAL((int)Verdict::BadEntry, (int)run(a, ctx()).verdict);
    const std::string b = R"({"format":1,"seq":5,"firmware":{"esp32dev":{"build":101,"version":"v","min_prev_build":0,"file":"fw/a.bin","size":10.5,"sha256":")" + std::string(kSha) + R"("}}})";
    TEST_ASSERT_EQUAL((int)Verdict::BadEntry, (int)run(b, ctx()).verdict);
    const std::string c = R"({"format":1,"seq":5,"firmware":{"esp32dev":{"build":-1,"version":"v","min_prev_build":0,"file":"fw/a.bin","size":10,"sha256":")" + std::string(kSha) + R"("}}})";
    TEST_ASSERT_EQUAL((int)Verdict::BadEntry, (int)run(c, ctx()).verdict);
}

void test_missing_fields_are_refused()
{
    const std::string s = R"({"format":1,"seq":5,"firmware":{"esp32dev":{"build":101}}})";
    TEST_ASSERT_EQUAL((int)Verdict::BadEntry, (int)run(s, ctx()).verdict);
}

// ---- size

void test_image_must_fit_a_slot()
{
    TEST_ASSERT_EQUAL((int)Verdict::Update, (int)run(manifest(1, 5, 101, 0, "fw/a.bin", kSlot, kSha), ctx()).verdict);
    TEST_ASSERT_EQUAL((int)Verdict::TooLarge, (int)run(manifest(1, 5, 101, 0, "fw/a.bin", kSlot + 1, kSha), ctx()).verdict);
    TEST_ASSERT_EQUAL((int)Verdict::TooLarge, (int)run(manifest(1, 5, 101, 0, "fw/a.bin", 0, kSha), ctx()).verdict);
}

// ---- stepping stones and bad builds

void test_min_prev_build_forces_a_stepping_stone()
{
    TEST_ASSERT_EQUAL((int)Verdict::NeedsStepping, (int)run(manifest(1, 5, 120, 110, "fw/a.bin", 1000, kSha), ctx(100)).verdict);
    TEST_ASSERT_EQUAL((int)Verdict::Update, (int)run(manifest(1, 5, 120, 100, "fw/a.bin", 1000, kSha), ctx(100)).verdict);
    TEST_ASSERT_EQUAL((int)Verdict::Update, (int)run(manifest(1, 5, 120, 100, "fw/a.bin", 1000, kSha), ctx(105)).verdict);
}

void test_a_rolled_back_build_is_not_retried_but_a_newer_one_is()
{
    TEST_ASSERT_EQUAL((int)Verdict::TriedAndFailed, (int)run(manifest(1, 5, 101, 0, "fw/a.bin", 1000, kSha), ctx(100, 0, 101)).verdict);
    TEST_ASSERT_EQUAL((int)Verdict::Update, (int)run(manifest(1, 6, 102, 0, "fw/a.bin", 1000, kSha), ctx(100, 0, 101)).verdict);
}

// ---- helpers

void test_safe_names()
{
    TEST_ASSERT_TRUE(safeRelativeName("fw/esp32dev-118.bin"));
    TEST_ASSERT_TRUE(safeRelativeName("data/logos/AAL.0123456789ab.bin"));
    TEST_ASSERT_FALSE(safeRelativeName(nullptr));
    TEST_ASSERT_FALSE(safeRelativeName(".hidden"));
    TEST_ASSERT_FALSE(safeRelativeName("a..b"));
    TEST_ASSERT_FALSE(safeRelativeName("a\nb"));
    TEST_ASSERT_FALSE(safeRelativeName(std::string(130, 'a').c_str()));
}

void test_hex_decoding()
{
    uint8_t b[4];
    TEST_ASSERT_TRUE(hexToBytes("00ff10Ab", b, 4));
    TEST_ASSERT_EQUAL_HEX8(0x00, b[0]);
    TEST_ASSERT_EQUAL_HEX8(0xff, b[1]);
    TEST_ASSERT_EQUAL_HEX8(0xab, b[3]);
    TEST_ASSERT_FALSE(hexToBytes("00ff10", b, 4));
    TEST_ASSERT_FALSE(hexToBytes("00ff10gg", b, 4));
    TEST_ASSERT_FALSE(hexToBytes(nullptr, b, 4));
}

void test_base64()
{
    uint8_t o[16];
    size_t n = base64Decode("TWFu", 4, o, sizeof o);
    TEST_ASSERT_EQUAL(3, n);
    TEST_ASSERT_EQUAL_MEMORY("Man", o, 3);
    n = base64Decode("TWE=", 4, o, sizeof o);
    TEST_ASSERT_EQUAL(2, n);
    n = base64Decode("TQ==", 4, o, sizeof o);
    TEST_ASSERT_EQUAL(1, n);
    n = base64Decode("TWFu\nTWFu\n", 10, o, sizeof o);     // whitespace ignored, as in manifest.sig
    TEST_ASSERT_EQUAL(6, n);
    TEST_ASSERT_EQUAL(0, base64Decode("TW!u", 4, o, sizeof o));
    TEST_ASSERT_EQUAL(0, base64Decode("TQ==TQ==", 8, o, sizeof o));   // data after padding
    TEST_ASSERT_EQUAL(0, base64Decode("T", 1, o, sizeof o));
    TEST_ASSERT_EQUAL(0, base64Decode("TWFuTWFu", 8, o, 5));          // does not fit
}

void test_image_header_check()
{
    uint8_t h[16] = {0xE9, 3, 2, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    TEST_ASSERT_TRUE(imageHeaderOk(h, sizeof h));
    h[0] = 0x7F;
    TEST_ASSERT_FALSE(imageHeaderOk(h, sizeof h));      // an ELF, not an image
    h[0] = 0xE9;
    h[12] = 9;                                          // ESP32-S3
    TEST_ASSERT_FALSE(imageHeaderOk(h, sizeof h));
    h[12] = 0;
    TEST_ASSERT_FALSE(imageHeaderOk(h, 15));            // too short to judge
}

void test_urls()
{
    TEST_ASSERT_EQUAL_STRING("https://x.example/flightwall/", manifestBaseUrl("https://x.example/flightwall/manifest.json").c_str());
    TEST_ASSERT_EQUAL_STRING("https://x.example/", manifestBaseUrl("https://x.example/manifest.json").c_str());
    TEST_ASSERT_EQUAL_STRING("", manifestBaseUrl("https://x.example").c_str());
    TEST_ASSERT_EQUAL_STRING("", manifestBaseUrl("nonsense").c_str());
    TEST_ASSERT_TRUE(isHttpsUrl("https://x.example/m.json"));
    TEST_ASSERT_FALSE(isHttpsUrl("http://x.example/m.json"));
    TEST_ASSERT_FALSE(isHttpsUrl("https://"));
    TEST_ASSERT_FALSE(isHttpsUrl(""));
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_real_manifest_offers_the_update);
    RUN_TEST(test_same_build_is_up_to_date);
    RUN_TEST(test_older_build_is_never_installed);
    RUN_TEST(test_newer_build_is_offered);
    RUN_TEST(test_lower_seq_is_a_replay);
    RUN_TEST(test_equal_seq_is_the_same_release_and_allowed);
    RUN_TEST(test_replay_is_reported_before_anything_else_is_examined);
    RUN_TEST(test_seq_must_be_a_positive_integer);
    RUN_TEST(test_unknown_format_is_refused);
    RUN_TEST(test_garbage_is_refused);
    RUN_TEST(test_manifest_without_this_board_has_no_target);
    RUN_TEST(test_unsafe_file_names_are_refused);
    RUN_TEST(test_bad_hash_is_refused);
    RUN_TEST(test_uppercase_hash_is_accepted_and_decoded);
    RUN_TEST(test_fields_must_be_integers);
    RUN_TEST(test_missing_fields_are_refused);
    RUN_TEST(test_image_must_fit_a_slot);
    RUN_TEST(test_min_prev_build_forces_a_stepping_stone);
    RUN_TEST(test_a_rolled_back_build_is_not_retried_but_a_newer_one_is);
    RUN_TEST(test_safe_names);
    RUN_TEST(test_hex_decoding);
    RUN_TEST(test_base64);
    RUN_TEST(test_image_header_check);
    RUN_TEST(test_urls);
    return UNITY_END();
}
