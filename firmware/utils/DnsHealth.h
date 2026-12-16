#pragma once
/*
Purpose: Resolve a hostname before connecting to it, and recover when the network
stops working.

lwIP gives up on a silent DNS server only after 7 s, and the main loop is single
threaded, so every lookup that fails blocks the display for that long.  Callers go
through resolve() so that an outage costs one timeout per backoff window rather than
one per request.  A failure is then triaged: a quick probe of the gateway and of the
internet by address tells a dead link (the radio says "connected" but nothing gets
through — seen with the device unpingable from the LAN) from a dead upstream
and from a resolver that alone has failed, and each gets the fix that suits it.  The
policy is in utils/DnsRecovery.h.
*/

#include <Arduino.h>

namespace DnsHealth
{
    // True when `host` resolves (an address literal always does).  False when it does
    // not, or when a lookup failed moments ago and this one is skipped without waiting.
    // A successful lookup leaves the address in lwIP's cache, so the connect that
    // follows does not pay for it again.  May block for the 7 s lookup timeout, a few
    // seconds of probing, and while the WiFi reconnects.
    bool resolve(const char *host);

    // A connect to `host` failed although it resolved.  Decides whether that is the
    // host's fault (true: retrying with a fresh lookup may help) or the network's
    // (false: retrying is pointless, and recovery has been started if it can help).
    // Takes up to a few seconds, and logs what it finds.
    bool networkOkAfterConnectFailure(const char *host, uint16_t port);

    // True from a failed lookup until the next successful one.  The internet position
    // source uses it to avoid trying a second host through the same dead resolver.
    bool lookupsFailing();

    // True when a probe in the last `withinMs` found the link or the internet down.
    bool networkDownWithin(uint32_t withinMs);
}
