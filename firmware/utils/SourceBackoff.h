#pragma once
/*
Purpose: Stay away from a source that has refused us.

CircuitBreaker pauses a source for a minute after a run of failures, which suits a flaky
host.  It does not suit one that has said "no" on purpose — an unofficial feed answering 403
or 429 — because a minute later we would ask again, and again, which is how addresses get
banned.  This blocks the source for a long time after a refusal, and for longer each time
it refuses again straight afterwards, until a request succeeds.

Arduino-free, with the clock passed in, so it can be tested on the host.  Times are
milliseconds from a free-running 32-bit counter (millis()); wrap-around is handled.
*/

#include <stdint.h>

class SourceBackoff
{
public:
    explicit SourceBackoff(uint32_t firstBlockMs = 15UL * 60 * 1000,
                           uint32_t maxBlockMs   = 2UL * 60 * 60 * 1000)
        : _firstMs(firstBlockMs), _maxMs(maxBlockMs), _nextMs(firstBlockMs) {}

    // True while requests should not be made.  Reaching the end of the block lifts it, but
    // the next refusal then blocks for twice as long; only a success resets that.
    bool blocked(uint32_t nowMs) const
    {
        return _active && (int32_t)(_until - nowMs) > 0;
    }

    uint32_t remainingMs(uint32_t nowMs) const
    {
        return blocked(nowMs) ? (uint32_t)(_until - nowMs) : 0;
    }

    // The source refused us.  Returns how long it is now blocked for, in milliseconds.
    uint32_t recordRefused(uint32_t nowMs)
    {
        const uint32_t block = _nextMs;
        _active = true;
        _until  = nowMs + block;
        _nextMs = (block >= _maxMs / 2) ? _maxMs : block * 2;
        return block;
    }

    // A request got through.
    void recordSuccess()
    {
        _active = false;
        _nextMs = _firstMs;
    }

private:
    // Not _max / _min: Arduino defines those as function-like macros.
    uint32_t _firstMs, _maxMs, _nextMs;
    uint32_t _until  = 0;
    bool     _active = false;
};
