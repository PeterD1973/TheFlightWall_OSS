#pragma once
/*
Purpose: Enrich flight data using the free hexdb.io API — no API key required.
Up to four lookups per newly-seen callsign:
  1. GET /api/v1/aircraft/{icao24}      → registration, ICAO type code, operator
  2. GET /api/v1/route/icao/{callsign}  → origin/destination ICAO pair ("EGKK-EHAM")
  3. GET /api/v1/airport/icao/{origin}  → IATA code for origin   (cached permanently)
  4. GET /api/v1/airport/icao/{dest}    → IATA code for dest     (cached permanently)

Airport IATA lookups are cached in _iataCache for the device's lifetime.  Airport
codes never change, so no TTL is needed.  After the first cycle every origin and
destination resolves instantly from the map — zero extra HTTP calls.

hexdb.io is the FALLBACK enrichment source: AdsbdbFetcher is tried first and calls
lookupAircraft() / lookupRoute() here only for whatever adsbdb left empty.  This
class is also a complete BaseFlightFetcher in its own right, used as the last
resort when OpenSky has priority.  HTTP goes through the shared HttpJson client.
*/

#include <Arduino.h>
#include <map>
#include "interfaces/BaseFlightFetcher.h"
#include "utils/CircuitBreaker.h"
#include "utils/HttpJson.h"

class HexDbFetcher : public BaseFlightFetcher
{
public:
    explicit HexDbFetcher(HttpJson &http) : _http(http) {}
    ~HexDbFetcher() override = default;

    // Returns true when hexdb gave a definitive answer to at least one lookup — a
    // 404 "unknown" counts — so the caller can cache the outcome.  False means
    // every request failed and the flight should be retried next cycle.
    bool fetchFlightInfo(const String &callsign,
                         const String &icao24,
                         FlightInfo   &outInfo) override;

    // The individual lookups, for use as a fallback.  Both fill only the fields
    // that are still empty in `out`, and never overwrite what another source set.
    //   lookupAircraft: registration, aircraft_code, operator_icao,
    //                   airline_display_name_full (the registered owner)
    //   lookupRoute:    origin / destination, ICAO and IATA
    HttpJsonResult lookupAircraft(const String &icao24,   FlightInfo &out);
    HttpJsonResult lookupRoute   (const String &callsign, FlightInfo &out);

    // hexdb's route string as it stands ("EGKK-EHAM-EGKK": a rotation, one or more legs),
    // for a caller that picks the leg itself.  Empty `route` on anything but a 200.
    HttpJsonResult lookupRouteString(const String &callsign, String &route);

    // Fill the IATA codes of out.origin / out.destination from their ICAO codes.
    void resolveRouteIata(FlightInfo &out);

    // The ICAO airline code from a callsign prefix: letters before the first digit
    // ("MAY1234" → "MAY").  Empty when the prefix is under two letters.
    static String airlinePrefix(const String &callsign);

private:
    HttpJson      &_http;

    // Circuit breaker: after three consecutive failures, pause all hexdb requests
    // for a minute to let rate-limiting windows expire.  A 404 is not a failure.
    CircuitBreaker _breaker{"HexDbFetcher"};

    // ICAO → IATA airport code cache.  Stored as "" when the airport has no
    // IATA code (e.g. small GA fields) so we never retry a known miss.
    // Bounded: cleared wholesale when it reaches kMaxIataCache entries.
    static constexpr size_t  kMaxIataCache = 128;
    std::map<String, String> _iataCache;

    void storeIata(const String &icao, const String &iata);

    // _http.getJson() on a hexdb URL, with one retry after a TLS memory failure: waits (up to
    // kRetryWaitMs) for room for a session and tries again only if room has appeared.  Used by every
    // hexdb lookup (route, airport, aircraft), since any of them can be the second handshake of a
    // flight's pair that finds the largest block just short of two record buffers.  `what` names
    // the lookup in the log.
    HttpJsonResult getWithRetry(const String &url, JsonDocument &doc, const JsonDocument *filter,
                                const char *what);

    // Looks up the IATA code for an ICAO airport code.  Returns true and fills
    // outIata when a code is found.  Result (including empty-string misses) is
    // stored in _iataCache so subsequent calls for the same airport are free.
    bool resolveIata(const String &icao, String &outIata);
};
