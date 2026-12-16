#pragma once
/*
Purpose: Clean up an API key before it is stored or sent as an HTTP header value.

A key pasted from a web page or an email often carries a trailing space or newline.
Sent as-is in a header, a newline would also end the header early, so only printable,
non-space ASCII (0x21-0x7E) is kept and everything else is dropped.  Arduino-free so
host tests can run it.
*/

#include <cstddef>

// Copies the usable characters of `in` into `out` (NUL-terminated, at most outSize-1
// characters).  Returns the length written.  A null `in` gives an empty key.
inline size_t sanitizeApiKey(const char *in, char *out, size_t outSize)
{
    if (outSize == 0)
        return 0;
    size_t n = 0;
    if (in)
    {
        for (; *in && n + 1 < outSize; ++in)
        {
            const unsigned char c = (unsigned char)*in;
            if (c >= 0x21 && c <= 0x7E)
                out[n++] = (char)c;
        }
    }
    out[n] = '\0';
    return n;
}
