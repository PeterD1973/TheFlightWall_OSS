#pragma once

#include <Arduino.h>
#include <vector>
#include <map>
#include "interfaces/BaseStateVectorFetcher.h"
#include "interfaces/BaseFlightFetcher.h"
#include "interfaces/BaseLogoStore.h"
#include "adapters/AirportNameStore.h"
#include "models/StateVector.h"
#include "models/FlightInfo.h"

struct CachedFlightEntry
{
    FlightInfo       info;
    unsigned long    expiryMs = 0;
};

class FlightDataFetcher
{
public:
    // logoStore and airportNames may be nullptr — the corresponding lookup is
    // simply skipped and the affected fields are left empty.
    FlightDataFetcher(BaseStateVectorFetcher *stateFetcher,
                      BaseFlightFetcher      *flightFetcher,
                      BaseLogoStore          *logoStore    = nullptr,
                      AirportNameStore       *airportNames = nullptr);

    size_t fetchFlights(std::vector<StateVector> &outStates,
                        std::vector<FlightInfo>  &outFlights);

private:
    BaseStateVectorFetcher *_stateFetcher;
    BaseFlightFetcher      *_flightFetcher;
    BaseLogoStore          *_logoStore;
    AirportNameStore       *_airportNames;

    // Keyed by trimmed callsign; stores enriched static data between fetch cycles
    std::map<String, CachedFlightEntry> _flightCache;
};
