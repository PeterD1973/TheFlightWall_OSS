#pragma once
/*
Purpose: Keyless position source backed by adsb.lol, a community ADS-B aggregator
with an open API (ODbL-licensed data, no account, no key).

One call returns position AND registration AND ICAO type for everything in range, so
besides replacing the state-vector feed it hands the enrichment step the airframe
fields it would otherwise have to look up (see FlightDataFetcher).  What it does not
carry is a route; that still comes from adsbdb / hexdb.io.

Unlike tar1090 the rows have no database flags, so StateVector::db_flags stays -1 and
military detection relies on the address and callsign tables alone, exactly as on the
OpenSky fallback.

Derived from AdsbLolFetcher in TheFlightWall_OSS by Charles Schwartz (chaim354) —
https://github.com/chaim354/TheFlightWall_OSS — licensed under the Apache License
2.0 (see LICENSE and NOTICE at the repository root).
Modified for this project: goes through the shared HttpJson client with a streamed
field filter instead of buffering the whole body (a 63-aircraft reply is 33 KB and
this board has no PSRAM); excludes aircraft on the ground; applies the stale-position
and minimum-altitude rules Tar1090Fetcher applies; computes distance and bearing from
our own centre; and has a circuit breaker.
*/

#include <Arduino.h>
#include "interfaces/BaseStateVectorFetcher.h"
#include "utils/CircuitBreaker.h"
#include "utils/HttpJson.h"

class AdsbLolFetcher : public BaseStateVectorFetcher
{
public:
    explicit AdsbLolFetcher(HttpJson &http) : _http(http) {}

    // False when the request failed (the caller falls back to another source).  A
    // reply with no aircraft in range is a success.
    bool fetchStateVectors(double centerLat,
                           double centerLon,
                           double radiusKm,
                           std::vector<StateVector> &outStateVectors) override;

private:
    HttpJson      &_http;
    CircuitBreaker _breaker{"AdsbLolFetcher"};
};
