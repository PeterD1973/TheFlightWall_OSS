/*
Purpose: See MetarFetcher.h.  The reading and the choice of station live in
utils/MetarFeed.h, where they are tested on the host.
*/
#include "adapters/MetarFetcher.h"
#include "config/RuntimeConfig.h"
#include "config/TimingConfiguration.h"
#include "utils/GeoUtils.h"
#include "utils/TelnetLogger.h"

static constexpr const char *kBase = "https://aviationweather.gov/api/data/metar?format=json";
static constexpr const char *kUserAgent =
    "TheFlightWall/1.0 (+https://github.com/PeterD1973/TheFlightWall_OSS)";

// How far to look for an airport: close first, so a wall beside an airfield never
// picks a bigger one across the county; far second, for a wall in the middle of nowhere.
static constexpr double kNearKm = 60.0;
static constexpr double kFarKm  = 250.0;
// The wall moving less than this is not a new location (rounding in the config page).
static constexpr double kMovedKm = 2.0;

bool MetarFetcher::due(unsigned long nowMs) const
{
    return !_attempted || (nowMs - _lastAttemptMs) >= _intervalMs;
}

bool MetarFetcher::fetch(const String &url, JsonDocument &doc)
{
    JsonDocument filter;
    Metar::filter(filter);

    HttpJsonOptions opts;
    opts.timeoutMs = TimingConfiguration::METAR_TIMEOUT_MS;
    opts.userAgent = kUserAgent;
    // No breaker: the retry interval already spaces failures out, and a 204 ("no
    // station in this box") is an answer, not a fault.
    const HttpJsonResult r = _http.getJson(url, doc, &filter, nullptr, opts);
    return r == HttpJsonResult::Ok;
}

bool MetarFetcher::discover(double lat, double lon)
{
    const double radii[] = { kNearKm, kFarKm };
    for (double km : radii)
    {
        double latMin, latMax, lonMin, lonMax;
        centeredBoundingBox(lat, lon, km, latMin, latMax, lonMin, lonMax);
        if (latMin < -90)  latMin = -90;
        if (latMax >  90)  latMax =  90;
        if (lonMin < -180) lonMin = -180;
        if (lonMax >  180) lonMax =  180;

        char box[80];
        snprintf(box, sizeof(box), "&bbox=%.3f,%.3f,%.3f,%.3f", latMin, lonMin, latMax, lonMax);

        JsonDocument doc;
        if (!fetch(String(kBase) + box, doc))
        {
            // 204 is "no METAR station in this box": widen it.  Anything else is a fault.
            if (_http.lastStatus() == 204)
                continue;
            return false;
        }

        Metar::Observation o;
        if (Metar::pickNearest(doc.as<JsonArrayConst>(), lat, lon, o))
        {
            _obs = o;
            strncpy(_station, o.icao, sizeof(_station) - 1);
            _station[sizeof(_station) - 1] = '\0';
            _stationLat = lat;
            _stationLon = lon;
            Log.printf("METAR: nearest station %s %s (%.0f km), %s\n", o.icao, o.name,
                       o.distanceKm, Metar::categoryName(o.category));
            return true;
        }
    }
    Log.println("METAR: no reporting station within 250 km");
    return false;
}

bool MetarFetcher::refresh()
{
    JsonDocument doc;
    if (!fetch(String(kBase) + "&ids=" + _station, doc) || doc.as<JsonArrayConst>().size() == 0)
    {
        // Station gone quiet: look again from scratch next time rather than asking
        // a dead station for ever.
        _station[0] = '\0';
        return false;
    }
    // Keep the distance, which a single-station reply cannot supply.
    const double distance = _obs.distanceKm;
    char         name[sizeof(_obs.name)];
    strncpy(name, _obs.name, sizeof(name));
    name[sizeof(name) - 1] = '\0';

    Metar::Observation o;
    if (!Metar::parseObservation(doc[0].as<JsonObjectConst>(), o))
    {
        _station[0] = '\0';
        return false;
    }
    o.distanceKm = distance;
    if (!o.name[0])
        strncpy(o.name, name, sizeof(o.name) - 1);
    _obs = o;
    return true;
}

bool MetarFetcher::update(unsigned long nowMs)
{
    _attempted     = true;
    _lastAttemptMs = nowMs;

    const double lat = g_config.center_lat;
    const double lon = g_config.center_lon;

    // 0,0 is the unset placeholder from UserConfiguration.h.example, not a place.
    if (lat == 0.0 && lon == 0.0)
    {
        _intervalMs = TimingConfiguration::METAR_REFRESH_SECONDS * 1000UL;
        return false;
    }

    if (_station[0] && haversineKm(lat, lon, _stationLat, _stationLon) > kMovedKm)
    {
        _station[0] = '\0';                 // the wall moved: choose again,
        _obs = Metar::Observation();        // and do not show the old place's weather meanwhile
    }

    // A failed refresh drops the station, so the next attempt discovers afresh.
    const bool ok = _station[0] ? refresh() : discover(lat, lon);

    // Release the TLS buffers now: nothing else talks to this host, and the next
    // visitor to the shared client is a different one.
    _http.close();

    _intervalMs = (ok ? TimingConfiguration::METAR_REFRESH_SECONDS
                      : TimingConfiguration::METAR_RETRY_SECONDS) * 1000UL;
    return ok;
}
