/*
Purpose: Fetch ADS-B state vectors from a local tar1090 receiver over HTTP.
Responsibilities:
- GET http://<g_config.tar1090_host>/tar1090/data/aircraft.json
- Discard stale entries (seen_pos > 30 s), entries without a position fix, and
  aircraft on the ground (alt_baro is the string "ground" — see utils/ReadsbFeed.h).
- Filter to radius, compute distance/bearing, fill StateVector vector.
- Convert tar1090 native units (ft, kts, ft/min) to StateVector SI convention.
Returns false (signals fallback) if host is unconfigured or the request fails.
*/
#include "adapters/Tar1090Fetcher.h"
#include "config/RuntimeConfig.h"
#include "config/TimingConfiguration.h"
#include "config/APIConfiguration.h"
#include "utils/JsonArrayStream.h"
#include "utils/ReadsbFeed.h"
#include "utils/TelnetLogger.h"

bool Tar1090Fetcher::fetchStateVectors(double centerLat,
                                        double centerLon,
                                        double radiusKm,
                                        std::vector<StateVector> &outStateVectors)
{
    if (strlen(g_config.tar1090_host) == 0)
        return false;   // not configured — caller should fall back to OpenSky

    String url = String("http://") + g_config.tar1090_host + APIConfiguration::TAR1090_JSON_PATH;

    HTTPClient http;
    http.begin(url);
    http.setTimeout(TimingConfiguration::LOCAL_ADSB_TIMEOUT_MS);

    int code = http.GET();
    if (code != 200)
    {
        Log.printf("Tar1090Fetcher: HTTP %d from %s\n", code, url.c_str());
        http.end();
        return false;
    }

    // Parsed one aircraft at a time (utils/JsonArrayStream.h) through a flat filter, so
    // the peak is a single small object rather than a document holding every tracked
    // aircraft (~15 KB, regrown in big steps every poll) of which most fail the radius
    // test anyway.
    JsonDocument filter;
    filter["hex"]       = true;
    filter["flight"]    = true;
    filter["r"]         = true;   // registration / tail number
    filter["t"]         = true;   // ICAO aircraft type code
    filter["dbFlags"]   = true;   // database flags; bit 0 = military
    filter["lat"]       = true;
    filter["lon"]       = true;
    filter["alt_baro"]  = true;
    filter["gs"]        = true;
    filter["track"]     = true;
    filter["baro_rate"] = true;
    filter["seen_pos"]  = true;
    filter["on_ground"] = true;

    Stream &body = http.getStream();
    if (!JsonArrayStream::seekArray(body, "aircraft"))
    {
        Log.println("Tar1090Fetcher: no aircraft array in response");
        http.end();
        return false;
    }

    const size_t keep = outStateVectors.size();   // a half-read feed must not leave half a result
    JsonDocument el;
    int tracked = 0, grounded = 0, inRadius = 0;
    bool first = true;
    for (;;)
    {
        const JsonArrayStream::Next n = JsonArrayStream::nextElement(body, el, filter, first);
        first = false;
        if (n == JsonArrayStream::Next::End)
            break;
        if (n == JsonArrayStream::Next::Error)
        {
            Log.printf("Tar1090Fetcher: JSON parse error after %d aircraft\n", tracked);
            outStateVectors.resize(keep);
            http.end();
            return false;
        }
        JsonObject a = el.as<JsonObject>();

        ++tracked;

        // alt_baro is the STRING "ground" for an aircraft on the surface.  Read as a
        // number that is 0 ft, and the minimum-altitude test below could not compare
        // it at all, so grounded aircraft used to pass straight through.  Never wanted.
        bool ground = false;
        const double altFt = Readsb::altitudeFeet(a["alt_baro"], ground);
        if (ground || (a["on_ground"] | false))
        {
            ++grounded;
            continue;
        }

        // Discard entries with stale position (> 30 s since last position fix)
        float seenPos = a["seen_pos"] | 999.0f;
        if (seenPos > 30.0f)
            continue;

        if (a["lat"].isNull() || a["lon"].isNull())
            continue;

        double lat = a["lat"].as<double>();
        double lon = a["lon"].as<double>();

        double dist = haversineKm(centerLat, centerLon, lat, lon);
        if (dist > radiusKm)
            continue;

        if (g_config.min_altitude_ft >= 0 && !isnan(altFt) &&
            altFt < (double)g_config.min_altitude_ft)
            continue;

        ++inRadius;

        StateVector s;
        s.icao24 = a["hex"] | "";

        String cs = a["flight"] | "";
        cs.trim();
        s.callsign = cs;

        // Local database enrichment — not always present, especially for
        // aircraft that haven't been seen before or military/private registrations.
        String reg = a["r"] | "";
        reg.trim();
        s.registration = reg;

        String typ = a["t"] | "";
        typ.trim();
        s.aircraft_type = typ;

        // Omitted by tar1090 when the aircraft has no flags, so a missing key
        // reads as 0: "tar1090 is the source, and has nothing to say".
        s.db_flags = a["dbFlags"] | 0;

        s.lat       = lat;
        s.lon       = lon;
        s.on_ground = false;        // grounded aircraft were skipped above

        // tar1090 native units → StateVector SI units (matches OpenSky convention).
        // FlightDataFetcher converts back to imperial for display, so we must
        // normalise here rather than passing raw tar1090 values.
        if (!isnan(altFt))
            s.baro_altitude = altFt / 3.28084;                          // ft  → m
        if (!a["gs"].isNull())
            s.velocity      = a["gs"].as<double>()       / 1.94384;   // kts → m/s
        if (!a["track"].isNull())
            s.heading       = a["track"].as<double>();                  // degrees unchanged
        if (!a["baro_rate"].isNull())
            s.vertical_rate = a["baro_rate"].as<double>() / 196.85;   // ft/min → m/s

        s.distance_km = dist;
        s.bearing_deg = computeBearingDeg(centerLat, centerLon, lat, lon);

        outStateVectors.push_back(s);
    }

    http.end();
    Log.printf("Tar1090Fetcher: %d tracked, %d on the ground (skipped), %d within %.0f km\n",
               tracked, grounded, inRadius, radiusKm);
    return true;
}
