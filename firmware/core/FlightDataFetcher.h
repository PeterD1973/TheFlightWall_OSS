#pragma once

#include <Arduino.h>
#include <vector>
#include <map>
#include "interfaces/BaseStateVectorFetcher.h"
#include "interfaces/BaseFlightFetcher.h"
#include "interfaces/BaseLogoStore.h"
#include "adapters/AirportNameStore.h"
#include "adapters/OwnerStore.h"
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
    // logoStore, airportNames and owners may be nullptr — the corresponding lookup
    // is simply skipped and the affected fields are left empty.
    FlightDataFetcher(BaseStateVectorFetcher *stateFetcher,
                      BaseFlightFetcher      *flightFetcher,
                      HttpJson               &http,
                      BaseLogoStore          *logoStore    = nullptr,
                      AirportNameStore       *airportNames = nullptr,
                      OwnerStore             *owners       = nullptr);

    size_t fetchFlights(std::vector<StateVector> &outStates,
                        std::vector<FlightInfo>  &outFlights);

private:
    BaseStateVectorFetcher *_stateFetcher;
    BaseFlightFetcher      *_flightFetcher;
    HttpJson               &_http;
    BaseLogoStore          *_logoStore;
    AirportNameStore       *_airportNames;
    OwnerStore             *_owners;

    // Fills f.owner from the owner table, by transponder address.  Local file
    // reads only — no network — and applies to every category: a private jet may
    // fly under an airline-style operator callsign as easily as an N-number.
    void applyOwner(FlightInfo &f);

    // Keyed by trimmed callsign; stores enriched static data between fetch cycles
    std::map<String, CachedFlightEntry> _flightCache;
};
