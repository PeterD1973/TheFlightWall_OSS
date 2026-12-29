/*
Purpose: Flight enrichment via hexdb.io (free, no API key).
Flow per uncached callsign:
  1. Aircraft lookup by ICAO24 hex  → registration, type, operator
  2. Route lookup by callsign       → origin/destination ICAO pair
  3. IATA resolution for each airport (cached — zero extra calls after first cycle)
Returns true when hexdb gave a definitive answer to at least one lookup, so
FlightDataFetcher knows to cache the result (with the appropriate success or
fail-TTL).
*/
#include "adapters/HexDbFetcher.h"
#include "utils/EnrichmentFilters.h"
#include "utils/JsonFields.h"
#include "utils/RouteUtils.h"
#include "utils/TlsHealth.h"
#include "utils/TelnetLogger.h"

static constexpr const char *kBase = "https://hexdb.io/api/v1";
static constexpr uint32_t kRetryWaitMs = 1500;   // see getWithRetry()

// ---------------------------------------------------------------------------
// The second handshake of a flight's pair (adsbdb's came first) is the one that fails for memory:
// free 64 KB but the largest block ~1 KB short of the two 16.8 KB buffers a session needs.  That
// block size swings by 10+ KB within seconds, so wait (up to kRetryWaitMs) for room and try once
// more.  Only after a memory failure, only once, and only if room has actually appeared: a retry
// into the same heap would just fail again.
HttpJsonResult HexDbFetcher::getWithRetry(const String &url, JsonDocument &doc,
                                          const JsonDocument *filter, const char *what)
{
    HttpJsonResult r = _http.getJson(url, doc, filter, &_breaker);
    if (r == HttpJsonResult::Failed && _http.lastFailureWasTlsAlloc() && !_breaker.isOpen())
    {
        _http.close();
        if (TlsHealth::waitForSessions(2, kRetryWaitMs))
        {
            Log.printf("HexDbFetcher: room for a TLS session again, retrying %s\n", what);
            r = _http.getJson(url, doc, filter, &_breaker);
            Log.printf("HexDbFetcher: %s retry %s\n", what,
                       r == HttpJsonResult::Failed ? "failed" : "succeeded");
        }
        else
            Log.printf("HexDbFetcher: still no room for a TLS session after %u ms, "
                       "not retrying %s\n", (unsigned)kRetryWaitMs, what);
    }
    return r;
}

// ---------------------------------------------------------------------------
void HexDbFetcher::storeIata(const String &icao, const String &iata)
{
    if (_iataCache.size() >= kMaxIataCache && _iataCache.find(icao) == _iataCache.end())
    {
        Log.printf("HexDbFetcher: IATA cache full (%u entries) — clearing\n",
                   (unsigned)_iataCache.size());
        _iataCache.clear();
    }
    _iataCache[icao] = iata;
}

// ---------------------------------------------------------------------------
bool HexDbFetcher::resolveIata(const String &icao, String &outIata)
{
    if (icao.length() == 0)
        return false;

    // Cache hit — return immediately (even for known-empty entries)
    auto it = _iataCache.find(icao);
    if (it != _iataCache.end())
    {
        outIata = it->second;
        return outIata.length() > 0;
    }

    // Cache miss — query hexdb
    // Response: { "iata": "LHR", "icao": "EGLL", "airport": "Heathrow", ... }
    JsonDocument filter;
    EnrichmentFilters::hexdbAirport(filter);
    JsonDocument doc;
    const HttpJsonResult r = getWithRetry(String(kBase) + "/airport/icao/" + icao, doc, &filter,
                                          ("the airport " + icao).c_str());

    // Only a definitive 404 is cached as a known miss; transient failures
    // (timeouts, 5xx, circuit open) are retried on a later cycle.
    if (r == HttpJsonResult::NotFound)
        storeIata(icao, "");
    if (r != HttpJsonResult::Ok)
        return false;

    String iata;
    if (const char *s = JsonFields::text(doc["iata"]))
        iata = s;

    storeIata(icao, iata);       // cache hit OR known-empty
    Log.printf("HexDbFetcher: airport %s → IATA %s\n",
               icao.c_str(), iata.length() ? iata.c_str() : "(none)");

    outIata = iata;
    return iata.length() > 0;
}

// ---------------------------------------------------------------------------
String HexDbFetcher::airlinePrefix(const String &callsign)
{
    String prefix;
    for (int i = 0; i < (int)callsign.length() && i < 4; ++i)
    {
        if (isdigit((unsigned char)callsign[i])) break;
        prefix += callsign[i];
    }
    return prefix.length() >= 2 ? prefix : String();
}

// ---------------------------------------------------------------------------
// Returns: Registration, ICAOTypeCode, Type, RegisteredOwners, OperatorFlagCode
HttpJsonResult HexDbFetcher::lookupAircraft(const String &icao24, FlightInfo &out)
{
    String hex = icao24;
    hex.trim();
    hex.toUpperCase();
    if (hex.length() == 0)
        return HttpJsonResult::Failed;

    JsonDocument filter;
    EnrichmentFilters::hexdbAircraft(filter);
    JsonDocument doc;
    const HttpJsonResult r = getWithRetry(String(kBase) + "/aircraft/" + hex, doc, &filter,
                                          ("the aircraft " + hex).c_str());
    if (r != HttpJsonResult::Ok)
        return r;

    JsonFields::fillIfEmpty(out.registration,  doc["Registration"]);
    JsonFields::fillIfEmpty(out.aircraft_code, doc["ICAOTypeCode"]);
    JsonFields::fillIfEmpty(out.operator_icao, doc["OperatorFlagCode"]);

    // RegisteredOwners is a fallback display name — FlightDataFetcher overwrites it
    // with the curated airline name when operator_icao is in AirlineNameStore.
    JsonFields::fillIfEmpty(out.airline_display_name_full, doc["RegisteredOwners"]);
    return r;
}

// ---------------------------------------------------------------------------
// Response: { "flight": "EZY73CA", "route": "EGKK-EHAM", "updatetime": ... }
HttpJsonResult HexDbFetcher::lookupRouteString(const String &callsign, String &route)
{
    route = "";
    if (callsign.length() == 0)
        return HttpJsonResult::Failed;

    JsonDocument filter;
    EnrichmentFilters::hexdbRoute(filter);
    JsonDocument doc;
    const String url = String(kBase) + "/route/icao/" + callsign;
    const HttpJsonResult r = getWithRetry(url, doc, &filter, ("the route for " + callsign).c_str());

    if (r == HttpJsonResult::Ok)
        route = (const char *)(doc["route"] | "");
    return r;
}

// ---------------------------------------------------------------------------
void HexDbFetcher::resolveRouteIata(FlightInfo &out)
{
    resolveIata(out.origin.code_icao,      out.origin.code_iata);
    resolveIata(out.destination.code_icao, out.destination.code_iata);
}

// ---------------------------------------------------------------------------
HttpJsonResult HexDbFetcher::lookupRoute(const String &callsign, FlightInfo &out)
{
    String route;
    const HttpJsonResult r = lookupRouteString(callsign, route);
    if (r != HttpJsonResult::Ok)
        return r;

    // hexdb answers with a whole rotation ("KLAX-KDFW-KLAX"), not one leg.  Splitting
    // at the first '-' left "KDFW-KLAX" as the destination; parseFirstLeg takes the
    // first leg and rejects anything that does not fit.
    char originBuf[8], destBuf[8];
    if (!parseFirstLeg(route.c_str(), originBuf, sizeof(originBuf),
                       destBuf, sizeof(destBuf)))
        return r;

    if (out.origin.code_icao.length() || out.destination.code_icao.length())
        return r;                // another source already supplied the route

    out.origin.code_icao      = originBuf;
    out.destination.code_icao = destBuf;

    // Resolve IATA codes (cached after first lookup)
    resolveIata(out.origin.code_icao,      out.origin.code_iata);
    resolveIata(out.destination.code_icao, out.destination.code_iata);
    return r;
}

// ---------------------------------------------------------------------------
bool HexDbFetcher::fetchFlightInfo(const String &callsign,
                                   const String &icao24,
                                   FlightInfo   &outInfo)
{
    outInfo.ident = callsign;
    bool answered = false;       // any lookup got a definitive reply (200 or 404)

    // ── 1. Aircraft static data via ICAO24 hex address ───────────────────────
    // Skipped when the position feed already supplied the registration and type.
    if (icao24.length() > 0 &&
        !(outInfo.aircraft_code.length() > 0 && outInfo.registration.length() > 0) &&
        lookupAircraft(icao24, outInfo) != HttpJsonResult::Failed)
        answered = true;

    // -- 1b. Extract the ICAO airline code from the callsign prefix (letters before
    // the first digit: "MAY1234" → "MAY"). This handles situations where HexDB doesn't
    // find the aircraft from its ICAO24 hex address but the callsign prefix is still valid.
    if (outInfo.operator_icao.length() == 0)
    {
        const String prefix = airlinePrefix(callsign);
        if (prefix.length())
        {
            outInfo.operator_icao = prefix;
            Log.printf("HexDbFetcher: callsign %s → ICAO airline code %s\n",
                       callsign.c_str(), prefix.c_str());
        }
    }

    // ── 2–4. Route (origin → destination) via callsign, then airport IATA codes ──
    if (callsign.length() > 0 &&
        lookupRoute(callsign, outInfo) != HttpJsonResult::Failed)
        answered = true;

    Log.printf("HexDbFetcher: %s  %s(%s)→%s(%s)  reg=%s type=%s op=%s\n",
               callsign.c_str(),
               outInfo.origin.code_iata.length()      ? outInfo.origin.code_iata.c_str()
                                                      : outInfo.origin.code_icao.c_str(),
               outInfo.origin.code_icao.c_str(),
               outInfo.destination.code_iata.length() ? outInfo.destination.code_iata.c_str()
                                                      : outInfo.destination.code_icao.c_str(),
               outInfo.destination.code_icao.c_str(),
               outInfo.registration.c_str(),
               outInfo.aircraft_code.c_str(),
               outInfo.operator_icao.c_str());

    return answered;
}
