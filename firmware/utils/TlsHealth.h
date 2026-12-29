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

    // How many TLS connects have failed for want of memory since boot.
    uint32_t allocFailures();

    // True when a TLS connect failed for lack of memory within the last `ms`.
    bool allocFailedWithin(uint32_t ms);

    // The heap a TLS session can actually use: the 8-bit-addressable heap.  ESP.getFreeHeap() and
    // ESP.getMaxAllocHeap() also count memory that is only word-addressable, which no TLS or
    // string allocation can touch, so they read 100 KB free and a 45 KB block while TLS is failing
    // for want of 17 KB.  `lowWater` is the least free this heap has ever been.
    struct Heap8
    {
        uint32_t free;
        uint32_t largest;
        uint32_t blocks;
        uint32_t lowWater;
    };
    Heap8 heap8();

    // How many 16.8 KB record buffers can be allocated right now (a session needs 2).  Allocates
    // and frees them at once, so it costs microseconds and changes nothing.
    uint8_t sessionsFit();

    // Polls sessionsFit() every 50 ms for up to `maxMs` and returns true as soon as `needed`
    // record buffers fit.  The largest free block moves by 10+ KB within seconds as other tasks
    // allocate and free, so a connect that failed for want of memory can find room a moment
    // later.  Blocks the calling task, as the failed connect it follows already did.
    bool waitForSessions(uint8_t needed, uint32_t maxMs);

    // For the one retry after a failed connect.  Waits `otherWaitMs` first if the failure was not
    // for want of memory (a network hiccup: give it a moment), then waits up to `memWaitMs` for room
    // for two record buffers, since a failed connect leaves the heap no better and a buffer the
    // caller took before connecting may have used up the margin.  Returns true if there is room to
    // try again; when it returns false it has logged why, with the heap summary.  Blocks the caller.
    bool settleBeforeRetry(bool failedForMemory, uint32_t otherWaitMs = 1500, uint32_t memWaitMs = 4000);

    // One line: free bytes, largest block, free-block count, and how many 16.8 KB
    // buffers can be allocated right now (a TLS session needs two).  The probe
    // allocates and frees them again at once.
    String heapSummary();

    // One log line "[ota] heap after <stage>: ..." for finding which step of a job holds the memory.
    void logStage(const char *stage);
}
