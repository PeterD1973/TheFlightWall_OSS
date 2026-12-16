#pragma once
/*
Purpose: OPT-IN position source backed by Flightradar24's INTERNAL web feed — the same JSON
fr24.com's live map fetches.  One bounding-box request returns each aircraft's position AND
route AND ICAO type AND registration AND operator, so besides replacing the state-vector
feed it hands the enrichment step an origin and destination for free: a flight with one
needs no adsbdb / hexdb route lookup (see core/InlineRoute.h and FlightDataFetcher).

  !!  This is an UNOFFICIAL scrape, not an API.  !!
  - It breaches Flightradar24's Terms of Service, which allow personal, non-commercial use
    of their service through their own apps and site only.  It is therefore never the
    default and never a fallback: it runs only when the position source setting is
    explicitly Flightradar24 (utils/PositionSource.h), and the web page says what that
    means.  Do not use it commercially.
  - The endpoint is undocumented and refuses requests that do not look like the web page's
    own: it answers 403 without a browser User-Agent, Origin and Referer, so this fetcher
    sends them.  That is imitation of a browser, which is part of why this is opt-in.
  - It changes without notice.  When the layout moves, fetches fail (the reader insists on
    a JSON object) and the wall falls back to adsb.lol; expect to patch utils/Fr24Feed.h.
  - It rate-limits and bans.  After a 401/403/429 the feed is not asked again for 15
    minutes, then 30, 60 and up to 2 hours (utils/SourceBackoff.h), and the circuit breaker
    pauses it after repeated transport failures.  Keep the radius modest and the fetch
    interval at its 30 s default or longer.

Memory: the board has no PSRAM, and a busy box is tens of aircraft in a JSON object with
dynamic keys that cannot be filtered.  So the reply is not parsed whole: HttpJson hands the
body over as it arrives, Fr24::RowScanner cuts out each aircraft's array, and one row at a
time is parsed.  Nothing larger than a row is ever held.

Derived from FlightRadar24Fetcher in TheFlightWall_OSS by Charles Schwartz (chaim354) —
https://github.com/chaim354/TheFlightWall_OSS — licensed under the Apache License 2.0 (see
LICENSE and NOTICE at the repository root).
Modified for this project: goes through the shared HttpJson client and reads the reply as a
stream (the original puts the whole document in PSRAM, which this board does not have);
asks FR24 for aircraft seen in the last 90 s and without estimated positions (the original
asked for four hours); excludes aircraft on the ground and applies the minimum-altitude
rule as the other sources do; computes distance and bearing from our own centre; applies no
cap in feed order (the original cut at 40 before sorting by distance); and backs off after a
refusal.
*/

#include <Arduino.h>
#include "interfaces/BaseStateVectorFetcher.h"
#include "utils/CircuitBreaker.h"
#include "utils/HttpJson.h"
#include "utils/SourceBackoff.h"
#include "utils/Fr24Feed.h"

class FlightRadar24Fetcher : public BaseStateVectorFetcher
{
public:
    explicit FlightRadar24Fetcher(HttpJson &http);

    // False when the request failed, the feed is being left alone after a refusal, or the
    // reply was not a feed (the caller falls back to another source).  A reply with no
    // aircraft in range is a success.
    bool fetchStateVectors(double centerLat,
                           double centerLon,
                           double radiusKm,
                           std::vector<StateVector> &outStateVectors) override;

private:
    HttpJson      &_http;
    CircuitBreaker _breaker{"FlightRadar24Fetcher"};
    SourceBackoff  _backoff;

    // State for one fetch, shared with the body callback.
    struct Pass;
    static void onBody(void *ctx, const uint8_t *data, size_t len);
};
