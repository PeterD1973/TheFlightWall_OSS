/*
Purpose: Orchestrate fetching and enrichment of flight data for display.
Flow:
1) Use BaseStateVectorFetcher to fetch nearby state vectors by geo filter.
2) Classify every aircraft as airline, military or GA (AircraftClassifier).
3) Airline traffic: fetch enrichment data (adsbdb primary with hexdb.io filling
   its gaps, then AeroAPI / OpenSky as fallbacks),
   then humanise it from local LittleFS tables: aircraft type names, curated airline
   names and airport names.  Nothing here needs the network.
   Military and GA: admitted from the state vector.  Neither has route data in any
   source we use, so there is no route lookup.  When the feed left out the registration
   or type (OpenSky always does), one cached airframe lookup by transponder address
   fills them in — nearest aircraft first, a few per cycle (core/AirframeCache.h).
4) Sort by distance (nearest first).
Output: fills outStates/outFlights with EVERYTHING seen, so the radar scope can
plot all of it.  Which of those the cards and the radar detail column may
describe is decided later by isDisplayable() (core/FlightFilter.h).  Returns the
number that are displayable.
*/
#include <algorithm>
#include "core/FlightDataFetcher.h"
#include "core/CacheCap.h"
#include "config/RuntimeConfig.h"
#include "core/AircraftClassifier.h"
#include "core/FlightFilter.h"
#include "core/InlineRoute.h"
#include "utils/TelnetLogger.h"

// Upper bound on aircraft carried per cycle.  Every one is a FlightInfo with
// its own heap strings, and the heap is the scarce resource here — it is also
// what the TLS stack needs contiguous blocks of.  States are sorted nearest
// first, so what gets dropped is the farthest traffic.
static constexpr size_t kMaxPlottedAircraft = 64;

// Overwrite the live fields from the current state vector, converting to the
// display units: feet, knots, feet per minute.
static void applyTelemetry(FlightInfo &info, const StateVector &s)
{
    if (!isnan(s.baro_altitude)) info.baro_altitude  = s.baro_altitude * 3.28084;
    if (!isnan(s.velocity))      info.velocity       = s.velocity      * 1.94384;
    if (!isnan(s.heading))       info.heading        = s.heading;
    if (!isnan(s.vertical_rate)) info.vertical_rate  = s.vertical_rate * 196.85;
    info.distance_km = s.distance_km;
    info.bearing_deg = s.bearing_deg;
}

// A flight built from the state vector alone: no lookups, no network.  What it
// carries is whatever the ADS-B source volunteered — registration and type from
// tar1090 when that is the source, nothing extra from OpenSky.
static FlightInfo makeBasicFlight(const StateVector &s, FlightCategory category)
{
    FlightInfo f;
    f.icao24        = s.icao24;
    f.category      = category;
    f.registration  = s.registration;
    f.aircraft_code = s.aircraft_type;

    // Something has to identify the aircraft: its callsign, failing that its
    // tail number, failing that the bare transponder address.
    if (s.callsign.length())          f.ident = s.callsign;
    else if (s.registration.length()) f.ident = s.registration;
    else { f.ident = s.icao24; f.ident.toUpperCase(); }

    applyTelemetry(f, s);
    return f;
}

FlightDataFetcher::FlightDataFetcher(BaseStateVectorFetcher *stateFetcher,
                                     BaseFlightFetcher      *flightFetcher,
                                     HttpJson               &http,
                                     BaseLogoStore          *logoStore,
                                     AirportNameStore       *airportNames,
                                     OwnerStore             *owners,
                                     AirlineNameStore       *airlineNames,
                                     AircraftTypeStore      *aircraftTypes)
    : _stateFetcher(stateFetcher), _flightFetcher(flightFetcher), _http(http),
      _logoStore(logoStore), _airportNames(airportNames), _owners(owners),
      _airlineNames(airlineNames), _aircraftTypes(aircraftTypes) {}

void FlightDataFetcher::applyOwner(FlightInfo &f)
{
    if (_owners && f.icao24.length())
        _owners->getOwner(f.icao24, f.owner);
}

void FlightDataFetcher::applyAircraftNames(FlightInfo &f)
{
    if (!_aircraftTypes || f.aircraft_code.length() == 0)
        return;

    String key = f.aircraft_code;
    key.toUpperCase();

    auto it = _typeNames.find(key);
    if (it == _typeNames.end())
    {
        if (_typeNames.size() >= kMaxTypeNames)
            _typeNames.clear();
        TypeNames names;
        _aircraftTypes->getAircraftNames(key, names.shortName, names.fullName);
        it = _typeNames.emplace(key, names).first;     // a miss is stored too, as empty names
    }

    if (it->second.shortName.length())
        f.aircraft_display_name_short = it->second.shortName;
    if (it->second.fullName.length())
        f.aircraft_display_name_full = it->second.fullName;
}

bool FlightDataFetcher::applyInlineRoute(const StateVector &s, FlightInfo &info)
{
    if (!s.hasInlineRoute())
        return false;

    RoutePlausibility::GeoPoint at;
    at.lat = s.lat;
    at.lon = s.lon;

    const InlineRoute::Decision d = InlineRoute::judge(
        s.origin_iata.c_str(), s.dest_iata.c_str(), at, s.heading,
        [this](const std::string &iata, std::string &icao) {
            String out;
            if (!_iataCodes || !_iataCodes->getIcaoCode(String(iata.c_str()), out))
                return false;
            icao = out.c_str();
            return true;
        },
        [this](const std::string &icao, RoutePlausibility::GeoPoint &out) {
            return _airportNames &&
                   _airportNames->getAirportPosition(String(icao.c_str()), out.lat, out.lon);
        });

    if (d.verdict == InlineRoute::Verdict::Rejected)
    {
        Log.printf("FlightDataFetcher: %s route %s→%s from the position feed dropped — %s; "
                   "looking it up instead\n", s.callsign.c_str(), s.origin_iata.c_str(),
                   s.dest_iata.c_str(), d.note.c_str());
        return false;
    }
    if (d.verdict != InlineRoute::Verdict::Accepted)
        return false;

    info.origin.code_iata      = s.origin_iata;
    info.destination.code_iata = s.dest_iata;
    info.origin.code_icao      = d.originIcao.c_str();
    info.destination.code_icao = d.destinationIcao.c_str();

    if (s.airline_icao.length())   info.operator_icao = s.airline_icao;
    if (s.flight_number.length())  info.ident_iata    = s.flight_number;

    if (d.note.length())
        Log.printf("FlightDataFetcher: %s route %s→%s from the position feed used, %s\n",
                   s.callsign.c_str(), s.origin_iata.c_str(), s.dest_iata.c_str(), d.note.c_str());
    return true;
}

bool FlightDataFetcher::applyAirframe(FlightInfo &f, unsigned long nowMs, int &budget,
                                      bool mayFetch)
{
    if (f.icao24.length() == 0)
        return false;
    if (!Airframe::wantsLookup(f.registration.length() > 0, f.aircraft_code.length() > 0, true))
        return false;

    std::string key(f.icao24.c_str());
    for (char &c : key)
        c = (char)toupper((unsigned char)c);

    const Airframe::Entry *hit = _airframes.find(key, nowMs);
    if (!hit)
    {
        if (!mayFetch || budget <= 0 || !_flightFetcher)
            return false;
        --budget;

        String reg, type;
        const AirframeResult r = _flightFetcher->lookupAirframe(f.icao24, reg, type);
        const Airframe::Kind kind = r == AirframeResult::Found    ? Airframe::Kind::Found
                                  : r == AirframeResult::NotFound ? Airframe::Kind::NotFound
                                                                  : Airframe::Kind::Failed;
        _airframes.put(key, kind, std::string(reg.c_str()), std::string(type.c_str()), nowMs);
        Log.printf("FlightDataFetcher: airframe %s -> reg=%s type=%s (%s)\n", key.c_str(),
                   reg.length() ? reg.c_str() : "-", type.length() ? type.c_str() : "-",
                   kind == Airframe::Kind::Found    ? "found"
                 : kind == Airframe::Kind::NotFound ? "unknown" : "lookup failed, will retry");
        hit = _airframes.find(key, nowMs);
        if (!hit)
            return false;
    }

    bool set = false;
    if (f.registration.length() == 0 && !hit->registration.empty())
    {
        f.registration = hit->registration.c_str();
        set = true;
    }
    if (f.aircraft_code.length() == 0 && !hit->type.empty())
    {
        f.aircraft_code = hit->type.c_str();
        set = true;
    }
    return set;
}

size_t FlightDataFetcher::fetchFlights(std::vector<StateVector> &outStates,
                                       std::vector<FlightInfo> &outFlights)
{
    outStates.clear();
    outFlights.clear();

    bool ok = _stateFetcher->fetchStateVectors(
        g_config.center_lat,
        g_config.center_lon,
        g_config.radius_km,
        outStates);
    _lastFetchOk = ok;
    if (!ok)
        return 0;

    // Aircraft on the ground are never shown — not on the cards, not on the radar —
    // whatever the minimum-altitude setting.  The fetchers already skip the ones they
    // can see are grounded; this is the one place that guarantees it for every source.
    {
        const size_t before = outStates.size();
        outStates.erase(std::remove_if(outStates.begin(), outStates.end(),
                            [](const StateVector &s) { return s.on_ground; }),
                        outStates.end());
        if (outStates.size() != before)
            Log.printf("FlightDataFetcher: dropped %u aircraft on the ground\n",
                       (unsigned)(before - outStates.size()));
    }

    // Evict stale cache entries so RAM doesn't accumulate across long uptimes
    const unsigned long nowMs = millis();
    for (auto it = _flightCache.begin(); it != _flightCache.end(); )
        it = (nowMs >= it->second.expiryMs) ? _flightCache.erase(it) : std::next(it);

    const unsigned long cacheTtlMs =
        (unsigned long)g_config.aeroapi_cache_ttl_seconds * 1000UL;

    Log.printf("FlightDataFetcher: free heap: %u B  max block: %u B\n",
               (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());

    // Process nearest aircraft first so the lookup budget goes to the most likely
    // display candidates.
    std::sort(outStates.begin(), outStates.end(),
        [](const StateVector &a, const StateVector &b) {
            return a.distance_km < b.distance_km;
        });

    // One allocation up front rather than doubling its way up; clear() keeps
    // the capacity, so after the first busy cycle this costs nothing.
    outFlights.reserve(std::min(outStates.size(), kMaxPlottedAircraft));

    const size_t totalStates = outStates.size();
    size_t stateIdx = 0;

    // In nearest-only mode, once the nearest displayable flight has been found
    // there is nothing left to look up — but the radar scope still wants the
    // remaining traffic plotted.  So the loop carries on, and the rest are
    // admitted without spending any further network calls.
    bool lookupsExhausted = false;

    // GA and military aircraft whose feed gave no registration or type may cost an airframe
    // lookup each; this many per cycle, nearest first (core/AirframeCache.h).
    int airframeBudget = Airframe::kLookupsPerCycle;

    for (const StateVector &s : outStates)
    {
        ++stateIdx;

        if (outFlights.size() >= kMaxPlottedAircraft)
        {
            Log.printf("FlightDataFetcher: carrying %u aircraft already — dropping the "
                       "%u farthest\n", (unsigned)kMaxPlottedAircraft,
                       (unsigned)(totalStates - stateIdx + 1));
            break;
        }

        const FlightCategory category =
            classifyAircraft(s.icao24.c_str(), s.callsign.c_str(), s.db_flags);

        // Military and GA: admitted straight from the state vector.
        if (category != FLIGHT_CATEGORY_AIRLINE)
        {
            FlightInfo basic = makeBasicFlight(s, category);
            applyOwner(basic);
            // The cache is free to read; the network only for an aircraft the cards will
            // describe, and not once the nearest-only display already has its flight.
            if (applyAirframe(basic, nowMs, airframeBudget,
                              !lookupsExhausted && isDisplayable(basic)) &&
                s.callsign.length() == 0 && basic.registration.length())
                basic.ident = basic.registration;     // was the bare address
            applyAircraftNames(basic);       // "R44" shows as "Robinson R44", from the local table
            outFlights.push_back(basic);

            if (g_config.display_nearest_only && !lookupsExhausted &&
                isDisplayable(outFlights.back()))
            {
                lookupsExhausted = true;
                Log.printf("FlightDataFetcher: nearest displayable flight (%s) is %s — "
                           "no further lookups\n", outFlights.back().ident.c_str(),
                           basic.owner.length()                   ? "private"
                           : category == FLIGHT_CATEGORY_MILITARY ? "military" : "GA");
            }
            continue;
        }

        FlightInfo info;

        auto it = _flightCache.find(s.callsign);
        if (it != _flightCache.end() && nowMs < it->second.expiryMs)
        {
            // Cache hit — reuse static enrichment data (logos are NOT cached,
            // see below — they are reloaded from LittleFS on every cycle)
            info = it->second.info;
            it->second.lastSeenMs = nowMs;   // still overhead: keep it when the cache is full
            Log.printf("FlightDataFetcher: [%u/%u] cache hit for %s\n",
                       stateIdx, totalStates, s.callsign.c_str());
        }
        else if (lookupsExhausted)
        {
            // Nearest-only and the nearest displayable flight is already in
            // hand: plot this one from the state vector, no network call.
            info.ident = s.callsign;
        }
        else
        {
            // Cache miss — fetch from adsbdb (primary, hexdb filling its gaps) / AeroAPI / OpenSky
            Log.printf("FlightDataFetcher: [%u/%u] fetching %s\n",
                       stateIdx, totalStates, s.callsign.c_str());

            // The position feed already knows the airframe's registration and type
            // when it carries them (tar1090, adsb.lol): pass them in, and the fetchers
            // skip the aircraft lookup they would otherwise make for those fields.
            // They fill only what is still empty, so what the feed said stands.
            info.registration  = s.registration;
            info.aircraft_code = s.aircraft_type;

            // Where the aircraft is and which way it is heading, for judging the route
            // the lookups return (core/RoutePlausibility.h).
            info.lat     = s.lat;
            info.lon     = s.lon;
            info.heading = s.heading;

            // A route that came inside the position feed (Flightradar24) and fits the
            // aircraft needs no lookup at all: the feed also gave the registration and type
            // when it had them, and one cached airframe lookup fills whichever it did not.
            // A route that does not fit, or none, goes through the lookups as usual.
            bool fetchOk;
            if (applyInlineRoute(s, info))
            {
                fetchOk    = true;
                info.ident = s.callsign;
                info.icao24 = s.icao24;
                applyAirframe(info, nowMs, airframeBudget, true);
            }
            else
                fetchOk = _flightFetcher->fetchFlightInfo(s.callsign, s.icao24, info);

            if (info.ident.length() == 0)
                info.ident = s.callsign;

            // A definitive answer, route or not.  Cached with the entry, so a flight
            // with no route data stays displayable (as "No route") until the entry expires.
            info.route_looked_up = fetchOk;

            // With no route there is often no operator either (the lookups then know only
            // the registered owner).  An airline-style callsign names its operator in its
            // first three letters ("BAW" in "BAW117"), which is enough to find the logo and
            // the curated name.
            if (info.operator_icao.length() == 0 && s.callsign.length() >= 4 &&
                isalpha((unsigned char)s.callsign[0]) && isalpha((unsigned char)s.callsign[1]) &&
                isalpha((unsigned char)s.callsign[2]) && isdigit((unsigned char)s.callsign[3]))
                info.operator_icao = s.callsign.substring(0, 3);

            // Resolve human-readable aircraft type names from the local table — both the
            // short form ("A320neo") and the full one ("Airbus A320neo").  A type that is
            // not in the table is shown by its ICAO code.
            applyAircraftNames(info);

            // Resolve the airline name from the curated table.  adsbdb supplies the
            // airline's legal name, often too long for the panel ("Scandinavian Airlines
            // System"), and when it has no route at all, hexdb and adsbdb supply only the
            // registered *owner*, which is often a leasing company ("SMBC Aviation
            // Capital") rather than the airline actually flying.  The table is keyed by the
            // operator code, so it wins wherever it has an entry; whatever the lookups
            // gave us stays as the fallback.
            if (_airlineNames && info.operator_icao.length())
            {
                String airlineName;
                if (_airlineNames->getAirlineName(info.operator_icao, airlineName))
                    info.airline_display_name_full = airlineName;
            }

            // Resolve short airport names (e.g. "London Heathrow") from the
            // LittleFS table.  Offline and cheap, so it runs for every route
            // source.  A miss is normal — unscheduled fields are not in the
            // table — and the display falls back to the IATA / ICAO code.
            if (_airportNames)
            {
                _airportNames->getAirportName(info.origin.code_icao,      info.origin.name);
                _airportNames->getAirportName(info.destination.code_icao, info.destination.name);
            }

            // Only cache when AeroAPI responded successfully.  Transient failures
            // (network error, timeout, truncated JSON) are NOT cached so the next
            // cycle retries the flight fresh.  A successful 200 with no route data
            // (GA / unknown) uses the shorter fail-TTL to avoid repeated lookups.
            if (fetchOk)
            {
                // An airport counts by either code: a route from the position feed may
                // carry an IATA code the table could not turn into an ICAO one.
                const bool hasRoute =
                    (info.origin.code_icao.length() > 0      || info.origin.code_iata.length() > 0) &&
                    (info.destination.code_icao.length() > 0 || info.destination.code_iata.length() > 0);
                const unsigned long ttlMs = hasRoute
                    ? cacheTtlMs
                    : (unsigned long)g_config.aeroapi_fail_cache_ttl_seconds * 1000UL;
                CachedFlightEntry entry;
                entry.info     = info;       // airline_logo_rgb565 is empty here — good
                entry.expiryMs = nowMs + ttlMs;
                entry.lastSeenMs = nowMs;
                CacheCap::makeRoom(_flightCache, s.callsign, kMaxFlightCache, nowMs);
                _flightCache[s.callsign] = entry;
            }
            else
            {
                Log.printf("FlightDataFetcher: transient error for %s — skipping cache, will retry\n",
                           s.callsign.c_str());
            }
        }

        // Load logo fresh from LittleFS on every cycle (cache hit or miss).
        // This keeps logo pixels out of the heap-resident cache and avoids the
        // fragmentation that causes MBEDTLS_ERR_SSL_ALLOC_FAILED (-32512).
        if (_logoStore && info.operator_icao.length())
            _logoStore->getAirlineLogo(info.operator_icao, info.airline_logo_rgb565);

        // Always apply live telemetry from the current StateVector
        applyTelemetry(info, s);

        // Never read back from the cache: set fresh every cycle.
        info.icao24   = s.icao24;
        info.category = category;
        applyOwner(info);       // after the cache read, so an owner is never cached

        // Apply local ADS-B enrichment as fallback — only fills gaps left by
        // the lookups.  Needed even though the feed's values are passed in above: a
        // source that overwrites them with its own empty answer (AeroAPI), and a
        // cache hit from before the feed supplied them, both leave a gap here.
        if (info.registration.length() == 0 && s.registration.length() > 0)
            info.registration = s.registration;
        if (info.aircraft_code.length() == 0 && s.aircraft_type.length() > 0)
            info.aircraft_code = s.aircraft_type;
        // A type that arrived only now (a cached entry from before the feed supplied one)
        // has no names yet; resolve them.  Free when the type is already remembered.
        if (info.aircraft_display_name_short.length() == 0 && info.aircraft_code.length() > 0)
            applyAircraftNames(info);

        outFlights.push_back(info);

        // Showing only the nearest flight: stop spending API calls as soon as
        // one displayable result is in hand, so distant aircraft don't consume
        // lookup budget.  The loop itself carries on — see lookupsExhausted.
        if (g_config.display_nearest_only && !lookupsExhausted && isDisplayable(info))
        {
            lookupsExhausted = true;
            Log.printf("FlightDataFetcher: nearest displayable flight (%s) — "
                       "no further lookups\n", s.callsign.c_str());
        }
    }

    // Lookups for this pass are done: free the TLS buffers rather than hold them
    // idle until the next cache miss.
    _http.close();

    // Sort nearest first, so the display's filtered view of this list is nearest
    // first too and nearest-only can simply take the first entry.
    std::sort(outFlights.begin(), outFlights.end(),
        [](const FlightInfo &a, const FlightInfo &b) {
            return a.distance_km < b.distance_km;
        });

    // Nothing is discarded here any more — the radar scope plots all of it.
    // What the cards and the radar detail column may describe is the display's
    // business, via isDisplayable().
    size_t airline = 0, military = 0, ga = 0, owned = 0, displayable = 0;
    for (const FlightInfo &f : outFlights)
    {
        if      (f.category == FLIGHT_CATEGORY_MILITARY) ++military;
        else if (f.category == FLIGHT_CATEGORY_GA)       ++ga;
        else                                             ++airline;
        if (f.owner.length()) ++owned;     // overlaps the categories: any can be private
        if (isDisplayable(f)) ++displayable;
    }
    Log.printf("FlightDataFetcher: %u aircraft (%u airline, %u military, %u GA; "
               "%u with a known owner), %u displayable\n", (unsigned)outFlights.size(),
               (unsigned)airline, (unsigned)military, (unsigned)ga, (unsigned)owned,
               (unsigned)displayable);

    return displayable;
}
