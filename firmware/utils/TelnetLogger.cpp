/*
Purpose: TelnetLogger — Serial mirror + ring-buffer for the web log panel.
Lines are accumulated character-by-character until '\n', then copied into a fixed
byte ring (utils/LogRing.h); the oldest lines are evicted when it is full.  Nothing
here allocates after boot.
*/
#include "utils/TelnetLogger.h"
#include "config/RuntimeConfig.h"
#include <time.h>

TelnetLogger Log;

// ---------------------------------------------------------------------------

// One block for the ring, taken at static-init time while the heap is still whole.
// If that ever fails the ring is zero-sized: Serial still works, the web log is empty.
static char *allocRing(size_t n) { return static_cast<char *>(malloc(n)); }

TelnetLogger::TelnetLogger()
    : _ring(allocRing(RING_BYTES), RING_BYTES),
      _mutex(xSemaphoreCreateMutex())
{}

// ---------------------------------------------------------------------------
// Timestamp helper
// ---------------------------------------------------------------------------

// Writes "[HH:MM:SS] " (local time) into buf (must be ≥ 12 bytes).
// Falls back to "[--:--:--] " if NTP has not yet synced.
static void makeTimestamp(char *buf, size_t bufLen)
{
    struct tm tmBuf;
    if (!currentLocalTime(tmBuf))   // NTP not yet synced (or conversion failed)
    {
        strncpy(buf, "[--:--:--] ", bufLen);
        buf[bufLen - 1] = '\0';
        return;
    }
    snprintf(buf, bufLen, "[%02d:%02d:%02d] ",
             tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
}

// ---------------------------------------------------------------------------
// Private helpers (always called with _mutex held)
// ---------------------------------------------------------------------------

void TelnetLogger::pushLine()
{
    // Prepend a timestamp to the stored line so the web log panel shows it too
    char ts[12];
    makeTimestamp(ts, sizeof(ts));
    _ring.push(ts, strlen(ts), _line, _lineLen);
    _lineLen = 0;
}

// Core single-byte write — handles timestamp injection and line accumulation.
void TelnetLogger::writeByte(uint8_t c)
{
    if (_lineStart && c != '\n')
    {
        // First real character of a new line: emit timestamp on Serial
        char ts[12];
        makeTimestamp(ts, sizeof(ts));
        Serial.print(ts);
        _lineStart = false;
        // Note: the timestamp is NOT added to the line buffer — pushLine() prepends it
        // when the line is stored, so we don't hold it twice.
    }

    Serial.write(c);

    if (c == '\n')
    {
        pushLine();
        _lineStart = true;
    }
    else if (_lineLen < kBodyMax)
    {
        _line[_lineLen++] = (char)c;   // anything past the cap is dropped here only; Serial got it
    }
}

// ---------------------------------------------------------------------------
// Public Print overrides
// ---------------------------------------------------------------------------

size_t TelnetLogger::write(uint8_t c)
{
    if (_mutex) xSemaphoreTake(_mutex, portMAX_DELAY);
    writeByte(c);
    if (_mutex) xSemaphoreGive(_mutex);
    return 1;
}

size_t TelnetLogger::write(const uint8_t *buf, size_t size)
{
    // Process byte-by-byte so timestamp injection works at every line boundary.
    if (_mutex) xSemaphoreTake(_mutex, portMAX_DELAY);
    for (size_t i = 0; i < size; ++i)
        writeByte(buf[i]);
    if (_mutex) xSemaphoreGive(_mutex);
    return size;
}

bool TelnetLogger::readLine(uint32_t seq, char *out, size_t outLen,
                            size_t &len, uint32_t &readSeq) const
{
    if (_mutex) xSemaphoreTake(_mutex, portMAX_DELAY);
    const bool ok = _ring.read(seq, out, outLen, len, readSeq);
    if (_mutex) xSemaphoreGive(_mutex);
    return ok;
}

uint32_t TelnetLogger::nextSeq() const
{
    if (_mutex) xSemaphoreTake(_mutex, portMAX_DELAY);
    const uint32_t n = _ring.nextSeq();
    if (_mutex) xSemaphoreGive(_mutex);
    return n;
}
