/*
Host tests for utils/LogRing.h: the fixed-size log ring behind /api/log.

Run with:  pio test -e native
*/
#include <unity.h>
#include <string>
#include <vector>
#include "utils/LogRing.h"

void setUp() {}
void tearDown() {}

static void push(LogRing &r, const std::string &s) { r.push(s.data(), s.size()); }

// Reads every line from `cursor`, returning them and the cursor to continue from.
static std::vector<std::string> drain(const LogRing &r, uint32_t cursor, uint32_t &next)
{
    std::vector<std::string> out;
    char buf[LogRing::kMaxLine + 1];
    size_t len;
    uint32_t seq;
    next = cursor;
    while (r.read(next, buf, sizeof buf, len, seq))
    {
        out.emplace_back(buf, len);
        next = seq + 1;
    }
    return out;
}

void test_lines_come_back_in_order_with_sequence_numbers()
{
    char store[512];
    LogRing r(store, sizeof store);
    push(r, "one");
    push(r, "two");
    push(r, "three");
    uint32_t next;
    auto v = drain(r, 0, next);
    TEST_ASSERT_EQUAL(3, (int)v.size());
    TEST_ASSERT_EQUAL_STRING("one", v[0].c_str());
    TEST_ASSERT_EQUAL_STRING("three", v[2].c_str());
    TEST_ASSERT_EQUAL_UINT32(3, next);
    TEST_ASSERT_EQUAL_UINT32(0, r.baseSeq());
}

void test_a_cursor_returns_only_newer_lines()
{
    char store[512];
    LogRing r(store, sizeof store);
    push(r, "a"); push(r, "b"); push(r, "c");
    uint32_t next;
    auto v = drain(r, 2, next);
    TEST_ASSERT_EQUAL(1, (int)v.size());
    TEST_ASSERT_EQUAL_STRING("c", v[0].c_str());
    push(r, "d");
    v = drain(r, next, next);
    TEST_ASSERT_EQUAL(1, (int)v.size());
    TEST_ASSERT_EQUAL_STRING("d", v[0].c_str());
}

void test_the_oldest_lines_are_dropped_when_full()
{
    char store[64];            // each "line-NN" entry costs 2 + 7 = 9 bytes: 7 fit
    LogRing r(store, sizeof store);
    for (int i = 0; i < 20; ++i)
        push(r, "line-" + std::string(i < 10 ? "0" : "") + std::to_string(i));
    TEST_ASSERT_LESS_OR_EQUAL(sizeof store, r.bytesUsed());
    uint32_t next;
    auto v = drain(r, 0, next);
    TEST_ASSERT_EQUAL((int)r.lineCount(), (int)v.size());
    TEST_ASSERT_EQUAL_STRING("line-19", v.back().c_str());
    TEST_ASSERT_EQUAL_UINT32(20, next);
    TEST_ASSERT_EQUAL_UINT32(20 - r.lineCount(), r.baseSeq());
    // The survivors are the newest ones, contiguous.
    for (size_t i = 0; i < v.size(); ++i)
        TEST_ASSERT_EQUAL_STRING(("line-" + std::to_string(20 - v.size() + i)).c_str(), v[i].c_str());
}

void test_a_cursor_that_fell_off_the_back_skips_ahead()
{
    char store[64];
    LogRing r(store, sizeof store);
    for (int i = 0; i < 30; ++i) push(r, "x" + std::to_string(i));
    uint32_t next;
    auto v = drain(r, 0, next);            // line 0 is long gone
    TEST_ASSERT_TRUE(v.size() > 0);
    TEST_ASSERT_EQUAL_UINT32(30, next);
    TEST_ASSERT_EQUAL_STRING("x29", v.back().c_str());
}

void test_wrapping_around_the_end_of_the_buffer_keeps_lines_intact()
{
    char store[50];
    LogRing r(store, sizeof store);
    for (int i = 0; i < 200; ++i)
    {
        std::string s = "wrap-line-" + std::to_string(i) + "-" + std::string(i % 7, 'z');
        push(r, s);
        uint32_t next;
        auto v = drain(r, r.nextSeq() - 1, next);
        TEST_ASSERT_EQUAL(1, (int)v.size());
        TEST_ASSERT_EQUAL_STRING(s.c_str(), v[0].c_str());
    }
}

void test_a_prefix_and_body_are_joined()
{
    char store[128];
    LogRing r(store, sizeof store);
    r.push("[12:00:00] ", 11, "hello", 5);
    uint32_t next;
    auto v = drain(r, 0, next);
    TEST_ASSERT_EQUAL_STRING("[12:00:00] hello", v[0].c_str());
}

void test_an_overlong_line_is_cut_not_lost()
{
    char store[1024];
    LogRing r(store, sizeof store);
    std::string big(1000, 'q');
    r.push("[12:00:00] ", 11, big.data(), big.size());
    uint32_t next;
    auto v = drain(r, 0, next);
    TEST_ASSERT_EQUAL(1, (int)v.size());
    TEST_ASSERT_EQUAL((int)LogRing::kMaxLine, (int)v[0].size());
    TEST_ASSERT_EQUAL_STRING_LEN("[12:00:00] qqq", v[0].c_str(), 14);
}

void test_a_line_bigger_than_the_buffer_still_works()
{
    char store[16];
    LogRing r(store, sizeof store);
    std::string big(100, 'k');
    push(r, big);
    uint32_t next;
    auto v = drain(r, 0, next);
    TEST_ASSERT_EQUAL(1, (int)v.size());
    TEST_ASSERT_EQUAL(14, (int)v[0].size());   // 16 minus the 2-byte header
}

void test_the_reader_truncates_to_the_output_buffer()
{
    char store[128];
    LogRing r(store, sizeof store);
    push(r, "abcdefghij");
    char out[5];
    size_t len;
    uint32_t seq;
    TEST_ASSERT_TRUE(r.read(0, out, sizeof out, len, seq));
    TEST_ASSERT_EQUAL(4, (int)len);
    TEST_ASSERT_EQUAL_STRING("abcd", out);
}

void test_an_empty_ring_and_a_future_cursor_return_nothing()
{
    char store[64];
    LogRing r(store, sizeof store);
    char out[16];
    size_t len;
    uint32_t seq;
    TEST_ASSERT_FALSE(r.read(0, out, sizeof out, len, seq));
    push(r, "a");
    TEST_ASSERT_FALSE(r.read(5, out, sizeof out, len, seq));   // page kept a cursor across a reboot
}

void test_empty_lines_are_kept()
{
    char store[64];
    LogRing r(store, sizeof store);
    push(r, "");
    push(r, "x");
    uint32_t next;
    auto v = drain(r, 0, next);
    TEST_ASSERT_EQUAL(2, (int)v.size());
    TEST_ASSERT_EQUAL(0, (int)v[0].size());
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_lines_come_back_in_order_with_sequence_numbers);
    RUN_TEST(test_a_cursor_returns_only_newer_lines);
    RUN_TEST(test_the_oldest_lines_are_dropped_when_full);
    RUN_TEST(test_a_cursor_that_fell_off_the_back_skips_ahead);
    RUN_TEST(test_wrapping_around_the_end_of_the_buffer_keeps_lines_intact);
    RUN_TEST(test_a_prefix_and_body_are_joined);
    RUN_TEST(test_an_overlong_line_is_cut_not_lost);
    RUN_TEST(test_a_line_bigger_than_the_buffer_still_works);
    RUN_TEST(test_the_reader_truncates_to_the_output_buffer);
    RUN_TEST(test_an_empty_ring_and_a_future_cursor_return_nothing);
    RUN_TEST(test_empty_lines_are_kept);
    return UNITY_END();
}
