/*
Purpose: Fetch live aircraft from adsb.lol's open /v2 API and turn them into
StateVectors.  See AdsbLolFetcher.h for the design, and for the credit to the project
this was derived from.

GET https://api.adsb.lol/v2/lat/{lat}/lon/{lon}/dist/{nm}
Header x-api-key: <key> when g_config.adsblol_key is set (RuntimeConfig); otherwise none.
Row (every field optional in practice): hex, flight, r (registration), t (ICAO type),
lat, lon, alt_baro (feet, or the string "ground"), alt_geom, gs (knots), track,
baro_rate / geom_rate (ft/min), seen_pos (seconds), and ~40 more that are discarded.
*/
#include "adapters/AdsbLolFetcher.h"
#include "config/RuntimeConfig.h"
#include "config/TimingConfiguration.h"
#include "utils/GeoUtils.h"
#include "utils/ReadsbFeed.h"
#include "utils/TelnetLogger.h"

static constexpr const char *kHost = "https://api.adsb.lol";

// adsb.lol asks API clients to identify themselves with contact details.
static constexpr const char *kUserAgent =
    "TheFlightWall/1.0 (+https://github.com/PeterD1973/TheFlightWall_OSS)";

// adsb.lol reports feet / knots / ft-per-minute; StateVector is SI (OpenSky's units)
// and FlightDataFetcher converts back for display, so convert on the way in, exactly
// as Tar1090Fetcher does.
static constexpr double kFeetToMeters        = 1.0 / 3.28084;
static constexpr double kKnotsToMetersPerSec = 1.0 / 1.94384;
static constexpr double kFpmToMetersPerSec   = 1.0 / 196.85;
static constexpr double kKmPerNm             = 1.852;

// Same rule as Tar1090Fetcher: a position older than this is an aircraft that has
// probably left, not one worth drawing.
static constexpr double kMaxPositionAgeS = 30.0;

bool AdsbLolFetcher::fetchStateVectors(double centerLat,
                                       double centerLon,
                                       double radiusKm,
                                       std::vector<StateVector> &outStateVectors)
{
    // The API takes whole nautical miles, capped at 250.  Round UP so the circle we
    // ask for always covers the one we want; the haversine test below trims the rest.
    long radiusNm = (long)ceil(radiusKm / kKmPerNm);
    if (radiusNm < 1)   radiusNm = 1;
    if (radiusNm > 250) radiusNm = 250;

    const String url = String(kHost) + "/v2/lat/" + String(centerLat, 4) +
                       "/lon/" + String(centerLon, 4) + "/dist/" + String(radiusNm);

    JsonDocument filter;
    Readsb::adsbLolFilter(filter);
    JsonDocument doc;

    HttpJsonOptions opts;
    opts.timeoutMs        = TimingConfiguration::ADSBLOL_TIMEOUT_MS;
    opts.connectTimeoutMs = TimingConfiguration::ADSBLOL_CONNECT_TIMEOUT_MS;
    opts.handshakeTimeoutS = TimingConfiguration::ADSBLOL_HANDSHAKE_TIMEOUT_SECONDS;
    opts.connectRetries   = TimingConfiguration::ADSBLOL_CONNECT_RETRIES;
    opts.userAgent        = kUserAgent;
    // An optional key lifts the anonymous 500 requests/day per IP limit.  Blank means
    // no header at all: the request goes out anonymously.
    // A key the server has refused (401) is not sent again, so a typo costs one retry
    // rather than the whole feed; entering a different key tries again.
    const bool useKey = g_config.adsblol_key[0] && _rejectedKey != g_config.adsblol_key;
    if (useKey)
        opts.apiKey = g_config.adsblol_key;

    HttpJsonResult r = _http.getJson(url, doc, &filter, &_breaker, opts);
    if (r != HttpJsonResult::Ok && useKey &&
        (_http.lastStatus() == 401 || _http.lastStatus() == 403))
    {
        Log.println("AdsbLolFetcher: adsb.lol rejected the API key — sending requests "
                    "anonymously until it is changed");
        _rejectedKey = g_config.adsblol_key;
        opts.apiKey = nullptr;
        doc.clear();
        r = _http.getJson(url, doc, &filter, &_breaker, opts);
    }
    if (r != HttpJsonResult::Ok)
        return false;

    JsonArrayConst ac = doc["ac"].as<JsonArrayConst>();
    if (ac.isNull())
    {
        Log.println("AdsbLolFetcher: no 'ac' array in response");
        return false;
    }

    int tracked = 0, grounded = 0, inRadius = 0;
    for (JsonObjectConst a : ac)
    {
        ++tracked;

        // Aircraft on the surface are never wanted, so leave them out before any
        // StateVector is built.  alt_baro is the string "ground" for these; read as a
        // number it would be 0 ft and sail past a minimum-altitude filter.
        bool ground = false;
        double altFt = Readsb::altitudeFeet(a["alt_baro"], ground);
        if (ground)
        {
            ++grounded;
            continue;
        }
        if (isnan(altFt))
            altFt = Readsb::number(a["alt_geom"]);

        const double lat = Readsb::number(a["lat"]);
        const double lon = Readsb::number(a["lon"]);
        if (isnan(lat) || isnan(lon))
            continue;

        const double seenPos = Readsb::number(a["seen_pos"]);
        if (!isnan(seenPos) && seenPos > kMaxPositionAgeS)
            continue;

        const double dist = haversineKm(centerLat, centerLon, lat, lon);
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

        // Airframe fields from the feed's own database.  Often present, not always;
        // FlightDataFetcher uses them to skip the matching enrichment lookups.
        String reg = a["r"] | "";
        reg.trim();
        s.registration = reg;

        String typ = a["t"] | "";
        typ.trim();
        s.aircraft_type = typ;

        // The feed's database flags (bit 0 = military), as tar1090 gives them; absent
        // for an aircraft with no flags, which reads as 0.
        s.db_flags = a["dbFlags"] | 0;

        s.lat       = lat;
        s.lon       = lon;
        s.on_ground = false;

        if (!isnan(altFt))
            s.baro_altitude = altFt * kFeetToMeters;
        s.geo_altitude = s.baro_altitude;

        const double gs = Readsb::number(a["gs"]);
        if (!isnan(gs))
            s.velocity = gs * kKnotsToMetersPerSec;

        s.heading = Readsb::number(a["track"]);        // degrees, unchanged; NAN if unknown

        double rateFpm = Readsb::number(a["baro_rate"]);
        if (isnan(rateFpm))
            rateFpm = Readsb::number(a["geom_rate"]);
        if (!isnan(rateFpm))
            s.vertical_rate = rateFpm * kFpmToMetersPerSec;

        s.distance_km = dist;
        s.bearing_deg = computeBearingDeg(centerLat, centerLon, lat, lon);

        outStateVectors.push_back(s);
    }

    Log.printf("AdsbLolFetcher: %d tracked, %d on the ground (skipped), %d within %.0f km "
               "(free heap %u B, max block %u B)\n",
               tracked, grounded, inRadius, radiusKm,
               (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
    return true;
}
