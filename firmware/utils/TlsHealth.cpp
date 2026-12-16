#include "utils/TlsHealth.h"
#include "esp_heap_caps.h"

namespace
{
    uint32_t g_lastAllocFailMs = 0;
    bool     g_everFailed      = false;

    // One mbedTLS record buffer: MBEDTLS_SSL_MAX_CONTENT_LEN (16384) plus its framing.
    constexpr size_t kRecordBuffer = 16800;
    constexpr uint8_t kProbeMax    = 4;
}

void TlsHealth::recordAllocFailure()
{
    g_lastAllocFailMs = millis();
    g_everFailed      = true;
}

bool TlsHealth::allocFailedWithin(uint32_t ms)
{
    return g_everFailed && (uint32_t)(millis() - g_lastAllocFailMs) < ms;
}

String TlsHealth::heapSummary()
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, MALLOC_CAP_8BIT);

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

    char buf[160];
    snprintf(buf, sizeof(buf),
             "free %u B in %u blocks, largest %u B, low-water %u B, %u%s x 16.8 KB fit (a session needs 2)",
             (unsigned)info.total_free_bytes, (unsigned)info.free_blocks,
             (unsigned)info.largest_free_block, (unsigned)info.minimum_free_bytes,
             (unsigned)fit, fit == kProbeMax ? "+" : "");
    return String(buf);
}
