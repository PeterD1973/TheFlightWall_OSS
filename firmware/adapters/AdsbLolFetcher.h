#pragma once
/*
Purpose: Position source backed by adsb.lol, a community ADS-B aggregator with an
open API (ODbL-licensed data).  It works without an account or key (500 requests/day
per IP); an optional key, sent as the x-api-key header, raises that limit.

One call returns position AND registration AND ICAO type for everything in range, so
besides replacing the state-vector feed it hands the enrichment step the airframe
fields it would otherwise have to look up (see FlightDataFetcher).  What it does not
carry is a route; that still comes from adsbdb / hexdb.io.

Rows carry the same database flags as tar1090 ("dbFlags", bit 0 = military), which go
into StateVector::db_flags.  The flag is absent for an aircraft the database has not
marked, so the address and callsign tables in AircraftClassifier still back it up.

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
    String         _rejectedKey;     // last key adsb.lol answered 401/403 to
};
