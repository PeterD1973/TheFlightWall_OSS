#pragma once
/*
Purpose: Try the primary flight fetcher (adsbdb.com, with hexdb.io filling its
gaps); fall back to the secondary (AeroAPI) only when the primary returns without
a complete route.

A "complete route" means both origin and destination ICAO codes are non-empty.
If the primary knows the route → AeroAPI is never called (zero paid API usage).
If it has no route            → AeroAPI is attempted and its fields are merged in:
    • Route / idents / operator codes → AeroAPI wins (it's more authoritative).
    • Registration / aircraft type   → AeroAPI fills any gap the primary left empty.
This merge means a GA aircraft that the primary knows but has no route data for will
still benefit from the registration/type it already fetched, without an AeroAPI call
(since that flight will be filtered out by FlightDataFetcher anyway).

Usage in main.cpp:
    static HttpJson               g_http;
    static HexDbFetcher           g_hexDb(g_http);
    static AdsbdbFetcher          g_adsbdb(g_http, g_hexDb);
    static AeroAPIFetcher         g_aeroApi;
    static FallbackFlightFetcher  g_flightFetcher(&g_adsbdb, &g_aeroApi);
    g_fetcher = new FlightDataFetcher(&g_stateFetcher, &g_flightFetcher, g_http, &g_logoStore);
*/

#include <functional>
#include "interfaces/BaseFlightFetcher.h"
#include "models/FlightInfo.h"
#include "utils/TelnetLogger.h"

class FallbackFlightFetcher : public BaseFlightFetcher
{
public:
    // `releaseTls`, when given, runs before the secondary is tried.  Each HTTPS client
    // holds ~40 KB of TLS buffers while its connection is open, and two live sessions do
    // not fit in this heap (MBEDTLS_ERR_SSL_ALLOC_FAILED, -32512): pass whatever closes
    // the primary's session so the secondary has the memory to itself.
    // `releaseSecondary`, when given, runs after the secondary has been tried, so a session it
    // kept alive is not held (with its TLS buffers) while the primary's next lookup needs the memory.
    FallbackFlightFetcher(BaseFlightFetcher     *primary,
                          BaseFlightFetcher     *secondary,
                          std::function<void()>  releaseTls = nullptr,
                          std::function<void()>  releaseSecondary = nullptr)
        : _primary(primary), _secondary(secondary), _releaseTls(std::move(releaseTls)),
          _releaseSecondary(std::move(releaseSecondary)) {}

    bool fetchFlightInfo(const String &callsign,
                         const String &icao24,
                         FlightInfo   &outInfo) override
    {
        // ── Primary ────────────────────────────────────────────────────────
        bool primaryOk = _primary->fetchFlightInfo(callsign, icao24, outInfo);

        const bool hasRoute = outInfo.origin.code_icao.length()      > 0 &&
                              outInfo.destination.code_icao.length() > 0;
        if (hasRoute)
            return true;   // complete — secondary never touched

        // ── Fallback ───────────────────────────────────────────────────────
        Log.printf("FallbackFlightFetcher: %s — no route from primary, trying fallback\n",
                   callsign.c_str());

        if (_releaseTls)
            _releaseTls();

        FlightInfo secondary;
        bool secondaryOk = _secondary->fetchFlightInfo(callsign, icao24, secondary);
        if (_releaseSecondary)
            _releaseSecondary();

        if (secondaryOk)
        {
            // Merge: the fallback wins on authoritative fields; data the primary
            // already put in outInfo fills any gap the fallback leaves empty.
            if (secondary.ident.length())         outInfo.ident         = secondary.ident;
            if (secondary.ident_icao.length())    outInfo.ident_icao    = secondary.ident_icao;
            if (secondary.ident_iata.length())    outInfo.ident_iata    = secondary.ident_iata;
            if (secondary.operator_code.length()) outInfo.operator_code = secondary.operator_code;
            if (secondary.operator_icao.length()) outInfo.operator_icao = secondary.operator_icao;
            if (secondary.operator_iata.length()) outInfo.operator_iata = secondary.operator_iata;
            if (secondary.origin.code_icao.length())
                outInfo.origin = secondary.origin;
            if (secondary.destination.code_icao.length())
                outInfo.destination = secondary.destination;
            // Backfill display name — not set by every source (adsbdb and hexdb use the
            // registered owner; AeroAPI uses operator long name); keep whichever the
            // primary already found.
            if (outInfo.airline_display_name_full.length() == 0 && secondary.airline_display_name_full.length())
                outInfo.airline_display_name_full = secondary.airline_display_name_full;
            // Only backfill registration/type from the fallback if the primary left them empty
            if (outInfo.registration.length()  == 0) outInfo.registration  = secondary.registration;
            if (outInfo.aircraft_code.length() == 0) outInfo.aircraft_code = secondary.aircraft_code;
        }

        return primaryOk || secondaryOk;
    }

    // Airframe lookups go to the primary only: AeroAPI is paid, keyed by flight rather than
    // by airframe, and this traffic has no route for it to find.
    AirframeResult lookupAirframe(const String &icao24,
                                  String       &registration,
                                  String       &typeCode) override
    {
        return _primary->lookupAirframe(icao24, registration, typeCode);
    }

    void setPrimary(BaseFlightFetcher *p)   { _primary   = p; }
    void setSecondary(BaseFlightFetcher *s) { _secondary = s; }

private:
    BaseFlightFetcher *_primary;
    BaseFlightFetcher *_secondary;
    std::function<void()> _releaseTls;
    std::function<void()> _releaseSecondary;
};
