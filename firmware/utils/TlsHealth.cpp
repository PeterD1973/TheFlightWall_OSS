#include "utils/TlsHealth.h"
#include "esp_heap_caps.h"
#include "utils/TelnetLogger.h"

namespace
{
    uint32_t g_lastAllocFailMs = 0;
    uint32_t g_allocFailures   = 0;
    bool     g_everFailed      = false;

    // One mbedTLS record buffer: MBEDTLS_SSL_MAX_CONTENT_LEN (16384) plus its framing.
    constexpr size_t kRecordBuffer = 16800;
    constexpr uint8_t kProbeMax    = 4;
}

void TlsHealth::recordAllocFailure()
{
    g_lastAllocFailMs = millis();
    g_everFailed      = true;
    ++g_allocFailures;
}

uint32_t TlsHealth::allocFailures()
{
    return g_allocFailures;
}

bool TlsHealth::allocFailedWithin(uint32_t ms)
{
    return g_everFailed && (uint32_t)(millis() - g_lastAllocFailMs) < ms;
}

TlsHealth::Heap8 TlsHealth::heap8()
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, MALLOC_CAP_8BIT);
    return {(uint32_t)info.total_free_bytes, (uint32_t)info.largest_free_block,
            (uint32_t)info.free_blocks, (uint32_t)info.minimum_free_bytes};
}

uint8_t TlsHealth::sessionsFit()
{
    // Take as many record-sized blocks as the heap will give, then give them back.
    void   *blocks[kProbeMax] = {};
    uint8_t fit = 0;
    for (; fit < kProbeMax; ++fit)
    {
        blocks[fit] = heap_caps_malloc(kRecordBuffer, MALLOC_CAP_8BIT);
        if (!blocks[fit])
            break;
    }
    for (uint8_t i = 0; i < fit; ++i)
        heap_caps_free(blocks[i]);
    return fit;
}

bool TlsHealth::waitForSessions(uint8_t needed, uint32_t maxMs)
{
    const uint32_t start = millis();
    for (;;)
    {
        if (sessionsFit() >= needed)
            return true;
        if ((uint32_t)(millis() - start) >= maxMs)
            return false;
        delay(50);
    }
}

bool TlsHealth::settleBeforeRetry(bool failedForMemory, uint32_t otherWaitMs, uint32_t memWaitMs)
{
    if (!failedForMemory)
        delay(otherWaitMs);
    if (waitForSessions(2, memWaitMs))
        return true;
    Log.printf("TlsHealth: still no room for a TLS session after %u ms, not retrying — %s\n",
               (unsigned)memWaitMs, heapSummary().c_str());
    return false;
}

String TlsHealth::heapSummary()
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, MALLOC_CAP_8BIT);
    const uint8_t fit = sessionsFit();

    char buf[160];
    snprintf(buf, sizeof(buf),
             "free %u B in %u blocks, largest %u B, low-water %u B, %u%s x 16.8 KB fit (a session needs 2)",
             (unsigned)info.total_free_bytes, (unsigned)info.free_blocks,
             (unsigned)info.largest_free_block, (unsigned)info.minimum_free_bytes,
             (unsigned)fit, fit == kProbeMax ? "+" : "");
    return String(buf);
}

void TlsHealth::logStage(const char *stage)
{
    const Heap8 h = heap8();
    Log.printf("[ota] heap after %s: free %u, largest %u, low-water %u\n", stage, (unsigned)h.free,
               (unsigned)h.largest, (unsigned)h.lowWater);
}
