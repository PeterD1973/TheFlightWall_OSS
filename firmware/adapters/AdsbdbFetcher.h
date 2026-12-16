#pragma once
/*
Purpose: Primary flight enrichment via adsbdb.com — free, no API key.
  GET /v0/callsign/{callsign} → route (origin/destination, ICAO and IATA) + airline
  GET /v0/aircraft/{icao24}   → registration, ICAO type, operator, registered owner

adsbdb returns IATA airport codes inline, so unlike hexdb.io the common path needs
no airport lookups at all.

hexdb.io fills whatever adsbdb left empty.  Measured on live traffic, adsbdb had the
route for about 83% of airline flights against hexdb's 63%, but the aircraft record for
only 75% against 92%.  Each fetch logs which source supplied which field, with running
fallback counts, so the real rate on a given wall is visible.

Routes are the exception: both sources key a route by callsign alone, so a callsign flown
on a different sector last week shows last week's route, and adsbdb was the wrong one far
more often than hexdb (see core/RoutePlausibility.h).  So when airport positions are
available the route is cross-checked: hexdb's is fetched too, and the one that fits where
the aircraft actually is wins, with hexdb preferred when both fit.  A route that fits
neither is dropped, and the flight shows as "No route".  That costs one more request per
new flight.  Without the airport table, or with kCrossCheckRoutes off, hexdb is asked
only when adsbdb has no route, as before.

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
#include "adapters/AirportNameStore.h"
#include "adapters/HexDbFetcher.h"
#include "core/RoutePlausibility.h"
#include "utils/CircuitBreaker.h"
#include "utils/HttpJson.h"

// Fetch hexdb's route for every new flight and let the aircraft's position choose between
// the two.  False restores "hexdb only when adsbdb has no route".
static constexpr bool kCrossCheckRoutes = true;

class AdsbdbFetcher : public BaseFlightFetcher
{
public:
    // `airports` supplies the positions for the route check; null or unavailable turns it off.
    AdsbdbFetcher(HttpJson &http, HexDbFetcher &fallback, AirportNameStore *airports = nullptr)
        : _http(http), _hexdb(fallback), _airports(airports) {}

    // Returns true when at least one lookup, at adsbdb or hexdb, got a definitive
    // answer — a 404 "unknown" counts — so the caller can cache the outcome.  False
    // means every request failed and the flight should be retried next cycle.
    bool fetchFlightInfo(const String &callsign,
                         const String &icao24,
                         FlightInfo   &outInfo) override;

    // The airframe alone: adsbdb's aircraft record, then hexdb.io's for whatever is still
    // missing.  No route lookup, no owner or operator — only registration and ICAO type
    // leave this call.
    AirframeResult lookupAirframe(const String &icao24,
                                  String       &registration,
                                  String       &typeCode) override;

private:
    HttpJson         &_http;
    HexDbFetcher     &_hexdb;
    AirportNameStore *_airports;
    CircuitBreaker _breaker{"AdsbdbFetcher"};

    // Fill `out` from one adsbdb lookup.  Anything already set is kept, except that
    // the route's airline name replaces a registered-owner placeholder: the owner is
    // often a leasing company, the route's airline is who is actually flying.
    //
    // lookupRoute takes the airline but not the airports: the route is returned in `route`
    // for fetchFlightInfo to judge, and is set on `out` only once it has been chosen.
    struct AdsbdbRoute
    {
        bool   present = false;
        String originIcao, destinationIcao, originIata, destinationIata;
    };
    HttpJsonResult lookupAircraft(const String &icao24,   FlightInfo &out);
    HttpJsonResult lookupRoute   (const String &callsign, FlightInfo &out, AdsbdbRoute &route);

    // Set a chosen route on `out`, taking IATA codes from adsbdb's reply where it gave the
    // same airports and resolving them through hexdb otherwise.
    void applyRoute(FlightInfo &out, const RoutePlausibility::RouteLeg &leg, const AdsbdbRoute &adsbdb);

    // Running totals, for the fallback-rate figure in the log.
    uint32_t _flights           = 0;
    uint32_t _routeFallbacks    = 0;
    uint32_t _aircraftFallbacks = 0;
    uint32_t _routeSwitched     = 0;    // hexdb's route chosen over a different adsbdb one
    uint32_t _routeDropped      = 0;    // a route found, and rejected as not where the aircraft is
};
