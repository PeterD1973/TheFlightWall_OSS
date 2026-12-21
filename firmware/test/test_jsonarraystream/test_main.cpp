/*
Host tests for utils/JsonArrayStream.h: reading tar1090's aircraft array one element at a time.

Run with:  pio test -e native
*/
#include <unity.h>
#include <sstream>
#include <string>
#include <vector>
#include "utils/JsonArrayStream.h"

using namespace JsonArrayStream;

void setUp() {}
void tearDown() {}

static JsonDocument makeFilter()
{
    JsonDocument f;
    f["hex"] = true;
    f["flight"] = true;
    f["lat"] = true;
    f["alt_baro"] = true;
    return f;
}

struct Result
{
    std::vector<std::string> hexes;
    Next end = Next::Error;
    bool found = false;
};

static Result run(const std::string &json, const char *key = "aircraft")
{
    std::istringstream in(json);
    Result r;
    r.found = seekArray(in, key);
    if (!r.found) return r;
    JsonDocument filter = makeFilter();
    JsonDocument el;
    bool first = true;
    Next n;
    while ((n = nextElement(in, el, filter, first)) == Next::Element)
    {
        first = false;
        r.hexes.push_back(el["hex"] | "?");
    }
    r.end = n;
    return r;
}

void test_it_reads_every_element_in_order()
{
    Result r = run(R"({"now":1.5,"messages":10,"aircraft":[{"hex":"a1"},{"hex":"b2"},{"hex":"c3"}]})");
    TEST_ASSERT_TRUE(r.found);
    TEST_ASSERT_EQUAL(3, (int)r.hexes.size());
    TEST_ASSERT_EQUAL_STRING("a1", r.hexes[0].c_str());
    TEST_ASSERT_EQUAL_STRING("c3", r.hexes[2].c_str());
    TEST_ASSERT_TRUE(r.end == Next::End);
}

void test_it_applies_the_filter_to_each_element()
{
    std::istringstream in(R"({"aircraft":[{"hex":"a1","lat":51.5,"junk":[1,2,3],"mlat":["lat"],"alt_baro":"ground"}]})");
    TEST_ASSERT_TRUE(seekArray(in, "aircraft"));
    JsonDocument filter = makeFilter(), el;
    TEST_ASSERT_TRUE(nextElement(in, el, filter, true) == Next::Element);
    TEST_ASSERT_TRUE(el["junk"].isNull());
    TEST_ASSERT_TRUE(el["mlat"].isNull());
    TEST_ASSERT_EQUAL_DOUBLE(51.5, el["lat"].as<double>());
    TEST_ASSERT_EQUAL_STRING("ground", el["alt_baro"].as<const char *>());   // the string form survives
}

void test_it_copes_with_spaces_around_the_key_and_between_elements()
{
    Result r = run("{ \"now\" : 1.5,\n  \"aircraft\" : [\n  { \"hex\" : \"a1\" },\n  { \"hex\" : \"b2\" }\n ]\n}");
    TEST_ASSERT_TRUE(r.found);
    TEST_ASSERT_EQUAL(2, (int)r.hexes.size());
    TEST_ASSERT_TRUE(r.end == Next::End);
}

void test_an_empty_array_is_not_an_error()
{
    Result r = run(R"({"aircraft":[]})");
    TEST_ASSERT_TRUE(r.found);
    TEST_ASSERT_EQUAL(0, (int)r.hexes.size());
    TEST_ASSERT_TRUE(r.end == Next::End);
    r = run(R"({"aircraft": [ ] })");
    TEST_ASSERT_EQUAL(0, (int)r.hexes.size());
    TEST_ASSERT_TRUE(r.end == Next::End);
}

void test_the_key_text_used_as_a_value_is_skipped()
{
    Result r = run(R"({"note":"aircraft","other":"aircraft", "aircraft":[{"hex":"zz"}]})");
    TEST_ASSERT_TRUE(r.found);
    TEST_ASSERT_EQUAL(1, (int)r.hexes.size());
    TEST_ASSERT_EQUAL_STRING("zz", r.hexes[0].c_str());
}

void test_a_missing_key_is_reported()
{
    Result r = run(R"({"now":1,"planes":[{"hex":"a1"}]})");
    TEST_ASSERT_FALSE(r.found);
}

void test_a_truncated_stream_is_an_error_not_a_clean_end()
{
    Result r = run(R"({"aircraft":[{"hex":"a1"},{"hex":"b2"},{"hex":"c)");
    TEST_ASSERT_TRUE(r.found);
    TEST_ASSERT_TRUE(r.end == Next::Error);
    r = run(R"({"aircraft":[{"hex":"a1"},)");
    TEST_ASSERT_TRUE(r.end == Next::Error);
    r = run(R"({"aircraft":[{"hex":"a1"})");   // cut after an element, before ',' or ']'
    TEST_ASSERT_TRUE(r.end == Next::Error);
}

void test_nested_brackets_inside_an_element_do_not_end_the_array()
{
    Result r = run(R"({"aircraft":[{"hex":"a1","mlat":[1,[2]],"tisb":["x"]},{"hex":"b2"}],"after":1})");
    TEST_ASSERT_EQUAL(2, (int)r.hexes.size());
    TEST_ASSERT_TRUE(r.end == Next::End);
}

void test_text_after_the_array_is_never_needed()
{
    Result r = run(R"({"aircraft":[{"hex":"a1"}],"junk":)");   // body cut after the array closed
    TEST_ASSERT_EQUAL(1, (int)r.hexes.size());
    TEST_ASSERT_TRUE(r.end == Next::End);
}

void test_a_large_array_streams_through_one_small_document()
{
    std::string j = R"({"aircraft":[)";
    for (int i = 0; i < 500; ++i)
    {
        if (i) j += ',';
        j += "{\"hex\":\"" + std::to_string(100000 + i) + "\",\"flight\":\"ABC" + std::to_string(i) + "   \",\"lat\":51.1,\"lon\":-0.2}";
    }
    j += "]}";
    Result r = run(j);
    TEST_ASSERT_EQUAL(500, (int)r.hexes.size());
    TEST_ASSERT_EQUAL_STRING("100499", r.hexes.back().c_str());
    TEST_ASSERT_TRUE(r.end == Next::End);
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_it_reads_every_element_in_order);
    RUN_TEST(test_it_applies_the_filter_to_each_element);
    RUN_TEST(test_it_copes_with_spaces_around_the_key_and_between_elements);
    RUN_TEST(test_an_empty_array_is_not_an_error);
    RUN_TEST(test_the_key_text_used_as_a_value_is_skipped);
    RUN_TEST(test_a_missing_key_is_reported);
    RUN_TEST(test_a_truncated_stream_is_an_error_not_a_clean_end);
    RUN_TEST(test_nested_brackets_inside_an_element_do_not_end_the_array);
    RUN_TEST(test_text_after_the_array_is_never_needed);
    RUN_TEST(test_a_large_array_streams_through_one_small_document);
    return UNITY_END();
}
