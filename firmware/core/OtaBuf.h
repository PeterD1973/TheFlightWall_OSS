#pragma once
/*
Purpose: A fixed download buffer for the small OTA files (manifest, signature, logo index,
logos).  Shared by OtaUpdater and OtaDataJob.

It is taken with malloc BEFORE the connection is opened.  This build has no C++ exceptions,
so a std::string that has to grow while a TLS session holds most of the heap does not throw:
it aborts the whole device (seen on the wall: bad_alloc in append, 2026-12-18).
*/

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace OtaBuf
{
    struct Buf
    {
        uint8_t *p = nullptr;
        size_t   n = 0;
        size_t   cap = 0;
        bool     over = false;
        Buf() = default;
        Buf(const Buf &) = delete;
        Buf &operator=(const Buf &) = delete;
        ~Buf() { free(p); }
        bool alloc(size_t c)
        {
            free(p);
            p = (uint8_t *)malloc(c ? c : 1);
            n = 0;
            over = false;
            cap = p ? c : 0;
            return p != nullptr;
        }
        void reset() { n = 0; over = false; }
        /** Give back the unused tail, so a big buffer does not sit in the middle of the heap while
         *  a TLS session looks for two 16 KB blocks. */
        void shrinkToFit()
        {
            if (p && n < cap)
            {
                uint8_t *q = (uint8_t *)realloc(p, n ? n : 1);
                if (q)
                {
                    p = q;
                    cap = n;
                }
            }
        }
        void release() { free(p); p = nullptr; n = cap = 0; over = false; }
    };

    /** HttpBodySink that appends to a Buf; sets `over` (and stops copying) if it would not fit. */
    inline void bufSink(void *c, const uint8_t *d, size_t n)
    {
        Buf &b = *(Buf *)c;
        if (b.over)
            return;
        if (b.n + n > b.cap)
        {
            b.over = true;
            return;
        }
        memcpy(b.p + b.n, d, n);
        b.n += n;
    }
}
