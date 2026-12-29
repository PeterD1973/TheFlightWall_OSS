/*
Host tests for utils/OtaData.h.  Run with:  pio test -e native
*/
#include <unity.h>
#include <algorithm>
#include <string>
#include "utils/OtaData.h"

using namespace Ota;

void setUp() {}
void tearDown() {}

static const uint32_t kLogoBytes = 2048;

// A real release written by tools/ota_publish.py (see the rig in docs/OTA-PLAN.md).
static const char *kReal = R"({"format": 1, "seq": 1, "issued": "2026-12-18T08:37:18Z", "channel": "stable", "firmware": {"esp32dev": {"build": 1001, "version": "170694f-dirty", "min_prev_build": 0, "file": "fw/esp32dev-1001.bin", "size": 1275664, "sha256": "4721e8f689a5f67d1510eb1c47a5f1531d04475f2c9e1b0256427d8db188d3f1"}}, "assets": {"aircraft.bin": {"ver": 1, "fmt": 1, "min_fw": 0, "file": "data/aircraft-1.bin", "size": 27226, "sha256": "e1ab553d028f44a15282b7483b67bf8d778539018f5f651283b91a868b4d2194"}, "airlines.bin": {"ver": 1, "fmt": 1, "min_fw": 0, "file": "data/airlines-1.bin", "size": 3966, "sha256": "3d2c6c6c3817656b47edc58b8d09d124397f5604e71817a25450518feb32a48b"}, "airports.bin": {"ver": 1, "fmt": 2, "min_fw": 0, "file": "data/airports-1.bin", "size": 112316, "sha256": "2bae2ca4ab51fecd84e76bc09d75f8c0887fca01424566b7633be240802291be"}, "iata.bin": {"ver": 1, "fmt": 2, "min_fw": 0, "file": "data/iata-1.bin", "size": 71911, "sha256": "b9a988b1f76042f2d3eba237e6bc1d691d1ef3cdca7b76a6e086bdb5e21d020a"}, "owners.bin": {"ver": 1, "fmt": 1, "min_fw": 0, "file": "data/owners-1.bin", "size": 12267, "sha256": "81419474dbc5103b9ee25bac975ea22a3e4ade48e941acfb6e2d02473faf2419"}}, "logos": {"ver": 1, "count": 172, "bytes": 2048, "path": "data/logos/{icao}.{h12}.bin", "index": {"file": "data/logos-1.idx", "size": 6383, "sha256": "6953ea2c45616f79d651a3cd49ba7bff2b8dc49c93ed1f9617da73e21f62898e"}}})";

static const char *kRealIndexHead =
    "flightwall-logos 1\n"
    "AAL ac040f5e0f4a5a5bf4663719d1bebb14\n"
    "AAR 53d26d1d73d82889adba8ed2a5da7aa2\n"
    "ABX d3fd641a3bad7f18a5428ad810369657\n";

static const char *kHash = "e1ab553d028f44a15282b7483b67bf8d778539018f5f651283b91a868b4d2194";

static std::string manifestWith(const std::string &assets, const std::string &logos = "")
{
    std::string s = R"({"format":1,"seq":3,"firmware":{},"assets":{)" + assets + "}";
    if (!logos.empty())
        s += R"(,"logos":)" + logos;
    return s + "}";
}

static std::string asset(const char *name, const char *extra = "", const char *file = "data/x-1.bin")
{
    return std::string("\"") + name + R"(": {"ver": 2, "fmt": 1, "min_fw": 0, "file": ")" + file +
           R"(", "size": 5000, "sha256": ")" + kHash + "\"" + extra + "}";
}

static DataOffer parse(const std::string &m, uint32_t build = 1000)
{
    return parseData(m.data(), m.size(), build, kLogoBytes);
}

// ── manifests ────────────────────────────────────────────────────────────────

void test_real_release_offers_all_five_tables_and_the_logos()
{
    const DataOffer o = parseData(kReal, strlen(kReal), 1000, kLogoBytes);
    TEST_ASSERT_EQUAL(5, (int)o.assets.size());
    TEST_ASSERT_EQUAL_STRING("aircraft.bin", o.assets[0].spec->name);
    TEST_ASSERT_EQUAL_STRING("data/aircraft-1.bin", o.assets[0].file.c_str());
    TEST_ASSERT_EQUAL(27226, (int)o.assets[0].size);
    TEST_ASSERT_EQUAL(0xe1, o.assets[0].sha256[0]);
    TEST_ASSERT_TRUE(o.hasLogos);
    TEST_ASSERT_EQUAL(172, (int)o.logos.count);
    TEST_ASSERT_EQUAL_STRING("data/logos-1.idx", o.logos.indexFile.c_str());
    TEST_ASSERT_EQUAL(6383, (int)o.logos.indexSize);
    TEST_ASSERT_EQUAL(0, (int)o.notes.size());
}

void test_garbage_offers_nothing()
{
    TEST_ASSERT_EQUAL(0, (int)parse("not json").assets.size());
    TEST_ASSERT_EQUAL(0, (int)parse("[]").assets.size());
    TEST_ASSERT_FALSE(parse("{}").hasLogos);
}

void test_unknown_tables_are_ignored_quietly()
{
    const DataOffer o = parse(manifestWith(asset("future.bin") + "," + asset("iata.bin")));
    TEST_ASSERT_EQUAL(1, (int)o.assets.size());
    TEST_ASSERT_EQUAL_STRING("iata.bin", o.assets[0].spec->name);
    TEST_ASSERT_EQUAL(0, (int)o.notes.size());
}

void test_a_manifest_cannot_choose_the_local_path()
{
    // The key is what names the local file, and only the whitelist is accepted.
    TEST_ASSERT_EQUAL(0, (int)parse(manifestWith(asset("../airports.bin"))).assets.size());
    TEST_ASSERT_EQUAL(0, (int)parse(manifestWith(asset("/airports.bin"))).assets.size());
    TEST_ASSERT_EQUAL(0, (int)parse(manifestWith(asset("logos/AAL.bin"))).assets.size());
}

void test_remote_names_must_be_safe_and_under_data()
{
    TEST_ASSERT_EQUAL(0, (int)parse(manifestWith(asset("iata.bin", "", "fw/iata-1.bin"))).assets.size());
    TEST_ASSERT_EQUAL(0, (int)parse(manifestWith(asset("iata.bin", "", "data/../fw/a.bin"))).assets.size());
    TEST_ASSERT_EQUAL(0, (int)parse(manifestWith(asset("iata.bin", "", "/data/iata-1.bin"))).assets.size());
    TEST_ASSERT_EQUAL(0, (int)parse(manifestWith(asset("iata.bin", "", "data/a b.bin"))).assets.size());
    TEST_ASSERT_EQUAL(1, (int)parse(manifestWith(asset("iata.bin", "", "data/iata-1.bin"))).assets.size());
}

void test_an_unreadable_format_is_left_alone_with_a_note()
{
    // airports.bin is read as version 2 only.
    std::string m = manifestWith(R"("airports.bin": {"ver":3,"fmt":3,"min_fw":0,"file":"data/a-3.bin","size":9000,"sha256":")" +
                                 std::string(kHash) + "\"}," + asset("airlines.bin"));
    const DataOffer o = parse(m);
    TEST_ASSERT_EQUAL(1, (int)o.assets.size());
    TEST_ASSERT_EQUAL_STRING("airlines.bin", o.assets[0].spec->name);
    TEST_ASSERT_EQUAL(1, (int)o.notes.size());
    TEST_ASSERT_NOT_EQUAL(std::string::npos, o.notes[0].find("airports.bin: format 3"));
}

void test_iata_accepts_both_formats_it_can_read()
{
    for (int fmt : {1, 2, 3})
    {
        const std::string m = manifestWith(R"("iata.bin": {"ver":1,"fmt":)" + std::to_string(fmt) +
                                           R"(,"min_fw":0,"file":"data/i.bin","size":9000,"sha256":")" + kHash + "\"}");
        TEST_ASSERT_EQUAL(fmt <= 2 ? 1 : 0, (int)parse(m).assets.size());
    }
}

void test_min_fw_holds_a_table_back_until_the_firmware_is_new_enough()
{
    const std::string m = manifestWith(asset("airlines.bin", R"(,"x":0)").replace(
        asset("airlines.bin").find("\"min_fw\": 0"), 11, "\"min_fw\": 1200"));
    const DataOffer o = parse(m, 1000);
    TEST_ASSERT_EQUAL(0, (int)o.assets.size());
    TEST_ASSERT_EQUAL(1, (int)o.notes.size());
    TEST_ASSERT_NOT_EQUAL(std::string::npos, o.notes[0].find("1200"));
    TEST_ASSERT_EQUAL(1, (int)parse(m, 1200).assets.size());
}

void test_malformed_entries_are_skipped_without_losing_the_others()
{
    const std::string bad1 = R"("airlines.bin": {"ver":1,"fmt":1,"min_fw":0,"file":"data/a.bin","size":5000,"sha256":"xyz"})";
    const std::string bad2 = R"("aircraft.bin": {"ver":"1","fmt":1,"min_fw":0,"file":"data/a.bin","size":5000,"sha256":")" + std::string(kHash) + "\"}";
    const std::string tiny = R"("owners.bin": {"ver":1,"fmt":1,"min_fw":0,"file":"data/o.bin","size":3,"sha256":")" + std::string(kHash) + "\"}";
    const DataOffer o = parse(manifestWith(bad1 + "," + bad2 + "," + tiny + "," + asset("iata.bin")));
    TEST_ASSERT_EQUAL(1, (int)o.assets.size());
    TEST_ASSERT_EQUAL(3, (int)o.notes.size());
}

void test_logo_block_rules()
{
    const char *good = R"({"ver":1,"count":3,"bytes":2048,"path":"data/logos/{icao}.{h12}.bin","index":{"file":"data/logos-1.idx","size":120,"sha256":")";
    const std::string h = std::string(kHash) + "\"}}";
    TEST_ASSERT_TRUE(parse(manifestWith("", std::string(good) + h)).hasLogos);
    // wrong logo size for this firmware
    TEST_ASSERT_FALSE(parse(manifestWith("", std::string(good) + h).replace(0, 0, "")
                            .replace(manifestWith("", std::string(good) + h).find("2048"), 4, "1024")).hasLogos);
    // template without both placeholders, or with one twice
    for (const char *t : {"data/logos/{icao}.bin", "data/logos/{h12}.bin", "data/logos/{icao}{icao}.{h12}.bin",
                          "data/logos/{icao}.{h12}.{h12}.bin", "fw/{icao}.{h12}.bin", "data/../{icao}.{h12}"})
    {
        std::string m = manifestWith("", std::string(good) + h);
        m.replace(m.find("data/logos/{icao}.{h12}.bin"), 27, t);
        TEST_ASSERT_FALSE_MESSAGE(parse(m).hasLogos, t);
    }
    // index outside data/, or absurd sizes
    std::string m = manifestWith("", std::string(good) + h);
    m.replace(m.find("data/logos-1.idx"), 16, "fw/logos-1.idx");
    TEST_ASSERT_FALSE(parse(m).hasLogos);
    m = manifestWith("", std::string(good) + h);
    m.replace(m.find("\"size\":120"), 10, "\"size\":99999999");
    TEST_ASSERT_FALSE(parse(m).hasLogos);
    m = manifestWith("", std::string(good) + h);
    m.replace(m.find("\"count\":3"), 9, "\"count\":9999");
    TEST_ASSERT_FALSE(parse(m).hasLogos);
}

// ── logos ────────────────────────────────────────────────────────────────────

void test_real_index_head_parses()
{
    std::vector<LogoRef> v;
    TEST_ASSERT_TRUE(parseLogoIndex(kRealIndexHead, strlen(kRealIndexHead), v));
    TEST_ASSERT_EQUAL(3, (int)v.size());
    TEST_ASSERT_EQUAL_STRING("AAL", v[0].icao);
    TEST_ASSERT_EQUAL(0xac, v[0].hash[0]);
    TEST_ASSERT_EQUAL(0xd3, v[2].hash[0]);
    TEST_ASSERT_EQUAL(0x57, v[2].hash[15]);   // last byte decoded, no overrun
}

static bool idx(const std::string &s)
{
    std::vector<LogoRef> v;
    return parseLogoIndex(s.data(), s.size(), v);
}

void test_index_is_strict()
{
    const std::string head = "flightwall-logos 1\n";
    const std::string h32 = "ac040f5e0f4a5a5bf4663719d1bebb14";
    TEST_ASSERT_TRUE(idx(head + "AAL " + h32 + "\n"));
    TEST_ASSERT_FALSE(idx(""));
    TEST_ASSERT_FALSE(idx(head));                                   // no entries
    TEST_ASSERT_FALSE(idx("flightwall-logos 2\nAAL " + h32 + "\n")); // another version
    TEST_ASSERT_FALSE(idx(head + "AAL " + h32));                     // truncated: no final newline
    TEST_ASSERT_FALSE(idx(head + "AAL " + h32.substr(0, 31) + "\n"));
    TEST_ASSERT_FALSE(idx(head + "AAL " + h32 + "0\n"));
    TEST_ASSERT_FALSE(idx(head + "AAL " + std::string(32, 'g') + "\n"));
    TEST_ASSERT_FALSE(idx(head + "A " + h32 + "\n"));                // code too short
    TEST_ASSERT_FALSE(idx(head + "ABCDEFGHI " + h32 + "\n"));        // too long
    TEST_ASSERT_FALSE(idx(head + "A/L " + h32 + "\n"));
    TEST_ASSERT_FALSE(idx(head + "AAL  " + h32 + "\n"));
    TEST_ASSERT_FALSE(idx(head + "AAL " + h32 + "\nAAL " + h32 + "\n")); // duplicate
    TEST_ASSERT_FALSE(idx(head + "AAL " + h32 + "\n\n"));            // blank line
}

// The streaming reader must reach the same verdict as the whole-buffer parser however the bytes
// are cut up, and call back for each entry in order.
static void collect(void *ctx, const LogoRef &r) { ((std::vector<std::string> *)ctx)->push_back(r.icao); }

static bool streamed(const std::string &s, size_t piece, std::vector<std::string> &seen)
{
    seen.clear();
    LogoIndexReader rd(collect, &seen);
    for (size_t i = 0; i < s.size(); i += piece)
        if (!rd.feed(s.data() + i, std::min(piece, s.size() - i)))
            return false;
    return rd.finish();
}

void test_index_streams_in_any_pieces()
{
    const std::string h32 = "ac040f5e0f4a5a5bf4663719d1bebb14";
    const std::string good = "flightwall-logos 1\nAAL " + h32 + "\nBAW " + h32 + "\nEZY " + h32 + "\n";
    std::vector<std::string> seen;
    for (size_t piece : {size_t(1), size_t(2), size_t(7), size_t(40), good.size()})
    {
        TEST_ASSERT_TRUE(streamed(good, piece, seen));
        TEST_ASSERT_EQUAL(3, (int)seen.size());
        TEST_ASSERT_EQUAL_STRING("AAL", seen[0].c_str());
        TEST_ASSERT_EQUAL_STRING("EZY", seen[2].c_str());
    }
    // the same strictness byte by byte
    const char *bad[] = {"", "flightwall-logos 2\nAAL ", "flightwall-logos 1\n"};
    for (const char *b : bad)
        TEST_ASSERT_FALSE(streamed(b, 1, seen));
    TEST_ASSERT_FALSE(streamed(good.substr(0, good.size() - 1), 1, seen));      // cut before the last newline
    TEST_ASSERT_FALSE(streamed(good + "AAL " + h32 + "\n", 3, seen));            // repeated code
    TEST_ASSERT_FALSE(streamed("flightwall-logos 1\n" + std::string(200, 'A'), 5, seen));   // endless line
    // a cut-short download delivers entries but never reports a valid index
    TEST_ASSERT_FALSE(streamed(good.substr(0, 60), 4, seen));
}

void test_index_size_is_capped()
{
    std::string s = "flightwall-logos 1\n";
    char line[64];
    for (int i = 0; i <= (int)kMaxLogos; ++i)
    {
        snprintf(line, sizeof line, "L%04d ac040f5e0f4a5a5bf4663719d1bebb14\n", i);
        s += line;
    }
    TEST_ASSERT_FALSE(idx(s));
}

void test_logo_url_is_built_from_the_template_and_hash()
{
    const uint8_t h[16] = {0xac, 0x04, 0x0f, 0x5e, 0x0f, 0x4a, 0x5a};
    TEST_ASSERT_EQUAL_STRING("data/logos/AAL.ac040f5e0f4a.bin", logoRemotePath("data/logos/{icao}.{h12}.bin", "AAL", h).c_str());
    TEST_ASSERT_EQUAL_STRING("data/AAL/ac040f5e0f4a", logoRemotePath("data/{icao}/{h12}", "AAL", h).c_str());
    TEST_ASSERT_EQUAL_STRING("data/ac040f5e0f4a-AAL", logoRemotePath("data/{h12}-{icao}", "AAL", h).c_str());
    TEST_ASSERT_EQUAL_STRING("", logoRemotePath("data/{icao}.bin", "AAL", h).c_str());
    TEST_ASSERT_EQUAL_STRING("", logoRemotePath("other/{icao}.{h12}", "AAL", h).c_str());
}

// ── where the bytes go ───────────────────────────────────────────────────────

void test_blocks_round_up()
{
    TEST_ASSERT_EQUAL(0, (int)blocksFor(0));
    TEST_ASSERT_EQUAL(4096, (int)blocksFor(1));
    TEST_ASSERT_EQUAL(4096, (int)blocksFor(4096));
    TEST_ASSERT_EQUAL(8192, (int)blocksFor(4097));
    TEST_ASSERT_EQUAL(114688, (int)blocksFor(112316));
}

void test_small_files_use_a_temp_file_and_the_big_tables_do_not()
{
    const uint32_t freeNow = 61440;     // what the wall had when this was written
    TEST_ASSERT_EQUAL((int)Fit::Temp, (int)planReplace(27226, 27226, freeNow));    // aircraft.bin
    TEST_ASSERT_EQUAL((int)Fit::Temp, (int)planReplace(3966, 3966, freeNow));      // airlines.bin
    TEST_ASSERT_EQUAL((int)Fit::Temp, (int)planReplace(12267, 12267, freeNow));    // owners.bin
    TEST_ASSERT_EQUAL((int)Fit::VerifyFirst, (int)planReplace(112316, 112316, freeNow));  // airports.bin
    TEST_ASSERT_EQUAL((int)Fit::VerifyFirst, (int)planReplace(71911, 71911, freeNow));    // iata.bin
}

void test_a_table_that_cannot_fit_even_alone_is_refused_untouched()
{
    // Growing airports.bin by 60 KB with 60 KB free: the old copy's blocks come back, but not enough.
    TEST_ASSERT_EQUAL((int)Fit::TooBig, (int)planReplace(112316 + 60000, 112316, 61440));
    TEST_ASSERT_EQUAL((int)Fit::VerifyFirst, (int)planReplace(112316 + 40000, 112316, 61440));
    TEST_ASSERT_EQUAL((int)Fit::TooBig, (int)planReplace(20000, 0, 10000));
    TEST_ASSERT_EQUAL((int)Fit::Temp, (int)planReplace(2048, 0, 12288));   // one new logo
    TEST_ASSERT_EQUAL((int)Fit::TooBig, (int)planReplace(2048, 0, 8191));
}

void test_a_new_file_never_counts_a_missing_old_one()
{
    // Absent old file: nothing comes back by deleting it.
    TEST_ASSERT_EQUAL((int)Fit::TooBig, (int)planReplace(112316, 0, 61440));
}

void test_table_header_check()
{
    const AssetSpec *s = findAssetSpec("airports.bin");
    TEST_ASSERT_NOT_NULL(s);
    const uint8_t good[8] = {'F', 'W', 'A', 'P', 2, 24, 0, 1};
    TEST_ASSERT_TRUE(tableHeaderOk(*s, good, 8, 2));
    TEST_ASSERT_FALSE(tableHeaderOk(*s, good, 8, 1));      // header version differs from the manifest's fmt
    uint8_t other[8] = {'F', 'W', 'I', 'A', 2, 4, 0, 1};
    TEST_ASSERT_FALSE(tableHeaderOk(*s, other, 8, 2));     // another table's file under this name
    TEST_ASSERT_FALSE(tableHeaderOk(*s, good, 4, 2));      // too short to say
    TEST_ASSERT_NULL(findAssetSpec("nope.bin"));
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_real_release_offers_all_five_tables_and_the_logos);
    RUN_TEST(test_garbage_offers_nothing);
    RUN_TEST(test_unknown_tables_are_ignored_quietly);
    RUN_TEST(test_a_manifest_cannot_choose_the_local_path);
    RUN_TEST(test_remote_names_must_be_safe_and_under_data);
    RUN_TEST(test_an_unreadable_format_is_left_alone_with_a_note);
    RUN_TEST(test_iata_accepts_both_formats_it_can_read);
    RUN_TEST(test_min_fw_holds_a_table_back_until_the_firmware_is_new_enough);
    RUN_TEST(test_malformed_entries_are_skipped_without_losing_the_others);
    RUN_TEST(test_logo_block_rules);
    RUN_TEST(test_real_index_head_parses);
    RUN_TEST(test_index_is_strict);
    RUN_TEST(test_index_streams_in_any_pieces);
    RUN_TEST(test_index_size_is_capped);
    RUN_TEST(test_logo_url_is_built_from_the_template_and_hash);
    RUN_TEST(test_blocks_round_up);
    RUN_TEST(test_small_files_use_a_temp_file_and_the_big_tables_do_not);
    RUN_TEST(test_a_table_that_cannot_fit_even_alone_is_refused_untouched);
    RUN_TEST(test_a_new_file_never_counts_a_missing_old_one);
    RUN_TEST(test_table_header_check);
    return UNITY_END();
}
