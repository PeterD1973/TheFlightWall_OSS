/*
Purpose: Fetch live aircraft from Flightradar24's internal feed.js and turn them into
StateVectors.  See FlightRadar24Fetcher.h for what this is, why it is opt-in, and the credit
to the project it was derived from; utils/Fr24Feed.h for the reply layout.

GET https://data-cloud.flightradar24.com/zones/fcgi/feed.js?bounds=N,S,W,E&...
*/
#include "adapters/FlightRadar24Fetcher.h"
#include "config/RuntimeConfig.h"
#include "config/TimingConfiguration.h"
#include "utils/GeoUtils.h"
#include "utils/TelnetLogger.h"

static constexpr const char *kHost = "https://data-cloud.flightradar24.com";

// What separates a 200 from a 403: the endpoint checks that the request looks like the
// web page's own.  See FlightRadar24Fetcher.h.
static constexpr const char *kBrowserUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
    "Chrome/122.0 Safari/537.36";
static const HttpHeader kHeaders[] = {
    {"Origin",  "https://www.flightradar24.com"},
    {"Referer", "https://www.flightradar24.com/"},
};

// FR24 reports feet / knots / ft-per-minute; StateVector is SI (OpenSky's units) and
// FlightDataFetcher converts back for display, so convert on the way in.
static constexpr double kFeetToMeters        = 1.0 / 3.28084;
static constexpr double kKnotsToMetersPerSec = 1.0 / 1.94384;
static constexpr double kFpmToMetersPerSec   = 1.0 / 196.85;

struct FlightRadar24Fetcher::Pass
{
    Fr24::RowScanner          scanner;
    std::vector<StateVector> *out = nullptr;
    double centerLat = 0, centerLon = 0, radiusKm = 0;
    int    tracked = 0, grounded = 0, inRadius = 0, unreadable = 0;
};

FlightRadar24Fetcher::FlightRadar24Fetcher(HttpJson &http)
    : _http(http),
      _backoff(TimingConfiguration::FR24_REFUSED_BLOCK_MS,
               TimingConfiguration::FR24_REFUSED_BLOCK_MAX_MS) {}

void FlightRadar24Fetcher::onBody(void *ctx, const uint8_t *data, size_t len)
{
    Pass &p = *static_cast<Pass *>(ctx);
    p.scanner.feed(data, len, [&p](const char *json, size_t n)
    {
        ++p.tracked;

        Fr24::Row r;
        if (!Fr24::parseRow(json, n, r))
        {
            ++p.unreadable;
            return;
        }

        // Aircraft on the surface are never wanted.  (The request asks FR24 to leave them
        // out with gnd=0; this is for any that slip through.)
        if (r.onGround)
        {
            ++p.grounded;
            return;
        }

        const double dist = haversineKm(p.centerLat, p.centerLon, r.lat, r.lon);
        if (dist > p.radiusKm)          // the request is a rectangle; trim it to the circle
            return;

        if (g_config.min_altitude_ft >= 0 && !isnan(r.altitudeFt) &&
            r.altitudeFt < (double)g_config.min_altitude_ft)
            return;

        ++p.inRadius;

        StateVector s;
        s.icao24        = r.icao24.c_str();
        s.callsign      = r.callsign.c_str();
        s.registration  = r.registration.c_str();
        s.aircraft_type = r.aircraftType.c_str();
        s.origin_iata   = r.originIata.c_str();
        s.dest_iata     = r.destIata.c_str();
        s.flight_number = r.flightNumber.c_str();
        s.airline_icao  = r.airlineIcao.c_str();

        s.lat       = r.lat;
        s.lon       = r.lon;
        s.on_ground = false;
        if (!isnan(r.altitudeFt))
            s.baro_altitude = r.altitudeFt * kFeetToMeters;
        s.geo_altitude = s.baro_altitude;       // FR24 gives one altitude
        if (!isnan(r.speedKt))
            s.velocity = r.speedKt * kKnotsToMetersPerSec;
        s.heading = r.trackDeg;                 // degrees; NAN if unknown
        if (!isnan(r.vrateFpm))
            s.vertical_rate = r.vrateFpm * kFpmToMetersPerSec;

        s.distance_km = dist;
        s.bearing_deg = computeBearingDeg(p.centerLat, p.centerLon, r.lat, r.lon);

        p.out->push_back(s);
    });
}

bool FlightRadar24Fetcher::fetchStateVectors(double centerLat,
                                             double centerLon,
                                             double radiusKm,
                                             std::vector<StateVector> &outStateVectors)
{
    const uint32_t now = millis();
    if (_backoff.blocked(now))
    {
        Log.printf("FlightRadar24Fetcher: refused earlier — leaving the feed alone for "
                   "another %u min\n", (unsigned)((_backoff.remainingMs(now) + 59999) / 60000));
        return false;
    }

    double latMin, latMax, lonMin, lonMax;
    centeredBoundingBox(centerLat, centerLon, radiusKm, latMin, latMax, lonMin, lonMax);

    // FR24's bounds order is north, south, west, east.  gnd=0 leaves parked aircraft out;
    // maxage / estimated=0 keep to aircraft seen in the last 90 s at their reported
    // position, so a wall never draws one that has left coverage.
    const String url = String(kHost) + "/zones/fcgi/feed.js?bounds=" +
                       String(latMax, 4) + "," + String(latMin, 4) + "," +
                       String(lonMin, 4) + "," + String(lonMax, 4) +
                       "&faa=1&mlat=1&flarm=1&adsb=1&air=1&gnd=0&vehicles=0"
                       "&estimated=0&maxage=90&gliders=0&stats=0";

    HttpJsonOptions opts;
    opts.timeoutMs         = TimingConfiguration::FR24_TIMEOUT_MS;
    opts.connectTimeoutMs  = TimingConfiguration::FR24_CONNECT_TIMEOUT_MS;
    opts.handshakeTimeoutS = TimingConfiguration::FR24_HANDSHAKE_TIMEOUT_SECONDS;
    opts.connectRetries    = TimingConfiguration::FR24_CONNECT_RETRIES;
    opts.userAgent         = kBrowserUserAgent;
    opts.extraHeaders      = kHeaders;
    opts.extraHeaderCount  = sizeof(kHeaders) / sizeof(kHeaders[0]);

    Pass pass;
    pass.out       = &outStateVectors;
    pass.centerLat = centerLat;
    pass.centerLon = centerLon;
    pass.radiusKm  = radiusKm;

    const HttpJsonResult r = _http.getStreamed(url, &FlightRadar24Fetcher::onBody, &pass,
                                               &_breaker, opts);
    if (r != HttpJsonResult::Ok)
    {
        const int status = _http.lastStatus();
        if (status == 401 || status == 403 || status == 429)
        {
            const uint32_t blockMs = _backoff.recordRefused(millis());
            Log.printf("FlightRadar24Fetcher: HTTP %d — Flightradar24 has refused the request. "
                       "Not asking again for %u min\n", status, (unsigned)(blockMs / 60000));
        }
        return false;
    }

    // A 200 that is not the feed object — an error page, or a layout change — is a failure
    // however politely it was delivered.
    if (!pass.scanner.sawRoot())
    {
        Log.println("FlightRadar24Fetcher: reply was not a JSON object — has the feed changed?");
        return false;
    }

    _backoff.recordSuccess();

    Log.printf("FlightRadar24Fetcher: %d tracked, %d on the ground (skipped), %d within %.0f km",
               pass.tracked, pass.grounded, pass.inRadius, radiusKm);
    if (pass.unreadable || pass.scanner.oversized())
        Log.printf(", %d unreadable rows, %u too long", pass.unreadable, pass.scanner.oversized());
    Log.printf(" (free heap %u B, max block %u B)\n",
               (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());

    // A feed that had aircraft but not one we could read means the layout has moved on,
    // which is a failure, not an empty sky.
    if (pass.tracked > 0 && pass.unreadable == pass.tracked)
    {
        Log.println("FlightRadar24Fetcher: no row could be read — has the feed layout changed?");
        outStateVectors.clear();
        return false;
    }
    return true;
}
