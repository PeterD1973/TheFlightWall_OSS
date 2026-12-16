#pragma once
/*
Purpose: The decision logic for riding out a DNS outage, kept free of Arduino so it
can be tested on the host (pio test -e native).  utils/DnsHealth.cpp does the actual
lookups and acts on what this says.

Why it exists: a resolver that is configured but silent costs lwIP 7 s per lookup
(1 + 2 + 4 s of retries), and every caller that retries or falls back to a second
host multiplies that into a frozen display.  Observed in the field: after a long
healthy run the device's lookups all began timing out, and each fetch cycle froze
the loop for about 28 s.  So:

  * after a failed lookup, further lookups fail at once for `backoffMs` instead of
    each waiting out its own 7 s;
  * repeated failures climb a ladder — first try other DNS servers (the gateway,
    then public resolvers), then drop and rebuild the WiFi association, which
    also restarts DHCP and so reloads whatever DNS the router hands out;
  * the first success resets everything.

All times are millis() values; differences are taken unsigned so a wrap is harmless.
*/

#include <cstdint>

class DnsRecovery
{
public:
    enum class Action : uint8_t
    {
        None,
        SetFallbackServers,   // point lwIP at the gateway / a public resolver
        ReconnectWifi,        // last resort: re-associate and renew DHCP
    };

    struct Config
    {
        uint32_t backoffMs         = 15000;   // fail lookups fast for this long after a failure
        uint8_t  fallbackAfter     = 2;       // consecutive failures before trying other servers
        uint8_t  reconnectAfter    = 4;       // consecutive failures before reconnecting WiFi
        uint32_t minReconnectGapMs = 120000;  // never reconnect more often than this
    };

    DnsRecovery() = default;
    explicit DnsRecovery(const Config &cfg) : _cfg(cfg) {}

    // True while a lookup should not even be attempted: one failed recently, so
    // another would only cost the same timeout again.
    bool shouldSkip(uint32_t nowMs) const
    {
        return _failing && (uint32_t)(nowMs - _lastFailMs) < _cfg.backoffMs;
    }

    // Record a lookup that really ran and failed; says what to try about it.
    Action onFailure(uint32_t nowMs)
    {
        _failing    = true;
        _lastFailMs = nowMs;
        ++_consecutive;

        if (_consecutive >= _cfg.reconnectAfter &&
            (!_everReconnected || (uint32_t)(nowMs - _lastReconnectMs) >= _cfg.minReconnectGapMs))
        {
            _everReconnected = true;
            _lastReconnectMs = nowMs;
            // A fresh association gets a fresh DHCP lease and DNS list: start the
            // ladder again from the bottom.
            _consecutive     = 0;
            _fallbackApplied = false;
            return Action::ReconnectWifi;
        }

        if (_consecutive >= _cfg.fallbackAfter && !_fallbackApplied)
        {
            _fallbackApplied = true;
            return Action::SetFallbackServers;
        }
        return Action::None;
    }

    void onSuccess()
    {
        _failing         = false;
        _consecutive     = 0;
        _fallbackApplied = false;
    }

    // True from a failed lookup until the next success.
    bool    lastFailed()          const { return _failing; }
    uint8_t consecutiveFailures() const { return _consecutive; }

private:
    Config   _cfg;
    bool     _failing          = false;
    bool     _fallbackApplied  = false;
    bool     _everReconnected  = false;
    uint8_t  _consecutive      = 0;
    uint32_t _lastFailMs       = 0;
    uint32_t _lastReconnectMs  = 0;
};
