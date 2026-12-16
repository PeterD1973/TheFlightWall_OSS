/*
Host tests for the airport-code table reader (core/IataTable.h).

The first group builds small tables in memory, in the on-disk layout, and checks the
contract: header validation, ICAO -> IATA and IATA -> ICAO lookups (case-insensitive,
exact length), the version 1 layout still working one way, and misses on anything
malformed, truncated or corrupt.

The second group reads the real data/iata.bin that tools/gen_icao_iata.py writes, so a
change to either side that breaks the format fails here rather than on the wall.

Run with:  pio test -e native
*/
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include <algorithm>
#include "core/IataTable.h"

void setUp() {}
void tearDown() {}

// ── an in-memory table, laid out exactly as the generator writes it ──────────
struct Pair { std::string icao, iata; };

// version 2: records sorted by ICAO, then an index of record numbers sorted by IATA.
// `skipInIndex` lists ICAO codes left out of the index (an IATA code another airport claimed).
static std::vector<uint8_t> build2(std::vector<Pair> pairs,
                                   const std::vector<std::string> &skipInIndex = {})
{
    std::sort(pairs.begin(), pairs.end(),
              [](const Pair &a, const Pair &b) { return a.icao < b.icao; });
    std::vector<uint16_t> index;
    for (size_t i = 0; i < pairs.size(); ++i)
        if (std::find(skipInIndex.begin(), skipInIndex.end(), pairs[i].icao) == skipInIndex.end())
            index.push_back((uint16_t)i);
    std::sort(index.begin(), index.end(),
              [&](uint16_t a, uint16_t b) { return pairs[a].iata < pairs[b].iata; });

    std::vector<uint8_t> t = {'F', 'W', 'I', 'A', 2, 3};
    t.push_back((uint8_t)(pairs.size() & 0xFF)); t.push_back((uint8_t)(pairs.size() >> 8));
    t.push_back((uint8_t)(index.size() & 0xFF)); t.push_back((uint8_t)(index.size() >> 8));
    for (const Pair &p : pairs)
    {
        t.insert(t.end(), p.icao.begin(), p.icao.end());
        t.insert(t.end(), p.iata.begin(), p.iata.end());
    }
    for (uint16_t r : index) { t.push_back((uint8_t)(r & 0xFF)); t.push_back((uint8_t)(r >> 8)); }
    return t;
}

// version 1: an 8-byte header, no index.
static std::vector<uint8_t> build1(std::vector<Pair> pairs)
{
    std::sort(pairs.begin(), pairs.end(),
              [](const Pair &a, const Pair &b) { return a.icao < b.icao; });
    std::vector<uint8_t> t = {'F', 'W', 'I', 'A', 1, 3};
    t.push_back((uint8_t)(pairs.size() & 0xFF)); t.push_back((uint8_t)(pairs.size() >> 8));
    for (const Pair &p : pairs)
    {
        t.insert(t.end(), p.icao.begin(), p.icao.end());
        t.insert(t.end(), p.iata.begin(), p.iata.end());
    }
    return t;
}

struct Mem { const std::vector<uint8_t> *data; };
static bool memRead(void *ctx, uint32_t off, uint8_t *buf, size_t len)
{
    const std::vector<uint8_t> &d = *static_cast<Mem *>(ctx)->data;
    if ((size_t)off + len > d.size()) return false;
    memcpy(buf, d.data() + off, len);
    return true;
}

// Mirrors IataCodeStore::initialize(): header, then the file size.  The first 10 bytes are
// read even from a version 1 file, whose own header is 8 (see parseIataTableHeader).
static bool openTable(const std::vector<uint8_t> &t, IataTableInfo &info)
{
    uint8_t header[kIataTableHeaderLenV2] = {0};
    memcpy(header, t.data(), std::min(t.size(), sizeof header));
    return parseIataTableHeader(header, info) && t.size() == info.totalBytes();
}

static const std::vector<Pair> kPairs = {
    {"EGLL", "LHR"}, {"KJFK", "JFK"}, {"LFPG", "CDG"}, {"EGKK", "LGW"},
    {"KLAX", "LAX"}, {"OMDB", "DXB"}, {"YSSY", "SYD"}, {"EGCC", "MAN"},
};

static std::string icaoOf(const std::vector<uint8_t> &t, const IataTableInfo &info,
                          const char *iata)
{
    Mem m{&t};
    char out[kIataTableIcaoLen + 1];
    return findIcaoByIata(memRead, &m, info, iata, out, sizeof out) ? out : "<miss>";
}

static std::string iataOf(const std::vector<uint8_t> &t, const IataTableInfo &info,
                          const char *icao)
{
    Mem m{&t};
    char out[kIataTableMaxIataLen + 1];
    return findIataByIcao(memRead, &m, info, icao, out, sizeof out) ? out : "<miss>";
}

// ── header ───────────────────────────────────────────────────────────────────

void test_a_version_2_header_is_read()
{
    std::vector<uint8_t> t = build2(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    TEST_ASSERT_EQUAL(2, info.version);
    TEST_ASSERT_EQUAL(10, info.headerLen);
    TEST_ASSERT_EQUAL(3, info.iataLen);
    TEST_ASSERT_EQUAL(8, info.count);
    TEST_ASSERT_EQUAL(8, info.indexCount);
    TEST_ASSERT_TRUE(info.hasReverse());
    TEST_ASSERT_EQUAL(10 + 8 * 7, info.indexOffset());
    TEST_ASSERT_EQUAL(10 + 8 * 7 + 8 * 2, info.totalBytes());
}

void test_a_version_1_header_is_read_without_an_index()
{
    std::vector<uint8_t> t = build1(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    TEST_ASSERT_EQUAL(1, info.version);
    TEST_ASSERT_EQUAL(8, info.headerLen);
    TEST_ASSERT_EQUAL(0, info.indexCount);
    TEST_ASSERT_FALSE(info.hasReverse());
    TEST_ASSERT_EQUAL(8 + 8 * 7, info.totalBytes());
}

void test_a_bad_header_is_refused()
{
    IataTableInfo info;
    uint8_t h[kIataTableHeaderLenV2];

    std::vector<uint8_t> good = build2(kPairs);
    memcpy(h, good.data(), sizeof h);
    TEST_ASSERT_TRUE(parseIataTableHeader(h, info));

    memcpy(h, good.data(), sizeof h); h[0] = 'X';  TEST_ASSERT_FALSE(parseIataTableHeader(h, info));  // magic
    memcpy(h, good.data(), sizeof h); h[4] = 3;    TEST_ASSERT_FALSE(parseIataTableHeader(h, info));  // version
    memcpy(h, good.data(), sizeof h); h[4] = 0;    TEST_ASSERT_FALSE(parseIataTableHeader(h, info));
    memcpy(h, good.data(), sizeof h); h[5] = 0;    TEST_ASSERT_FALSE(parseIataTableHeader(h, info));  // iata_len
    memcpy(h, good.data(), sizeof h); h[5] = 5;    TEST_ASSERT_FALSE(parseIataTableHeader(h, info));
    memcpy(h, good.data(), sizeof h); h[6] = h[7] = 0; TEST_ASSERT_FALSE(parseIataTableHeader(h, info)); // count 0
    memcpy(h, good.data(), sizeof h); h[8] = 9; h[9] = 0;   // index_count 9 > count 8
    TEST_ASSERT_FALSE(parseIataTableHeader(h, info));
}

void test_a_wrong_sized_file_is_refused()
{
    std::vector<uint8_t> t = build2(kPairs);
    IataTableInfo info;
    t.pop_back();
    TEST_ASSERT_FALSE(openTable(t, info));       // index cut short
    t = build2(kPairs); t.push_back(0);
    TEST_ASSERT_FALSE(openTable(t, info));       // trailing junk
}

// ── ICAO -> IATA ─────────────────────────────────────────────────────────────

void test_icao_to_iata_finds_every_record()
{
    std::vector<uint8_t> t = build2(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    for (const Pair &p : kPairs)
        TEST_ASSERT_EQUAL_STRING(p.iata.c_str(), iataOf(t, info, p.icao.c_str()).c_str());
}

void test_icao_to_iata_is_case_insensitive_and_exact_length()
{
    std::vector<uint8_t> t = build2(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    TEST_ASSERT_EQUAL_STRING("LHR",    iataOf(t, info, "egll").c_str());
    TEST_ASSERT_EQUAL_STRING("<miss>", iataOf(t, info, "EGL").c_str());     // too short
    TEST_ASSERT_EQUAL_STRING("<miss>", iataOf(t, info, "EGLLX").c_str());   // too long
    TEST_ASSERT_EQUAL_STRING("<miss>", iataOf(t, info, "ZZZZ").c_str());    // unknown
    TEST_ASSERT_EQUAL_STRING("<miss>", iataOf(t, info, "").c_str());
}

void test_icao_to_iata_works_on_a_version_1_table()
{
    std::vector<uint8_t> t = build1(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    TEST_ASSERT_EQUAL_STRING("JFK", iataOf(t, info, "KJFK").c_str());
    TEST_ASSERT_EQUAL_STRING("SYD", iataOf(t, info, "YSSY").c_str());
}

// ── IATA -> ICAO ─────────────────────────────────────────────────────────────

void test_iata_to_icao_finds_every_record()
{
    std::vector<uint8_t> t = build2(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    for (const Pair &p : kPairs)
        TEST_ASSERT_EQUAL_STRING(p.icao.c_str(), icaoOf(t, info, p.iata.c_str()).c_str());
}

void test_iata_to_icao_is_case_insensitive_and_exact_length()
{
    std::vector<uint8_t> t = build2(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    TEST_ASSERT_EQUAL_STRING("EGLL",   icaoOf(t, info, "lhr").c_str());
    TEST_ASSERT_EQUAL_STRING("<miss>", icaoOf(t, info, "LH").c_str());      // too short
    TEST_ASSERT_EQUAL_STRING("<miss>", icaoOf(t, info, "LHRX").c_str());    // too long
    TEST_ASSERT_EQUAL_STRING("<miss>", icaoOf(t, info, "ZZZ").c_str());     // unknown
    TEST_ASSERT_EQUAL_STRING("<miss>", icaoOf(t, info, "").c_str());
    TEST_ASSERT_EQUAL_STRING("<miss>", icaoOf(t, info, "EGL").c_str());     // an ICAO prefix is not an IATA code
}

void test_iata_to_icao_misses_on_a_version_1_table()
{
    std::vector<uint8_t> t = build1(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    TEST_ASSERT_EQUAL_STRING("<miss>", icaoOf(t, info, "LHR").c_str());
}

void test_the_index_is_not_the_record_order()
{
    // ICAO order and IATA order disagree (AAA..ZZZ vs ZZZ..AAA), so a lookup that wrongly
    // searched the records by IATA would fail here.
    std::vector<Pair> pairs = {{"AAAA", "ZZC"}, {"BBBB", "ZZB"}, {"CCCC", "ZZA"}, {"DDDD", "ZYZ"}};
    std::vector<uint8_t> t = build2(pairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    for (const Pair &p : pairs)
        TEST_ASSERT_EQUAL_STRING(p.icao.c_str(), icaoOf(t, info, p.iata.c_str()).c_str());
}

void test_an_airport_left_out_of_the_index_still_has_its_iata_code()
{
    // Two airports claim "XXX": the generator indexes one.  The other keeps its record.
    std::vector<Pair> pairs = {{"AAAA", "XXX"}, {"BBBB", "XXX"}, {"CCCC", "CCC"}};
    std::vector<uint8_t> t = build2(pairs, {"BBBB"});
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    TEST_ASSERT_EQUAL(3, info.count);
    TEST_ASSERT_EQUAL(2, info.indexCount);
    TEST_ASSERT_EQUAL_STRING("AAAA", icaoOf(t, info, "XXX").c_str());
    TEST_ASSERT_EQUAL_STRING("XXX",  iataOf(t, info, "BBBB").c_str());
}

void test_a_single_record_table_works()
{
    std::vector<uint8_t> t = build2({{"EGLL", "LHR"}});
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    TEST_ASSERT_EQUAL_STRING("EGLL", icaoOf(t, info, "LHR").c_str());
    TEST_ASSERT_EQUAL_STRING("LHR",  iataOf(t, info, "EGLL").c_str());
    TEST_ASSERT_EQUAL_STRING("<miss>", icaoOf(t, info, "JFK").c_str());
}

void test_a_corrupt_index_entry_is_a_miss_not_a_wild_read()
{
    std::vector<uint8_t> t = build2(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    // Point every index entry past the last record.
    for (size_t i = info.indexOffset(); i < t.size(); i += 2) { t[i] = 0xFF; t[i + 1] = 0xFF; }
    TEST_ASSERT_EQUAL_STRING("<miss>", icaoOf(t, info, "LHR").c_str());
    TEST_ASSERT_EQUAL_STRING("<miss>", icaoOf(t, info, "JFK").c_str());
}

void test_an_unreadable_table_is_a_miss()
{
    std::vector<uint8_t> t = build2(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    t.resize(info.indexOffset());        // file cut short: the whole index is gone
    TEST_ASSERT_EQUAL_STRING("<miss>", icaoOf(t, info, "LHR").c_str());
    TEST_ASSERT_EQUAL_STRING("LHR",    iataOf(t, info, "EGLL").c_str());   // records still fine
}

void test_undersized_buffers_are_refused_not_overrun()
{
    std::vector<uint8_t> t = build2(kPairs);
    IataTableInfo info; TEST_ASSERT_TRUE(openTable(t, info));
    Mem m{&t};
    char tiny[3];
    TEST_ASSERT_FALSE(findIataByIcao(memRead, &m, info, "EGLL", tiny, sizeof tiny));  // needs 4
    TEST_ASSERT_FALSE(findIcaoByIata(memRead, &m, info, "LHR",  tiny, sizeof tiny));  // needs 5
}

// ── the real generated table ─────────────────────────────────────────────────
// Run from the firmware/ directory, which is where PlatformIO runs a project's tests.
static bool slurp(std::vector<uint8_t> &out)
{
    FILE *f = fopen("data/iata.bin", "rb");
    if (!f) f = fopen("firmware/data/iata.bin", "rb");
    if (!f) return false;
    uint8_t buf[4096]; size_t n;
    out.clear();
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
    fclose(f);
    return true;
}

static void loadReal(std::vector<uint8_t> &t, IataTableInfo &info)
{
    TEST_ASSERT_TRUE_MESSAGE(slurp(t), "cannot open data/iata.bin");
    TEST_ASSERT_TRUE_MESSAGE(openTable(t, info), "data/iata.bin has a bad header or size");
}

void test_the_real_table_is_version_2_with_an_index()
{
    std::vector<uint8_t> t; IataTableInfo info; loadReal(t, info);
    TEST_ASSERT_EQUAL(2, info.version);
    TEST_ASSERT_TRUE(info.count > 7000);
    TEST_ASSERT_TRUE(info.hasReverse());
    TEST_ASSERT_TRUE(info.indexCount <= info.count);
}

void test_the_real_table_knows_well_known_airports_both_ways()
{
    std::vector<uint8_t> t; IataTableInfo info; loadReal(t, info);
    struct { const char *icao, *iata; } known[] = {
        {"EGLL", "LHR"}, {"KJFK", "JFK"}, {"LFPG", "CDG"}, {"EHAM", "AMS"},
        {"KLAX", "LAX"}, {"OMDB", "DXB"}, {"YSSY", "SYD"}, {"RJTT", "HND"},
    };
    for (auto &k : known)
    {
        TEST_ASSERT_EQUAL_STRING(k.iata, iataOf(t, info, k.icao).c_str());
        TEST_ASSERT_EQUAL_STRING(k.icao, icaoOf(t, info, k.iata).c_str());
    }
}

void test_the_real_index_is_sorted_and_names_each_record_once()
{
    std::vector<uint8_t> t; IataTableInfo info; loadReal(t, info);
    std::vector<bool> used(info.count, false);
    std::string prev;
    for (uint16_t i = 0; i < info.indexCount; ++i)
    {
        const size_t at = info.indexOffset() + (size_t)i * 2;
        const uint16_t rec = (uint16_t)t[at] | ((uint16_t)t[at + 1] << 8);
        TEST_ASSERT_TRUE(rec < info.count);
        TEST_ASSERT_FALSE_MESSAGE(used[rec], "a record appears twice in the index");
        used[rec] = true;
        const size_t ro = info.headerLen + (size_t)rec * info.recordLen() + kIataTableIcaoLen;
        std::string iata((const char *)&t[ro], info.iataLen);
        if (i > 0) TEST_ASSERT_TRUE_MESSAGE(prev < iata, "index is not strictly ascending by IATA");
        prev = iata;
    }
}

void test_every_real_record_round_trips()
{
    std::vector<uint8_t> t; IataTableInfo info; loadReal(t, info);
    std::vector<std::string> icaos;
    for (uint16_t i = 0; i < info.count; ++i)
    {
        const size_t ro = info.headerLen + (size_t)i * info.recordLen();
        std::string icao((const char *)&t[ro], kIataTableIcaoLen);
        std::string iata((const char *)&t[ro + kIataTableIcaoLen], info.iataLen);
        if (i > 0) TEST_ASSERT_TRUE_MESSAGE(icaos.back() < icao, "records are not sorted by ICAO");
        icaos.push_back(icao);

        TEST_ASSERT_EQUAL_STRING_MESSAGE(iata.c_str(), iataOf(t, info, icao.c_str()).c_str(), icao.c_str());
        // IATA -> ICAO must land on an airport that has this code; if the generator ever drops a
        // clashing code from the index, the airport it kept still has to carry the same code.
        const std::string back = icaoOf(t, info, iata.c_str());
        TEST_ASSERT_NOT_EQUAL_MESSAGE(std::string("<miss>"), back, iata.c_str());
        TEST_ASSERT_EQUAL_STRING_MESSAGE(iata.c_str(), iataOf(t, info, back.c_str()).c_str(), iata.c_str());
    }
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_version_2_header_is_read);
    RUN_TEST(test_a_version_1_header_is_read_without_an_index);
    RUN_TEST(test_a_bad_header_is_refused);
    RUN_TEST(test_a_wrong_sized_file_is_refused);
    RUN_TEST(test_icao_to_iata_finds_every_record);
    RUN_TEST(test_icao_to_iata_is_case_insensitive_and_exact_length);
    RUN_TEST(test_icao_to_iata_works_on_a_version_1_table);
    RUN_TEST(test_iata_to_icao_finds_every_record);
    RUN_TEST(test_iata_to_icao_is_case_insensitive_and_exact_length);
    RUN_TEST(test_iata_to_icao_misses_on_a_version_1_table);
    RUN_TEST(test_the_index_is_not_the_record_order);
    RUN_TEST(test_an_airport_left_out_of_the_index_still_has_its_iata_code);
    RUN_TEST(test_a_single_record_table_works);
    RUN_TEST(test_a_corrupt_index_entry_is_a_miss_not_a_wild_read);
    RUN_TEST(test_an_unreadable_table_is_a_miss);
    RUN_TEST(test_undersized_buffers_are_refused_not_overrun);
    RUN_TEST(test_the_real_table_is_version_2_with_an_index);
    RUN_TEST(test_the_real_table_knows_well_known_airports_both_ways);
    RUN_TEST(test_the_real_index_is_sorted_and_names_each_record_once);
    RUN_TEST(test_every_real_record_round_trips);
    return UNITY_END();
}
