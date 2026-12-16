/*
Host tests for utils/ApiKey.h: keys are cleaned before they are stored or sent in a
header.

Run with:  pio test -e native
*/
#include <unity.h>
#include <cstring>
#include "utils/ApiKey.h"

void setUp() {}
void tearDown() {}

static void clean(const char *in, char *out, size_t n) { sanitizeApiKey(in, out, n); }

void test_a_plain_key_is_unchanged()
{
    char out[64];
    TEST_ASSERT_EQUAL_UINT(8, sanitizeApiKey("abc123-_", out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("abc123-_", out);
}

void test_whitespace_around_a_pasted_key_is_dropped()
{
    char out[64];
    clean("  abc123 \r\n", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("abc123", out);
}

void test_a_newline_cannot_start_a_second_header()
{
    char out[64];
    clean("abc\r\nX-Evil: 1", out, sizeof out);
    TEST_ASSERT_NULL(strchr(out, '\n'));
    TEST_ASSERT_NULL(strchr(out, '\r'));
    TEST_ASSERT_NULL(strchr(out, ' '));
}

void test_blank_or_missing_gives_an_empty_key()
{
    char out[8] = "junk";
    TEST_ASSERT_EQUAL_UINT(0, sanitizeApiKey("", out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("", out);
    strcpy(out, "junk");
    TEST_ASSERT_EQUAL_UINT(0, sanitizeApiKey("   ", out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("", out);
    strcpy(out, "junk");
    TEST_ASSERT_EQUAL_UINT(0, sanitizeApiKey(nullptr, out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("", out);
}

void test_a_long_key_is_cut_to_fit_and_still_terminated()
{
    char out[5];
    TEST_ASSERT_EQUAL_UINT(4, sanitizeApiKey("abcdefgh", out, sizeof out));
    TEST_ASSERT_EQUAL_STRING("abcd", out);
}

void test_non_ascii_bytes_are_dropped()
{
    char out[16];
    clean("ab\xC3\xA9" "cd", out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("abcd", out);
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_plain_key_is_unchanged);
    RUN_TEST(test_whitespace_around_a_pasted_key_is_dropped);
    RUN_TEST(test_a_newline_cannot_start_a_second_header);
    RUN_TEST(test_blank_or_missing_gives_an_empty_key);
    RUN_TEST(test_a_long_key_is_cut_to_fit_and_still_terminated);
    RUN_TEST(test_non_ascii_bytes_are_dropped);
    return UNITY_END();
}
