#pragma once

#include <Arduino.h>
#include <vector>
#include <map>
#include "interfaces/BaseStateVectorFetcher.h"
#include "interfaces/BaseFlightFetcher.h"
#include "interfaces/BaseLogoStore.h"
#include "adapters/AirportNameStore.h"
#include "adapters/OwnerStore.h"
#include "adapters/AirlineNameStore.h"
#include "adapters/AircraftTypeStore.h"
#include "adapters/IataCodeStore.h"
#include "core/AirframeCache.h"
#include "models/StateVector.h"
#include "models/FlightInfo.h"
#include "utils/HttpJson.h"

struct CachedFlightEntry
{
    FlightInfo       info;
    unsigned long    expiryMs = 0;
    unsigned long    lastSeenMs = 0;   // last cycle this flight was in range (see core/CacheCap.h)
};

class FlightDataFetcher
{
public:
    // `http` is the client the enrichment fetchers share; it is closed at the end
    // of each pass so its TLS buffers are not held between cycles.
    // logoStore, airportNames, owners, airlineNames and aircraftTypes may be nullptr — the
    // corresponding lookup is simply skipped and the affected fields are left empty (or,
    // for the airline name, as the route lookup supplied it).
    FlightDataFetcher(BaseStateVectorFetcher *stateFetcher,
                      BaseFlightFetcher      *flightFetcher,
                      HttpJson               &http,
                      BaseLogoStore          *logoStore    = nullptr,
                      AirportNameStore       *airportNames = nullptr,
                      OwnerStore             *owners       = nullptr,
                      AirlineNameStore       *airlineNames = nullptr,
                      AircraftTypeStore      *aircraftTypes = nullptr);

    // The airport-code table, for turning the IATA codes of a route that arrived inside the
    // position feed (Flightradar24) into the ICAO codes the airport tables are keyed by.
    // Without it, or when it has no IATA index, an inline route is still used but is shown
    // by its IATA codes alone and is not checked against the aircraft's position.
    void setIataCodes(IataCodeStore *iata) { _iataCodes = iata; }

    size_t fetchFlights(std::vector<StateVector> &outStates,
                        std::vector<FlightInfo>  &outFlights);

    // Did the position source answer on the last fetchFlights()?  fetchFlights() returns 0
    // both for "no aircraft in range" and for "the source failed", so a caller that needs
    // to know the network and a source really worked (proving a new firmware image, see
    // core/FirmwareUpdater.h) cannot tell from the count alone.
    bool lastFetchSucceeded() const { return _lastFetchOk; }

private:
    bool _lastFetchOk = false;
    BaseStateVectorFetcher *_stateFetcher;
    BaseFlightFetcher      *_flightFetcher;
    HttpJson               &_http;
    BaseLogoStore          *_logoStore;
    AirportNameStore       *_airportNames;
    OwnerStore             *_owners;
    AirlineNameStore       *_airlineNames;
    AircraftTypeStore      *_aircraftTypes;
    IataCodeStore          *_iataCodes = nullptr;

    // Fills f.owner from the owner table, by transponder address.  Local file
    // reads only — no network — and applies to every category: a private jet may
    // fly under an airline-style operator callsign as easily as an N-number.
    void applyOwner(FlightInfo &f);

    // Takes the route the position feed carried, when it has one and it fits where the
    // aircraft is (core/InlineRoute.h), filling the airports, operator and flight number.
    // True when it did, which means the route lookups can be skipped; false leaves `info`
    // untouched for the normal lookups to fill.
    bool applyInlineRoute(const StateVector &s, FlightInfo &info);

    // Fills f.aircraft_display_name_short / _full from the aircraft-type table, by
    // f.aircraft_code.  Used for every category: the table covers airliners, general
    // aviation, helicopters and military types.  A type with no entry is left to show its
    // ICAO code.
    void applyAircraftNames(FlightInfo &f);

    // Registration and type for a GA or military aircraft the position feed gave a gap for
    // (OpenSky gives neither).  Answered from the cache when it can be; otherwise asks the
    // enrichment fetcher while `budget` lasts and `mayFetch` allows, and remembers the
    // answer either way.  Fills only what is still empty, and returns true if it set
    // something.  The cache is by transponder address, so it outlives the per-cycle rebuild
    // of these flights.
    bool applyAirframe(FlightInfo &f, unsigned long nowMs, int &budget, bool mayFetch);
    Airframe::Cache _airframes;

    // Type code -> names, remembered between cycles, misses included.  GA and military
    // flights are rebuilt every cycle rather than cached, so without this each one would
    // cost a binary search of the table in flash — several seeks — every few seconds.  There
    // are only a handful of distinct types in view at once, so a small bound is plenty; it
    // is cleared wholesale when full, as the IATA cache is.
    struct TypeNames { String shortName; String fullName; };
    static constexpr size_t kMaxTypeNames = 48;
    std::map<String, TypeNames> _typeNames;

    // Keyed by trimmed callsign; stores enriched static data between fetch cycles
    std::map<String, CachedFlightEntry> _flightCache;

    // The cache is bounded: see core/CacheCap.h for why a busy feed must not be allowed to fill the heap with it.
    static constexpr size_t kMaxFlightCache = 16;

public:
    size_t cacheSize() const { return _flightCache.size(); }
};
