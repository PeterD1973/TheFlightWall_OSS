#pragma once
/*
Purpose: Remember that a TLS connect has just run out of memory, and describe the
heap well enough to see why.

A TLS session needs two ~16.7 KB record buffers allocated together, so it can fail
(-32512, MBEDTLS_ERR_SSL_ALLOC_FAILED) with 100 KB free if no two blocks that size
remain.  Every HTTPS source shares the one heap, so when one has just failed this
way another would fail the same way a moment later: callers use allocFailedWithin()
to skip it, and HttpJson uses it to stop retrying, since a retry does not change the
heap.  The heap summary goes into the log at the failure so the cause — a second live
session, or fragmentation — can be told apart afterwards.
*/

#include <Arduino.h>

namespace TlsHealth
{
    // mbedTLS's "memory allocation failed" for a TLS setup.
    constexpr int kSslAllocFailed = -0x7F00;     // -32512

    void recordAllocFailure();

    // True when a TLS connect failed for lack of memory within the last `ms`.
    bool allocFailedWithin(uint32_t ms);

    // One line: free bytes, largest block, free-block count, and how many 16.8 KB
    // buffers can be allocated right now (a TLS session needs two).  The probe
    // allocates and frees them again at once.
    String heapSummary();
}
