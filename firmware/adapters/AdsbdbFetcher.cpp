/*
Purpose: Primary flight enrichment via adsbdb.com, with hexdb.io as the per-field
fallback.  See AdsbdbFetcher.h for the design, and for the credit to the project
this was derived from.

Flow per uncached callsign:
  1. adsbdb aircraft by ICAO24   → registration, type, operator, registered owner
                                   (skipped when the position feed already supplied the
                                   registration AND the type — tar1090 and adsb.lol do)
  2. adsbdb route by callsign    → origin/destination (ICAO + IATA), airline
  3. hexdb route                 → also fetched when the airport table is present, so the
                                   aircraft's position can choose between the two routes
                                   (core/RoutePlausibility.h); otherwise only if adsbdb had none
  3b. hexdb aircraft             → only for a field still empty after 1 and 2
  4. callsign prefix             → operator_icao, if nothing else supplied one

`outInfo` arrives pre-filled with whatever the feed knew; every lookup fills only what
is still empty, so the feed's values stand.

Lookups are batched by host — both adsbdb calls, then any hexdb ones — because
HttpJson holds a single connection: interleaving would re-handshake on every call.
*/
#include <ctype.h>
#include <vector>
#include "adapters/AdsbdbFetcher.h"
#include "utils/EnrichmentFilters.h"
#include "utils/JsonFields.h"
#include "utils/TelnetLogger.h"

static constexpr const char *kBase = "https://api.adsbdb.com/v0";

// ---------------------------------------------------------------------------
HttpJsonResult AdsbdbFetcher::lookupAircraft(const String &icao24, FlightInfo &out)
{
    String hex = icao24;
    hex.trim();
    hex.toUpperCase();
    if (hex.length() == 0)
        return HttpJsonResult::Failed;

    JsonDocument filter;
    EnrichmentFilters::adsbdbAircraft(filter);
    JsonDocument doc;
    const HttpJsonResult r = _http.getJson(String(kBase) + "/aircraft/" + hex,
                                           doc, &filter, &_breaker);
    if (r != HttpJsonResult::Ok)
        return r;

    JsonVariantConst ac = doc.as<JsonVariantConst>()["response"]["aircraft"];
    if (ac.isNull())
        return HttpJsonResult::NotFound;

    JsonFields::fillIfEmpty(out.registration,  ac["registration"]);
    JsonFields::fillIfEmpty(out.aircraft_code, ac["icao_type"]);
    // Same precedence as hexdb: the airframe's own operator code first.  May be null.
    JsonFields::fillIfEmpty(out.operator_icao, ac["registered_owner_operator_flag_code"]);
    JsonFields::fillIfEmpty(out.airline_display_name_full, ac["registered_owner"]);
    return r;
}

// ---------------------------------------------------------------------------
HttpJsonResult AdsbdbFetcher::lookupRoute(const String &callsign, FlightInfo &out, AdsbdbRoute &route)
{
    String cs = callsign;
    cs.trim();
    if (cs.length() == 0)
        return HttpJsonResult::Failed;

    JsonDocument filter;
    EnrichmentFilters::adsbdbRoute(filter);
    JsonDocument doc;
    const HttpJsonResult r = _http.getJson(String(kBase) + "/callsign/" + cs,
                                           doc, &filter, &_breaker);
    if (r != HttpJsonResult::Ok)
        return r;

    JsonVariantConst fr = doc.as<JsonVariantConst>()["response"]["flightroute"];
    if (fr.isNull())
        return HttpJsonResult::NotFound;

    // The airline for this callsign — better than the airframe's registered owner.
    // ident_iata / operator_iata are deliberately not taken: the display prefers
    // them to the callsign, and "BA117" where the wall has always shown "BAW117"
    // would be a visible change.
    JsonFields::fillIfEmpty(out.operator_icao, fr["airline"]["icao"]);
    if (const char *name = JsonFields::text(fr["airline"]["name"]))
        out.airline_display_name_full = name;

    // A route needs both ends; one without the other is no use to the display.
    const char *originIcao = JsonFields::text(fr["origin"]["icao_code"]);
    const char *destIcao   = JsonFields::text(fr["destination"]["icao_code"]);
    if (originIcao && destIcao)
    {
        route.present         = true;
        route.originIcao      = originIcao;
        route.destinationIcao = destIcao;
        if (const char *s = JsonFields::text(fr["origin"]["iata_code"]))      route.originIata = s;
        if (const char *s = JsonFields::text(fr["destination"]["iata_code"])) route.destinationIata = s;
    }
    return r;
}

// ---------------------------------------------------------------------------
void AdsbdbFetcher::applyRoute(FlightInfo &out, const RoutePlausibility::RouteLeg &leg,
                               const AdsbdbRoute &adsbdb)
{
    out.origin.code_icao      = leg.origin.c_str();
    out.destination.code_icao = leg.destination.c_str();
    out.origin.code_iata      = "";
    out.destination.code_iata = "";

    // adsbdb's own IATA codes, wherever it named the same airport.
    if (adsbdb.present)
    {
        if (adsbdb.originIcao.equalsIgnoreCase(out.origin.code_icao))
            out.origin.code_iata = adsbdb.originIata;
        if (adsbdb.destinationIcao.equalsIgnoreCase(out.destination.code_icao))
            out.destination.code_iata = adsbdb.destinationIata;
    }
    // Anything still without one comes from hexdb (cached after the first lookup).
    if (out.origin.code_iata.length() == 0 || out.destination.code_iata.length() == 0)
    {
        String o = out.origin.code_iata, d = out.destination.code_iata;
        _hexdb.resolveRouteIata(out);
        if (o.length()) out.origin.code_iata      = o;
        if (d.length()) out.destination.code_iata = d;
    }
}

// ---------------------------------------------------------------------------
AirframeResult AdsbdbFetcher::lookupAirframe(const String &icao24,
                                             String       &registration,
                                             String       &typeCode)
{
    if (icao24.length() == 0)
        return AirframeResult::Unavailable;

    // Into a scratch record, so the owner or operator these records also carry never
    // reaches a GA or military flight.
    FlightInfo scratch;
    bool answered = lookupAircraft(icao24, scratch) != HttpJsonResult::Failed;

    if (scratch.aircraft_code.length() == 0 || scratch.registration.length() == 0)
        if (_hexdb.lookupAircraft(icao24, scratch) != HttpJsonResult::Failed)
            answered = true;

    if (scratch.registration.length() == 0 && scratch.aircraft_code.length() == 0)
        return answered ? AirframeResult::NotFound : AirframeResult::Unavailable;

    if (scratch.registration.length())  registration = scratch.registration;
    if (scratch.aircraft_code.length()) typeCode     = scratch.aircraft_code;
    return AirframeResult::Found;
}

// ---------------------------------------------------------------------------
bool AdsbdbFetcher::fetchFlightInfo(const String &callsign,
                                    const String &icao24,
                                    FlightInfo   &outInfo)
{
    outInfo.ident = callsign;
    bool answered = false;       // any lookup got a definitive reply (200 or 404)

    // What the position feed already told us about the airframe.
    const bool feedType = outInfo.aircraft_code.length() > 0;
    const bool feedReg  = outInfo.registration.length()  > 0;

    // Aircraft before route, so the airframe's operator code outranks the route's
    // airline (as it does for hexdb) while the route's airline name outranks the
    // registered owner.  With both airframe fields already in hand there is nothing
    // here we need to ask for.  (The operator then comes from the route's airline or
    // the callsign prefix, which for the flight actually being flown is the better
    // answer anyway: the airframe's registered operator can be a lessor.)
    if (icao24.length() > 0 && !(feedType && feedReg) &&
        lookupAircraft(icao24, outInfo) != HttpJsonResult::Failed)
        answered = true;
    AdsbdbRoute adsbdbRoute;
    if (callsign.length() > 0 &&
        lookupRoute(callsign, outInfo, adsbdbRoute) != HttpJsonResult::Failed)
        answered = true;

    const bool adsbdbAircraft = outInfo.aircraft_code.length() > 0;
    const bool checkRoutes    = kCrossCheckRoutes && _airports && _airports->available();

    // ── hexdb.io, for the fields adsbdb did not supply ──────────────────────
    ++_flights;
    bool triedHexdbRoute = false, triedHexdbAircraft = false;
    // hexdb asked and did not answer (as opposed to answering "no such entry").
    bool hexdbRouteFailed = false, hexdbAircraftFailed = false;
    const char *routeSrc = "none";
    String routeNote;

    if (checkRoutes && callsign.length() > 0)
    {
        // Both sources' routes, then the aircraft's position decides.  hexdb is asked even
        // when adsbdb had a route, because adsbdb's is the one that goes stale.
        triedHexdbRoute = true;
        String hexRoute;
        const HttpJsonResult hr = _hexdb.lookupRouteString(callsign, hexRoute);
        if (hr != HttpJsonResult::Failed)
            answered = true;
        else
            hexdbRouteFailed = true;

        using namespace RoutePlausibility;
        RouteLeg adsbdbLeg{std::string(adsbdbRoute.originIcao.c_str()),
                           std::string(adsbdbRoute.destinationIcao.c_str())};
        for (char &ch : adsbdbLeg.origin)      ch = (char)toupper((unsigned char)ch);
        for (char &ch : adsbdbLeg.destination) ch = (char)toupper((unsigned char)ch);
        const std::vector<RouteLeg> hexLegs = parseLegs(hexRoute.c_str());

        GeoPoint where;
        where.lat = outInfo.lat;
        where.lon = outInfo.lon;
        const Choice choice = chooseRoute(
            adsbdbRoute.present ? &adsbdbLeg : nullptr, hexLegs, where, outInfo.heading,
            [this](const std::string &icao, GeoPoint &out) {
                return _airports->getAirportPosition(String(icao.c_str()), out.lat, out.lon);
            });

        if (choice.source != Source::None)
        {
            applyRoute(outInfo, choice.leg, adsbdbRoute);
            routeSrc = sourceName(choice.source);
            if (choice.source == Source::Hexdb && adsbdbRoute.present &&
                !(choice.leg == adsbdbLeg))
                ++_routeSwitched;
            if (choice.source == Source::Hexdb)
                ++_routeFallbacks;
        }
        else if (adsbdbRoute.present || !hexLegs.empty())
            ++_routeDropped;
        routeNote = choice.note.c_str();

        if (choice.source == Source::Hexdb && adsbdbRoute.present && !(choice.leg == adsbdbLeg))
            Log.printf("AdsbdbFetcher: %s route %s→%s from adsbdb does not fit the aircraft; "
                       "using hexdb's %s→%s\n", callsign.c_str(),
                       adsbdbRoute.originIcao.c_str(), adsbdbRoute.destinationIcao.c_str(),
                       choice.leg.origin.c_str(), choice.leg.destination.c_str());
        else if (choice.source == Source::None && routeNote.length())
            Log.printf("AdsbdbFetcher: %s no route — %s\n", callsign.c_str(), routeNote.c_str());
    }
    else
    {
        // The route check is off: adsbdb's route as it stands, hexdb only if there is none.
        if (adsbdbRoute.present)
        {
            applyRoute(outInfo, {std::string(adsbdbRoute.originIcao.c_str()),
                                 std::string(adsbdbRoute.destinationIcao.c_str())}, adsbdbRoute);
            routeSrc = "adsbdb";
        }
        else if (callsign.length() > 0)
        {
            triedHexdbRoute = true;
            ++_routeFallbacks;
            if (_hexdb.lookupRoute(callsign, outInfo) != HttpJsonResult::Failed)
                answered = true;
            else
                hexdbRouteFailed = true;
            if (outInfo.origin.code_icao.length() && outInfo.destination.code_icao.length())
                routeSrc = "hexdb";
        }
    }
    if ((!adsbdbAircraft || outInfo.registration.length() == 0) && icao24.length() > 0)
    {
        triedHexdbAircraft = true;
        ++_aircraftFallbacks;
        if (_hexdb.lookupAircraft(icao24, outInfo) != HttpJsonResult::Failed)
            answered = true;
        else
            hexdbAircraftFailed = true;
    }

    // Nothing but the callsign to go on for the operator: its letter prefix.
    if (outInfo.operator_icao.length() == 0)
    {
        const String prefix = HexDbFetcher::airlinePrefix(callsign);
        if (prefix.length())
        {
            outInfo.operator_icao = prefix;
            Log.printf("AdsbdbFetcher: callsign %s → ICAO airline code %s\n",
                       callsign.c_str(), prefix.c_str());
        }
    }

    // Which source supplied what: a field adsbdb missed and hexdb then filled is
    // "hexdb"; one that neither had is "none".
    const bool haveAircraft = outInfo.aircraft_code.length() > 0;
    const char *aircraftSrc = feedType       ? "feed"
                            : adsbdbAircraft ? "adsbdb"
                            : haveAircraft   ? "hexdb" : "none";

    Log.printf("AdsbdbFetcher: %s  %s→%s  reg=%s type=%s op=%s  [route:%s aircraft:%s]\n",
               callsign.c_str(),
               outInfo.origin.code_iata.length()      ? outInfo.origin.code_iata.c_str()
                                                      : outInfo.origin.code_icao.c_str(),
               outInfo.destination.code_iata.length() ? outInfo.destination.code_iata.c_str()
                                                      : outInfo.destination.code_icao.c_str(),
               outInfo.registration.c_str(),
               outInfo.aircraft_code.c_str(),
               outInfo.operator_icao.c_str(),
               routeSrc, aircraftSrc);

    if (triedHexdbRoute || triedHexdbAircraft)
        Log.printf("AdsbdbFetcher: hexdb asked for %s%s%s — totals since boot: "
                   "route used %u/%u (changed adsbdb's %u, dropped %u), aircraft %u/%u flights\n",
                   triedHexdbRoute    ? "route" : "",
                   (triedHexdbRoute && triedHexdbAircraft) ? " + " : "",
                   triedHexdbAircraft ? "aircraft" : "",
                   (unsigned)_routeFallbacks, (unsigned)_flights,
                   (unsigned)_routeSwitched, (unsigned)_routeDropped,
                   (unsigned)_aircraftFallbacks, (unsigned)_flights);

    // adsbdb having answered is not enough when hexdb, the source for what adsbdb
    // lacked, failed and that field is still empty: the flight would be cached as
    // route-less (or type-less) for the whole failed-lookup TTL on the strength of a
    // transient error.  Report it as not answered so the next cycle asks again.
    const bool haveRoute = outInfo.origin.code_icao.length() > 0 &&
                           outInfo.destination.code_icao.length() > 0;
    if ((hexdbRouteFailed && !haveRoute) ||
        (hexdbAircraftFailed && outInfo.aircraft_code.length() == 0))
    {
        if (answered)
            Log.printf("AdsbdbFetcher: %s — hexdb did not answer, so the result is not final\n",
                       callsign.c_str());
        answered = false;
    }

    return answered;
}
