#pragma once
/*
Purpose: Primary flight enrichment via adsbdb.com — free, no API key.
  GET /v0/callsign/{callsign} → route (origin/destination, ICAO and IATA) + airline
  GET /v0/aircraft/{icao24}   → registration, ICAO type, operator, registered owner

adsbdb returns IATA airport codes inline, so unlike hexdb.io the common path needs
no airport lookups at all.

hexdb.io is the per-field fallback: it is asked only for what adsbdb left empty, so
when adsbdb knows a flight, hexdb is never touched.  Measured on live traffic,
adsbdb had the route for about 83% of airline flights against hexdb's 63%, but the
aircraft record for only 75% against 92% — so the aircraft lookup falls back far
more often than the route does.  Each fetch logs which source supplied which field,
with running fallback counts, so the real rate on a given wall is visible.

Derived from AdsbdbFetcher in TheFlightWall_OSS by Charles Schwartz (chaim354) —
https://github.com/chaim354/TheFlightWall_OSS — licensed under the Apache License
2.0 (see LICENSE and NOTICE at the repository root).
Modified for this project: uses HttpJson with JSON filters and a circuit breaker;
reads registration, operator flag code and registered owner as well as the type;
leaves ident_iata / operator_iata unset so the display keeps showing the callsign
as before; separates a 404 "unknown" from a transient failure; and delegates the
fallback to HexDbFetcher's own lookups instead of duplicating them.
*/

#include <Arduino.h>
#include "interfaces/BaseFlightFetcher.h"
#include "adapters/HexDbFetcher.h"
#include "utils/CircuitBreaker.h"
#include "utils/HttpJson.h"

class AdsbdbFetcher : public BaseFlightFetcher
{
public:
    AdsbdbFetcher(HttpJson &http, HexDbFetcher &fallback)
        : _http(http), _hexdb(fallback) {}

    // Returns true when at least one lookup, at adsbdb or hexdb, got a definitive
    // answer — a 404 "unknown" counts — so the caller can cache the outcome.  False
    // means every request failed and the flight should be retried next cycle.
    bool fetchFlightInfo(const String &callsign,
                         const String &icao24,
                         FlightInfo   &outInfo) override;

private:
    HttpJson      &_http;
    HexDbFetcher  &_hexdb;
    CircuitBreaker _breaker{"AdsbdbFetcher"};

    // Fill `out` from one adsbdb lookup.  Anything already set is kept, except that
    // the route's airline name replaces a registered-owner placeholder: the owner is
    // often a leasing company, the route's airline is who is actually flying.
    HttpJsonResult lookupAircraft(const String &icao24,   FlightInfo &out);
    HttpJsonResult lookupRoute   (const String &callsign, FlightInfo &out);

    // Running totals, for the fallback-rate figure in the log.
    uint32_t _flights           = 0;
    uint32_t _routeFallbacks    = 0;
    uint32_t _aircraftFallbacks = 0;
};
