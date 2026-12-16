#pragma once
/*
Purpose: The decision logic for riding out a network outage, kept free of Arduino so
it can be tested on the host (pio test -e native).  utils/DnsHealth.cpp does the actual
lookups and probes and acts on what this says.

Why it exists: a resolver that is configured but silent costs lwIP 7 s per lookup
(1 + 2 + 4 s of retries), and a connect to an unreachable host costs a handshake
timeout (8 s), so every caller that retries or falls back to a second host multiplies
an outage into a frozen display.  Observed in the field: the radio reports
"connected" at -34 dBm but nothing gets through (the device is not even pingable from
the LAN) until the association is rebuilt.  So:

  * after a failed lookup, further lookups fail at once for `backoffMs` instead of
    each waiting out its own 7 s;
  * a failure is triaged with two cheap probes — does the gateway answer, and does the
    internet answer by address?  A silent gateway means the link itself is dead, so
    the WiFi association is rebuilt at once (which also renews DHCP and its DNS
    list); a live gateway with no internet is the router's upstream, which nothing
    here can fix, so it is left alone;
  * only when both answer (the resolver alone is at fault) does a ladder run: other
    DNS servers first, then a reconnect after repeated failures;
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
        ReconnectWifi,        // re-associate and renew DHCP
    };

    // What the probes found.
    enum class Probe : uint8_t
    {
        NotRun,
        GatewayDead,    // the router does not answer: the link is down although WiFi says up
        InternetDown,   // the router answers, nothing beyond it does: its upstream is down
        InternetUp,     // both answer: the network is fine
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

    // Record a lookup that really ran and failed; says what to try about it.  `probe`
    // is what the network checks found, when they were run.
    Action onFailure(uint32_t nowMs, Probe probe = Probe::NotRun)
    {
        _failing    = true;
        _lastFailMs = nowMs;
        ++_consecutive;

        if (probe == Probe::GatewayDead)     // nothing below this layer can work
            return reconnectIfAllowed(nowMs);
        if (probe == Probe::InternetDown)    // the router is fine; waiting is all there is
            return Action::None;

        if (_consecutive >= _cfg.reconnectAfter)
        {
            const Action a = reconnectIfAllowed(nowMs);
            if (a != Action::None)
                return a;
        }
        if (_consecutive >= _cfg.fallbackAfter && !_fallbackApplied)
        {
            _fallbackApplied = true;
            return Action::SetFallbackServers;
        }
        return Action::None;
    }

    // A connect to an already-resolved address failed and the probes found the network
    // at fault.  Not a lookup failure, so it does not suppress lookups.
    Action onLinkProblem(uint32_t nowMs, Probe probe)
    {
        return probe == Probe::GatewayDead ? reconnectIfAllowed(nowMs) : Action::None;
    }

    void onSuccess()
    {
        _failing         = false;
        _consecutive     = 0;
        _fallbackApplied = false;
    }

    // The most recent probe result, kept so that several failures in one fetch cycle
    // share one set of probes instead of each paying for its own.
    void  recordProbe(uint32_t nowMs, Probe p) { _probe = p; _probeMs = nowMs; }
    void  clearProbe()                         { _probe = Probe::NotRun; }
    Probe lastProbe() const                    { return _probe; }
    bool  probeFresh(uint32_t nowMs, uint32_t maxAgeMs) const
    {
        return _probe != Probe::NotRun && (uint32_t)(nowMs - _probeMs) < maxAgeMs;
    }
    // True when a probe made within `withinMs` found the link or the internet down.
    bool  networkDown(uint32_t nowMs, uint32_t withinMs) const
    {
        return probeFresh(nowMs, withinMs) &&
               (_probe == Probe::GatewayDead || _probe == Probe::InternetDown);
    }

    // True from a failed lookup until the next success.
    bool    lastFailed()          const { return _failing; }
    uint8_t consecutiveFailures() const { return _consecutive; }

private:
    Action reconnectIfAllowed(uint32_t nowMs)
    {
        if (_everReconnected && (uint32_t)(nowMs - _lastReconnectMs) < _cfg.minReconnectGapMs)
            return Action::None;
        _everReconnected = true;
        _lastReconnectMs = nowMs;
        // A fresh association gets a fresh DHCP lease and DNS list: start again from
        // the bottom, and forget a probe that described the old association.
        _consecutive     = 0;
        _fallbackApplied = false;
        _probe           = Probe::NotRun;
        return Action::ReconnectWifi;
    }

    Config   _cfg;
    bool     _failing          = false;
    bool     _fallbackApplied  = false;
    bool     _everReconnected  = false;
    uint8_t  _consecutive      = 0;
    uint32_t _lastFailMs       = 0;
    uint32_t _lastReconnectMs  = 0;
    Probe    _probe            = Probe::NotRun;
    uint32_t _probeMs          = 0;
};
