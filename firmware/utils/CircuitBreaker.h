#pragma once
/*
Purpose: Pause a flaky data source after a run of consecutive failures.

After `threshold` failures in a row every request to the source is skipped for
`blackoutMs`, which lets a rate-limiting window expire and stops a dead host from
costing a full timeout on every lookup.  A definitive answer from the server —
including a 404 "not in this database" — counts as success: the source is up.

Used through HttpJson::getJson(), which does the bookkeeping.
*/

#include <Arduino.h>
#include "utils/TelnetLogger.h"

class CircuitBreaker
{
public:
    explicit CircuitBreaker(const char *name,
                            uint8_t     threshold  = 3,
                            uint32_t    blackoutMs = 60000)
        : _name(name), _threshold(threshold), _blackoutMs(blackoutMs) {}

    // True while requests should be skipped.  Reaching the end of the blackout
    // closes the breaker again.
    bool isOpen()
    {
        if (_blackoutUntilMs && millis() < _blackoutUntilMs)
            return true;
        _blackoutUntilMs = 0;
        return false;
    }

    uint32_t remainingMs() const
    {
        return (_blackoutUntilMs && millis() < _blackoutUntilMs)
            ? _blackoutUntilMs - millis() : 0;
    }

    void recordSuccess() { _consecutiveFails = 0; }

    // Returns true when this failure is the one that opened the breaker.
    bool recordFailure()
    {
        if (++_consecutiveFails < _threshold)
            return false;
        _blackoutUntilMs = millis() + _blackoutMs;
        Log.printf("%s: %u consecutive failures — circuit open for %u s\n",
                   _name, _consecutiveFails, _blackoutMs / 1000);
        _consecutiveFails = 0;
        return true;
    }

    const char *name() const { return _name; }

private:
    const char *_name;
    uint8_t     _threshold;
    uint32_t    _blackoutMs;
    uint8_t     _consecutiveFails = 0;
    uint32_t    _blackoutUntilMs  = 0;
};
