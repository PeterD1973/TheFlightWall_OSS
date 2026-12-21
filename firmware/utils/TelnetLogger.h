#pragma once

/*
Purpose: Lightweight log capture — writes to Serial and maintains a ring-buffer
of recent log lines that the web UI can stream via /api/log.

Usage:
  Log.print() / Log.println() / Log.printf() — identical call surface to Serial.
  The WebConfig class reads the ring-buffer to serve the log panel.
*/

#include <Arduino.h>
#include <freertos/semphr.h>
#include "utils/LogRing.h"

class TelnetLogger : public Print
{
public:
    TelnetLogger();

    // Heap taken once, at boot, for the retained lines (~80 typical lines).  It is a
    // single block and never grows, so logging cannot fragment the heap.
    static constexpr size_t RING_BYTES = 8192;

    // Print overrides — write to Serial AND the ring.
    size_t write(uint8_t c) override;
    size_t write(const uint8_t *buf, size_t size) override;
    using Print::write;

    // Copies the retained line numbered `seq` (or the oldest newer one) into `out`.
    // Returns false when there is nothing at or after `seq`.  On success `readSeq` is
    // the line actually read; continue from readSeq + 1.  Thread-safe, and holds the
    // lock only for the copy, so a slow web client never stalls logging.
    bool readLine(uint32_t seq, char *out, size_t outLen,
                  size_t &len, uint32_t &readSeq) const;

    // Sequence number the next line will get (what /api/log reports as the cursor
    // when there was nothing to send).
    uint32_t nextSeq() const;

private:
    // Room for the longest stored line minus the "[HH:MM:SS] " prefix.
    static constexpr size_t kBodyMax = LogRing::kMaxLine - 11;

    LogRing _ring;
    char    _line[kBodyMax];  // characters received since the last '\n'
    size_t  _lineLen = 0;

    // Protects _ring and the line buffer across tasks.  Mutable so the const
    // readers can take it.
    mutable SemaphoreHandle_t _mutex = nullptr;

    bool _lineStart = true;  // true when the next byte begins a new line

    // Internal helpers — must be called with _mutex held.
    void pushLine();
    void writeByte(uint8_t c);
};

// Global singleton — include this header and call Log.printf() etc.
extern TelnetLogger Log;
