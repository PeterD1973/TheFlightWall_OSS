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
#include "models/StateVector.h"
#include "models/FlightInfo.h"
#include "utils/HttpJson.h"

struct CachedFlightEntry
{
    FlightInfo       info;
    unsigned long    expiryMs = 0;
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

    size_t fetchFlights(std::vector<StateVector> &outStates,
                        std::vector<FlightInfo>  &outFlights);

private:
    BaseStateVectorFetcher *_stateFetcher;
    BaseFlightFetcher      *_flightFetcher;
    HttpJson               &_http;
    BaseLogoStore          *_logoStore;
    AirportNameStore       *_airportNames;
    OwnerStore             *_owners;
    AirlineNameStore       *_airlineNames;
    AircraftTypeStore      *_aircraftTypes;

    // Fills f.owner from the owner table, by transponder address.  Local file
    // reads only — no network — and applies to every category: a private jet may
    // fly under an airline-style operator callsign as easily as an N-number.
    void applyOwner(FlightInfo &f);

    // Fills f.aircraft_display_name_short / _full from the aircraft-type table, by
    // f.aircraft_code.  Used for every category: the table covers airliners, general
    // aviation, helicopters and military types.  A type with no entry is left to show its
    // ICAO code.
    void applyAircraftNames(FlightInfo &f);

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
};
