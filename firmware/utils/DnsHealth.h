#pragma once
/*
Purpose: Resolve a hostname before connecting to it, and recover when resolving
stops working.

lwIP gives up on a silent DNS server only after 7 s, and the main loop is single
threaded, so every lookup that fails blocks the display for that long.  Callers go
through resolve() so that a DNS outage costs one timeout per backoff window rather
than one per request, is logged with enough detail to tell its causes apart (no
server / silent server / no route at all), and is acted on: other DNS servers are
tried, then the WiFi association is rebuilt.  The policy is in utils/DnsRecovery.h.
*/

#include <Arduino.h>

namespace DnsHealth
{
    // True when `host` resolves (an address literal always does).  False when it does
    // not, or when a lookup failed moments ago and this one is skipped without waiting.
    // A successful lookup leaves the address in lwIP's cache, so the connect that
    // follows does not pay for it again.  May block for the 7 s lookup timeout, and
    // for up to 10 s more while the WiFi reconnects.
    bool resolve(const char *host);

    // True from a failed lookup until the next successful one.  The internet position
    // source uses it to avoid trying a second host through the same dead resolver.
    bool lookupsFailing();
}
