#pragma once
/*
Purpose: The internet position source — adsb.lol, OpenSky or Flightradar24 — chosen by
g_config.position_source (utils/PositionSource.h), adsb.lol by default.  It is the
"secondary" in FallbackStateVectorFetcher, behind the local tar1090 receiver.

The setting is read every fetch, so changing it on the web page takes effect on the
next cycle with no restart.  Another source is kept as a fallback when the chosen
one fails (fallbackPositionSource) — but only if it can work: OpenSky cannot without
credentials, so it is never tried then, and a wall set to OpenSky with no credentials
falls through to adsb.lol rather than showing nothing.  Flightradar24, an unofficial
scrape, runs only when chosen and is never a fallback; when it is chosen, adsb.lol is
its fallback, so a refusal from FR24 leaves the wall on a source that is meant to be used.
*/

#include "interfaces/BaseStateVectorFetcher.h"
#include "adapters/OpenSkyFetcher.h"
#include "adapters/AdsbLolFetcher.h"
#include "adapters/FlightRadar24Fetcher.h"
#include "config/RuntimeConfig.h"
#include "utils/PositionSource.h"
#include "utils/TelnetLogger.h"
#include "utils/DnsHealth.h"
#include "utils/TlsHealth.h"

class InternetStateFetcher : public BaseStateVectorFetcher
{
public:
    InternetStateFetcher(OpenSkyFetcher &openSky, AdsbLolFetcher &adsbLol,
                         FlightRadar24Fetcher &flightRadar24)
        : _openSky(openSky), _adsbLol(adsbLol), _flightRadar24(flightRadar24) {}

    bool fetchStateVectors(double centerLat,
                           double centerLon,
                           double radiusKm,
                           std::vector<StateVector> &out) override
    {
        const bool haveCreds = _openSky.hasCredentials();
        const PositionSource chosen = resolvePositionSource(g_config.position_source);
        const PositionSource other  = fallbackPositionSource(chosen);
        const bool otherUsable = (other != POSITION_SOURCE_OPENSKY) || haveCreds;

        // Say what is in use, and what backs it up, whenever that changes (including the
        // first fetch) — so the log shows it once rather than every cycle.
        const bool haveKey = g_config.adsblol_key[0] != '\0';
        if (!_logged || chosen != _lastChosen || otherUsable != _lastOtherUsable ||
            haveKey != _lastHaveKey)
        {
            Log.printf("Position source: %s, fallback: %s; adsb.lol requests %s\n", name(chosen),
                       otherUsable ? name(other) : "none (OpenSky has no credentials)",
                       haveKey ? "use an API key" : "are anonymous");
            _logged = true; _lastChosen = chosen; _lastOtherUsable = otherUsable;
            _lastHaveKey = haveKey;
        }

        if (fetchFrom(chosen, centerLat, centerLon, radiusKm, out))
            return true;

        // The other source is only worth trying if it can work at all.
        if (!otherUsable)
            return false;

        // Both sources sit behind the same resolver.  If the lookup is what failed,
        // the other one would fail the same way, so skip it: it saves a frozen loop.
        // Same when the probes found the link or the internet down: the other source
        // sits behind the same network.
        if (DnsHealth::lookupsFailing() || DnsHealth::networkDownWithin(kRecentFailureMs))
        {
            Log.printf("InternetStateFetcher: %s failed and the network is down — not trying %s\n",
                       name(chosen), name(other));
            return false;
        }

        // Likewise for memory: a TLS session that has just not fitted will not fit for
        // the other source a moment later either.
        if (TlsHealth::allocFailedWithin(kRecentFailureMs))
        {
            Log.printf("InternetStateFetcher: %s failed for lack of TLS memory — not trying %s\n",
                       name(chosen), name(other));
            return false;
        }

        Log.printf("InternetStateFetcher: %s failed — trying %s\n", name(chosen), name(other));
        out.clear();    // discard any partial results
        return fetchFrom(other, centerLat, centerLon, radiusKm, out);
    }

private:
    // How recent a TLS-memory or network failure must be to count as this fetch's (a fetch,
    // retries included, takes a few seconds).
    static constexpr uint32_t kRecentFailureMs = 10000;

    OpenSkyFetcher       &_openSky;
    AdsbLolFetcher       &_adsbLol;
    FlightRadar24Fetcher &_flightRadar24;
    bool            _logged          = false;
    PositionSource  _lastChosen      = POSITION_SOURCE_ADSBLOL;
    bool            _lastOtherUsable = false;
    bool            _lastHaveKey     = false;

    static const char *name(PositionSource s)
    {
        switch (s)
        {
            case POSITION_SOURCE_OPENSKY:       return "OpenSky";
            case POSITION_SOURCE_FLIGHTRADAR24: return "Flightradar24";
            default:                            return "adsb.lol";
        }
    }

    bool fetchFrom(PositionSource s, double lat, double lon, double km,
                   std::vector<StateVector> &out)
    {
        switch (s)
        {
            case POSITION_SOURCE_OPENSKY:       return _openSky.fetchStateVectors(lat, lon, km, out);
            case POSITION_SOURCE_FLIGHTRADAR24: return _flightRadar24.fetchStateVectors(lat, lon, km, out);
            default:                            return _adsbLol.fetchStateVectors(lat, lon, km, out);
        }
    }
};
