/*
Host tests for the shared name-table reader (core/NameTable.h).

The first group builds small tables in memory, in the on-disk layout, and checks the
reader's contract: header validation, case-insensitive exact-key search, one or two
names per record, and misses on anything malformed or truncated.

The second group reads the real data/airlines.bin
and data/aircraft.bin that the generators write, so a change to either side that
breaks the format fails here rather than on the wall.

Run with:  pio test -e native
*/
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include <algorithm>
#include <dirent.h>
#include "core/NameTable.h"

void setUp() {}
void tearDown() {}

// ── an in-memory table, laid out exactly as the generators write it ──────────
struct Row { std::string key, n1, n2; };

static std::vector<uint8_t> build(const char *magic, uint8_t keyLen, uint8_t n1Len, uint8_t n2Len,
                                  std::vector<Row> rows)
{
    for (Row &r : rows) r.key.resize(keyLen, ' ');          // short keys are space-padded on disk
    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.key < b.key; });
    std::vector<uint8_t> t(magic, magic + 4);
    t.push_back(1); t.push_back(keyLen); t.push_back(n1Len); t.push_back(n2Len);
    t.push_back((uint8_t)(rows.size() & 0xFF)); t.push_back((uint8_t)(rows.size() >> 8));
    auto field = [&](const std::string &s, size_t w) {
        for (size_t i = 0; i < w; ++i) t.push_back(i < s.size() ? (uint8_t)s[i] : 0);
    };
    for (const Row &r : rows) { field(r.key, keyLen); field(r.n1, n1Len); field(r.n2, n2Len); }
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

static bool openTable(const std::vector<uint8_t> &t, const char *magic, NameTableInfo &info)
{
    return parseNameTableHeader(t.data(), magic, info);
}

static const std::vector<Row> kAirlines = {
    {"BAW", "British Airways", ""}, {"AAL", "American", ""}, {"EZY", "easyJet", ""},
    {"SAS", "SAS", ""},             {"UAE", "Emirates", ""}, {"KLM", "KLM", ""},
    {"RYR", "Ryanair", ""},
};

void test_header_geometry_and_size()
{
    std::vector<uint8_t> t = build("FWAL", 3, 20, 0, kAirlines);
    NameTableInfo info;
    TEST_ASSERT_TRUE(openTable(t, "FWAL", info));
    TEST_ASSERT_EQUAL(7, info.count);
    TEST_ASSERT_EQUAL(3, info.keyLen);
    TEST_ASSERT_EQUAL(20, info.name1Len);
    TEST_ASSERT_EQUAL(0, info.name2Len);
    TEST_ASSERT_EQUAL(23, info.recordLen());
    TEST_ASSERT_EQUAL(t.size(), nameTableBytes(info));     // what initialize() compares the file to
}

void test_header_rejects_the_wrong_table_and_bad_geometry()
{
    NameTableInfo info;
    std::vector<uint8_t> t = build("FWAL", 3, 20, 0, kAirlines);
    TEST_ASSERT_FALSE(parseNameTableHeader(t.data(), "FWAC", info));     // an aircraft table is not this one

    auto mutated = [&](size_t i, uint8_t v) { std::vector<uint8_t> m = t; m[i] = v; return m; };
    TEST_ASSERT_FALSE(openTable(mutated(4, 2),  "FWAL", info));          // version
    TEST_ASSERT_FALSE(openTable(mutated(5, 0),  "FWAL", info));          // key_len 0
    TEST_ASSERT_FALSE(openTable(mutated(5, 5),  "FWAL", info));          // key_len > max
    TEST_ASSERT_FALSE(openTable(mutated(6, 0),  "FWAL", info));          // no name
    TEST_ASSERT_FALSE(openTable(mutated(6, 33), "FWAL", info));          // name too long for the buffer
    TEST_ASSERT_FALSE(openTable(mutated(7, 33), "FWAL", info));
    std::vector<uint8_t> empty = t; empty[8] = 0; empty[9] = 0;
    TEST_ASSERT_FALSE(openTable(empty, "FWAL", info));                   // count 0
}

void test_finds_every_entry_exactly()
{
    std::vector<uint8_t> t = build("FWAL", 3, 20, 0, kAirlines);
    NameTableInfo info; TEST_ASSERT_TRUE(openTable(t, "FWAL", info));
    Mem m{&t};
    for (const Row &r : kAirlines)
    {
        char out[kNameTableMaxNameLen + 1] = "";
        TEST_ASSERT_TRUE_MESSAGE(findName(memRead, &m, info, r.key.c_str(), out, sizeof out), r.key.c_str());
        TEST_ASSERT_EQUAL_STRING(r.n1.c_str(), out);
    }
}

void test_search_is_case_insensitive_but_otherwise_exact()
{
    std::vector<uint8_t> t = build("FWAL", 3, 20, 0, kAirlines);
    NameTableInfo info; TEST_ASSERT_TRUE(openTable(t, "FWAL", info));
    Mem m{&t};
    char out[kNameTableMaxNameLen + 1];

    TEST_ASSERT_TRUE(findName(memRead, &m, info, "baw", out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("British Airways", out);

    TEST_ASSERT_FALSE(findName(memRead, &m, info, "ZZZ", out, sizeof out));   // absent
    TEST_ASSERT_FALSE(findName(memRead, &m, info, "BA",  out, sizeof out));   // too short: no prefix matching
    TEST_ASSERT_FALSE(findName(memRead, &m, info, "BAWX", out, sizeof out));  // too long
    TEST_ASSERT_FALSE(findName(memRead, &m, info, "",    out, sizeof out));
}

void test_two_names_per_record()
{
    std::vector<uint8_t> t = build("FWAC", 4, 16, 28,
        {{"A20N", "A320neo", "Airbus A320neo"}, {"B738", "737-800", "Boeing 737-800"},
         {"B789", "787-9", "Boeing 787-9 Dreamliner"}});
    NameTableInfo info; TEST_ASSERT_TRUE(openTable(t, "FWAC", info));
    TEST_ASSERT_EQUAL(48, info.recordLen());
    Mem m{&t};

    char s[kNameTableMaxNameLen + 1], f[kNameTableMaxNameLen + 1];
    TEST_ASSERT_TRUE(findName(memRead, &m, info, "B789", s, sizeof s, f, sizeof f));
    TEST_ASSERT_EQUAL_STRING("787-9", s);
    TEST_ASSERT_EQUAL_STRING("Boeing 787-9 Dreamliner", f);

    // The second buffer is optional.
    TEST_ASSERT_TRUE(findName(memRead, &m, info, "a20n", s, sizeof s));
    TEST_ASSERT_EQUAL_STRING("A320neo", s);
}

void test_single_name_table_clears_the_second_buffer()
{
    std::vector<uint8_t> t = build("FWAL", 3, 20, 0, kAirlines);
    NameTableInfo info; TEST_ASSERT_TRUE(openTable(t, "FWAL", info));
    Mem m{&t};
    char a[kNameTableMaxNameLen + 1], b[8] = "stale";
    TEST_ASSERT_TRUE(findName(memRead, &m, info, "KLM", a, sizeof a, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("", b);
}

void test_undersized_buffers_are_refused_not_overrun()
{
    std::vector<uint8_t> t = build("FWAL", 3, 20, 0, kAirlines);
    NameTableInfo info; TEST_ASSERT_TRUE(openTable(t, "FWAL", info));
    Mem m{&t};
    char tiny[10];
    TEST_ASSERT_FALSE(findName(memRead, &m, info, "BAW", tiny, sizeof tiny));   // needs name1_len + 1
}

void test_a_truncated_table_is_a_miss()
{
    std::vector<uint8_t> t = build("FWAL", 3, 20, 0, kAirlines);
    NameTableInfo info; TEST_ASSERT_TRUE(openTable(t, "FWAL", info));
    t.resize(t.size() - 30);          // file cut short: loses UAE (last) and part of SAS
    Mem m{&t};
    char out[kNameTableMaxNameLen + 1];

    // An entry whose record was cut is a clean miss, never a read past the end ...
    TEST_ASSERT_FALSE(findName(memRead, &m, info, "UAE", out, sizeof out));
    // ... and entries in the intact part are still found.
    TEST_ASSERT_TRUE(findName(memRead, &m, info, "AAL", out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("American", out);
}

void test_a_full_width_name_has_no_terminator_on_disk()
{
    std::string twenty(20, 'x');
    std::vector<uint8_t> t = build("FWAL", 3, 20, 0, {{"AAA", twenty, ""}, {"BBB", "short", ""}});
    NameTableInfo info; TEST_ASSERT_TRUE(openTable(t, "FWAL", info));
    Mem m{&t};
    char out[kNameTableMaxNameLen + 1];
    TEST_ASSERT_TRUE(findName(memRead, &m, info, "AAA", out, sizeof out));
    TEST_ASSERT_EQUAL_STRING(twenty.c_str(), out);
}


void test_short_keys_are_space_padded_on_both_sides()
{
    // ICAO type designators run 2-4 characters: "H47" must be found in a 4-wide table
    // and must not be confused with "H470"-style neighbours.
    std::vector<uint8_t> t = build("FWAC", 4, 16, 28,
        {{"H47", "CH-47 Chinook", "Boeing CH-47 Chinook"}, {"B738", "737-800", "Boeing 737-800"},
         {"H47A", "other", "other"}, {"C17", "C-17", "Boeing C-17"}});
    NameTableInfo info; TEST_ASSERT_TRUE(openTable(t, "FWAC", info));
    Mem m{&t};
    char s[kNameTableMaxNameLen + 1], f[kNameTableMaxNameLen + 1];

    TEST_ASSERT_TRUE(findName(memRead, &m, info, "H47", s, sizeof s, f, sizeof f));
    TEST_ASSERT_EQUAL_STRING("CH-47 Chinook", s);
    TEST_ASSERT_TRUE(findName(memRead, &m, info, "h47a", s, sizeof s, f, sizeof f));
    TEST_ASSERT_EQUAL_STRING("other", s);
    TEST_ASSERT_TRUE(findName(memRead, &m, info, "C17", s, sizeof s));
    TEST_ASSERT_FALSE(findName(memRead, &m, info, "H4", s, sizeof s));      // not a prefix match
    TEST_ASSERT_FALSE(findName(memRead, &m, info, "H47AB", s, sizeof s));   // longer than the key
}

// ── the real generated tables ────────────────────────────────────────────────
// Run from the firmware/ directory, which is where PlatformIO runs a project's tests.
static bool slurp(const char *path, std::vector<uint8_t> &out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t buf[4096]; size_t n;
    out.clear();
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
    fclose(f);
    return true;
}

static void loadTable(const char *path, const char *magic, std::vector<uint8_t> &bytes, NameTableInfo &info)
{
    TEST_ASSERT_TRUE_MESSAGE(slurp(path, bytes), path);
    TEST_ASSERT_TRUE_MESSAGE(bytes.size() >= kNameTableHeaderLen, "file shorter than a header");
    TEST_ASSERT_TRUE_MESSAGE(parseNameTableHeader(bytes.data(), magic, info), "header rejected");
    // initialize() on the device refuses a table whose size is not exactly this.
    TEST_ASSERT_EQUAL_MESSAGE(nameTableBytes(info), bytes.size(), "size does not match the header");
}

static std::string field(const std::vector<uint8_t> &b, size_t at, size_t width)
{
    std::string s((const char *)&b[at], width);
    return s.substr(0, s.find('\0'));
}

static bool printableAscii(const std::string &s)
{
    for (unsigned char c : s) if (c < 32 || c > 126) return false;
    return true;
}

void test_generated_airline_table_is_well_formed()
{
    std::vector<uint8_t> t; NameTableInfo info;
    loadTable("data/airlines.bin", "FWAL", t, info);
    TEST_ASSERT_EQUAL(3, info.keyLen);
    TEST_ASSERT_EQUAL(0, info.name2Len);

    std::string prev;
    for (int i = 0; i < info.count; ++i)
    {
        const size_t at = kNameTableHeaderLen + (size_t)i * info.recordLen();
        const std::string key = field(t, at, info.keyLen);
        const std::string name = field(t, at + info.keyLen, info.name1Len);
        TEST_ASSERT_TRUE_MESSAGE(key > prev, ("not sorted at " + key).c_str());     // binary search depends on it
        prev = key;
        TEST_ASSERT_TRUE_MESSAGE(!name.empty() && printableAscii(name), ("bad name for " + key).c_str());
        // 15 characters is the text column beside a logo; the curated table keeps to it.
        TEST_ASSERT_TRUE_MESSAGE(name.size() <= 15, (key + ": " + name + " is over 15 characters").c_str());
    }
}

void test_generated_airline_table_covers_every_logo()
{
    std::vector<uint8_t> t; NameTableInfo info;
    loadTable("data/airlines.bin", "FWAL", t, info);
    Mem m{&t};

    DIR *d = opendir("data/logos");
    TEST_ASSERT_NOT_NULL_MESSAGE(d, "data/logos not found");
    int logos = 0;
    while (dirent *e = readdir(d))
    {
        std::string n = e->d_name;
        if (n.size() != 7 || n.substr(3) != ".bin") continue;      // "BAW.bin"
        ++logos;
        char out[kNameTableMaxNameLen + 1];
        TEST_ASSERT_TRUE_MESSAGE(findName(memRead, &m, info, n.substr(0, 3).c_str(), out, sizeof out),
                                 ("logo without an airline name: " + n).c_str());
    }
    closedir(d);
    TEST_ASSERT_TRUE_MESSAGE(logos > 100, "expected the logo set to be present");
}

void test_generated_airline_table_spot_checks()
{
    std::vector<uint8_t> t; NameTableInfo info;
    loadTable("data/airlines.bin", "FWAL", t, info);
    Mem m{&t};
    struct { const char *code, *name; } want[] = {
        {"BAW", "British Airways"}, {"SAS", "SAS"}, {"KLM", "KLM"}, {"ASL", "Air Serbia"},
        {"RYS", "Buzz"}, {"ROU", "Rouge"}, {"TGW", "Scoot"}, {"UAE", "Emirates"}, {"EZY", "easyJet"},
    };
    for (auto &w : want)
    {
        char out[kNameTableMaxNameLen + 1];
        TEST_ASSERT_TRUE_MESSAGE(findName(memRead, &m, info, w.code, out, sizeof out), w.code);
        TEST_ASSERT_EQUAL_STRING(w.name, out);
    }
    char out[kNameTableMaxNameLen + 1];
    TEST_ASSERT_FALSE(findName(memRead, &m, info, "ZZZ", out, sizeof out));
}

void test_generated_aircraft_table_is_well_formed()
{
    std::vector<uint8_t> t; NameTableInfo info;
    loadTable("data/aircraft.bin", "FWAC", t, info);
    TEST_ASSERT_EQUAL(4, info.keyLen);
    TEST_ASSERT_TRUE(info.name1Len > 0 && info.name2Len > 0);

    std::string prev;
    for (int i = 0; i < info.count; ++i)
    {
        const size_t at = kNameTableHeaderLen + (size_t)i * info.recordLen();
        const std::string key   = field(t, at, info.keyLen);
        const std::string shortN = field(t, at + info.keyLen, info.name1Len);
        const std::string fullN  = field(t, at + info.keyLen + info.name1Len, info.name2Len);
        TEST_ASSERT_TRUE_MESSAGE(key > prev, ("not sorted at " + key).c_str());
        prev = key;
        TEST_ASSERT_TRUE_MESSAGE(!shortN.empty() && !fullN.empty() &&
                                 printableAscii(shortN) && printableAscii(fullN), ("bad names for " + key).c_str());
        TEST_ASSERT_TRUE_MESSAGE(shortN.size() <= 14, (key + ": short name over 14 characters").c_str());
        TEST_ASSERT_TRUE_MESSAGE(fullN.size() <= 28, (key + ": full name over 28 characters").c_str());
    }
}

// airports.bin is not a name table: version 2 of its own layout, with a position after each
// name.  Read here so the generator and AirportNameStore cannot drift apart unnoticed.
struct AirportTable
{
    std::vector<uint8_t> bytes;
    size_t nameLen = 0, recordLen = 0, count = 0;
    std::string icao(size_t i) const { return std::string((const char *)&bytes[8 + i * recordLen], 4); }
    std::string name(size_t i) const
    {
        const char *p = (const char *)&bytes[8 + i * recordLen + 4];
        return std::string(p, strnlen(p, nameLen));
    }
    void position(size_t i, double &lat, double &lon) const
    {
        const uint8_t *p = &bytes[8 + i * recordLen + 4 + nameLen];
        lat = (int16_t)(p[0] | (p[1] << 8)) / 100.0;
        lon = (int16_t)(p[2] | (p[3] << 8)) / 100.0;
    }
    long find(const char *code) const
    {
        for (size_t i = 0; i < count; ++i) if (icao(i) == code) return (long)i;
        return -1;
    }
};

static AirportTable loadAirports()
{
    AirportTable t;
    std::vector<uint8_t> raw;
    NameTableInfo unused;
    FILE *f = fopen("data/airports.bin", "rb");
    if (!f) f = fopen("firmware/data/airports.bin", "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, "cannot open data/airports.bin");
    uint8_t buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) raw.insert(raw.end(), buf, buf + n);
    fclose(f);
    TEST_ASSERT_TRUE(raw.size() > 8);
    TEST_ASSERT_EQUAL_MEMORY("FWAP", raw.data(), 4);
    TEST_ASSERT_EQUAL_MESSAGE(2, raw[4], "airports.bin version");
    t.nameLen   = raw[5];
    t.count     = (size_t)raw[6] | ((size_t)raw[7] << 8);
    t.recordLen = 4 + t.nameLen + 4;
    TEST_ASSERT_EQUAL_MESSAGE(8 + t.count * t.recordLen, raw.size(), "airports.bin size");
    t.bytes = std::move(raw);
    return t;
}

void test_generated_airports_table_is_well_formed_with_positions()
{
    const AirportTable t = loadAirports();
    TEST_ASSERT_TRUE(t.count > 3000);
    std::string prev;
    for (size_t i = 0; i < t.count; ++i)
    {
        const std::string key = t.icao(i);
        TEST_ASSERT_TRUE_MESSAGE(key > prev, ("not sorted at " + key).c_str());
        prev = key;
        TEST_ASSERT_TRUE_MESSAGE(!t.name(i).empty() && printableAscii(t.name(i)), ("bad name for " + key).c_str());
        double lat, lon;
        t.position(i, lat, lon);
        TEST_ASSERT_TRUE_MESSAGE(lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180,
                                 (key + ": position out of range").c_str());
        TEST_ASSERT_TRUE_MESSAGE(!(lat == 0 && lon == 0), (key + ": position is 0,0").c_str());
    }
}

void test_generated_airports_table_names_the_extras()
{
    const AirportTable t = loadAirports();
    const long i = t.find("EGNH");
    TEST_ASSERT_TRUE_MESSAGE(i >= 0, "Blackpool (EGNH) is missing");
    TEST_ASSERT_EQUAL_STRING("Blackpool", t.name((size_t)i).c_str());

    // The local airfields added by hand: Woodvale, White Waltham, Blackbushe, Denham, Booker.
    const char *const local[] = {"EGOW", "EGLM", "EGLK", "EGLD", "EGTB"};
    for (const char *icao : local)
        TEST_ASSERT_TRUE_MESSAGE(t.find(icao) >= 0, icao);
}

void test_generated_airports_table_positions_spot_checks()
{
    const AirportTable t = loadAirports();
    struct Case { const char *icao; double lat, lon; };
    // Manchester, Isle of Man, Detroit, Cincinnati, Sydney (negative signs in both axes).
    const Case cases[] = {
        {"EGCC", 53.35, -2.28}, {"EGNS", 54.08, -4.62}, {"KDTW", 42.21, -83.35},
        {"KCVG", 39.05, -84.67}, {"YSSY", -33.95, 151.18},
        // Blackpool and Farnborough have no scheduled service: they are in tools/data/airport_extras.csv.
        {"EGNH", 53.77, -3.03}, {"EGLF", 51.28, -0.78},
    };
    for (const Case &c : cases)
    {
        const long i = t.find(c.icao);
        TEST_ASSERT_TRUE_MESSAGE(i >= 0, c.icao);
        double lat, lon;
        t.position((size_t)i, lat, lon);
        TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.02, c.lat, lat, c.icao);
        TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.02, c.lon, lon, c.icao);
    }
}

void test_generated_aircraft_table_spot_checks()
{
    std::vector<uint8_t> t; NameTableInfo info;
    loadTable("data/aircraft.bin", "FWAC", t, info);
    Mem m{&t};
    struct { const char *code, *shortN, *fullN; } want[] = {
        {"A20N", "A320neo", "Airbus A320neo"},   {"A21N", "A321neo", "Airbus A321neo"},
        {"B738", "737-800", "Boeing 737-800"},   {"B38M", "737 MAX 8", "Boeing 737 MAX 8"},
        {"E75L", "E175", "Embraer E175"},        {"CRJ9", "CRJ-900", "Bombardier CRJ-900"},
        {"BCS3", "A220-300", "Airbus A220-300"}, {"AT76", "ATR 72-600", "ATR 72-600"},
        {"H47",  "CH-47 Chinook", "Boeing CH-47 Chinook"},   // a 3-character designator
        {"C172", "Cessna 172", "Cessna 172"},
        // general aviation, helicopters and military, which the table has to cover because
        // GA and military flights now get names too
        {"R44",  "Robinson R44", "Robinson R44"},       {"AS50", "AS350 Squirrel", "Airbus AS350 Squirrel"},
        {"B407", "Bell 407", "Bell 407"},               {"P28R", "PA-28R Arrow", "Piper PA-28R Arrow"},
        {"S22T", "Cirrus SR22T", "Cirrus SR22T"},       {"EUFI", "Typhoon", "Eurofighter Typhoon"},
        {"H60",  "Black Hawk", "Sikorsky UH-60 Black Hawk"}, {"RV7", "Vans RV-7", "Vans RV-7"},
        {"M20P", "Mooney M20", "Mooney M20"},           {"GLID", "Glider", "Glider"},
    };
    for (auto &w : want)
    {
        char s[kNameTableMaxNameLen + 1], f[kNameTableMaxNameLen + 1];
        TEST_ASSERT_TRUE_MESSAGE(findName(memRead, &m, info, w.code, s, sizeof s, f, sizeof f), w.code);
        TEST_ASSERT_EQUAL_STRING(w.shortN, s);
        TEST_ASSERT_EQUAL_STRING(w.fullN, f);
    }
    char s[kNameTableMaxNameLen + 1];
    TEST_ASSERT_FALSE(findName(memRead, &m, info, "XXXX", s, sizeof s));
}


void test_generated_aircraft_table_covers_the_common_ga_fleet()
{
    // The most numerous general-aviation, helicopter and sport types in the world's registered
    // fleet.  If one of these ever drops out of the table, a common aircraft goes back to
    // showing a bare code.
    std::vector<uint8_t> t; NameTableInfo info;
    loadTable("data/aircraft.bin", "FWAC", t, info);
    Mem m{&t};
    const char *common[] = {
        "C150","C152","C172","C182","C206","C210","C177","C180","C185","C170","C140","C310","C337","C340","C421",
        "PA18","P28A","P28B","P28R","PA32","P32R","PA24","PA22","PA34","PA38","PA46","PA31","J3",
        "BE35","BE36","BE33","BE58","BE20","BE9L","B350","M20P","M20T","AA5","AA1","BL8","CH7A","CH7B","TAYB",
        "SR20","SR22","S22T","DV20","DA40","DA42","DA62","TBM7","TBM9","PC12","DR40","TB20",
        "R22","R44","R66","B06","B407","B412","AS50","EC45","EC35","A109","H500","S76","H60",
        "RV6","RV7","RV8","RV9","RV10","RV12","E300","SLG4","GLAS","LGEZ","ULAC","GLID","BALL",
        "C525","C25A","C56X","C680","LJ45","GLF4","GLF5","GL5T","CL35","FA7X","E55P","PC24","SF50",
        "EUFI","F16","F35","C17","C130","TEX2","T38","P8","V22","H47","H64",
    };
    for (const char *code : common)
    {
        char s[kNameTableMaxNameLen + 1];
        TEST_ASSERT_TRUE_MESSAGE(findName(memRead, &m, info, code, s, sizeof s),
                                 (std::string("missing from the aircraft table: ") + code).c_str());
    }
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_header_geometry_and_size);
    RUN_TEST(test_header_rejects_the_wrong_table_and_bad_geometry);
    RUN_TEST(test_finds_every_entry_exactly);
    RUN_TEST(test_search_is_case_insensitive_but_otherwise_exact);
    RUN_TEST(test_two_names_per_record);
    RUN_TEST(test_single_name_table_clears_the_second_buffer);
    RUN_TEST(test_undersized_buffers_are_refused_not_overrun);
    RUN_TEST(test_a_truncated_table_is_a_miss);
    RUN_TEST(test_a_full_width_name_has_no_terminator_on_disk);
    RUN_TEST(test_short_keys_are_space_padded_on_both_sides);
    RUN_TEST(test_generated_airline_table_is_well_formed);
    RUN_TEST(test_generated_airline_table_covers_every_logo);
    RUN_TEST(test_generated_airline_table_spot_checks);
    RUN_TEST(test_generated_aircraft_table_is_well_formed);
    RUN_TEST(test_generated_aircraft_table_spot_checks);
    RUN_TEST(test_generated_airports_table_is_well_formed_with_positions);
    RUN_TEST(test_generated_airports_table_names_the_extras);
    RUN_TEST(test_generated_airports_table_positions_spot_checks);
    RUN_TEST(test_generated_aircraft_table_covers_the_common_ga_fleet);
    return UNITY_END();
}
