#pragma once
/*
Purpose: Fetch the METAR for the airport nearest the configured location, from
aviationweather.gov's Data API (free, no key), for the "no flights" screen.

Two requests, only the first needed once a station is known:
  - discover: every METAR in a box around the wall (bbox), choose the nearest that
    reports something.  Tried at ~60 km, then ~250 km for a wall far from any airfield.
  - refresh:  just that station (ids=), a few hundred bytes.
The station is rediscovered when the configured location moves, or when the station
stops answering.

Called from loop() only while nothing is on show, so it adds no traffic while flights
are visible.  Shares the one HTTPS client (see HttpJson.h) and releases its TLS buffers
when done.
*/

#include <Arduino.h>
#include "utils/HttpJson.h"
#include "utils/MetarFeed.h"

class MetarFetcher
{
public:
    explicit MetarFetcher(HttpJson &http) : _http(http) {}

    // True when a fetch is due: never fetched, or the refresh/retry interval has passed.
    bool due(unsigned long nowMs) const;

    // Fetch now.  Returns true when `latest()` holds a new observation.  On failure the
    // previous observation is kept (stale weather beats a blank screen; the display marks
    // it stale by its age) and the next attempt waits METAR_RETRY_SECONDS.
    bool update(unsigned long nowMs);

    bool                        hasObservation() const { return _obs.valid; }
    const Metar::Observation   &latest()         const { return _obs; }

private:
    HttpJson              &_http;
    Metar::Observation     _obs;
    bool                   _attempted   = false;
    unsigned long          _lastAttemptMs = 0;
    uint32_t               _intervalMs  = 0;
    // Where the station was chosen from; the station is dropped when the wall moves.
    double                 _stationLat  = 0;
    double                 _stationLon  = 0;
    char                   _station[8]  = "";

    bool discover(double lat, double lon);
    bool refresh();
    bool fetch(const String &url, JsonDocument &doc);
};
