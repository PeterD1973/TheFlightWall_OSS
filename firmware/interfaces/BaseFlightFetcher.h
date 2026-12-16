#pragma once

#include <Arduino.h>
#include "models/FlightInfo.h"

// The answer to an airframe lookup.
enum class AirframeResult : uint8_t
{
    Found,        // at least a registration or a type came back
    NotFound,     // the sources answered, and have no such aircraft
    Unavailable,  // no answer (transport error), or this fetcher cannot look airframes up
};

class BaseFlightFetcher
{
public:
    virtual ~BaseFlightFetcher() = default;

    // callsign : ICAO callsign (e.g. "EZY73CA")
    // icao24   : 24-bit Mode-S hex address (e.g. "4CA84B") — may be empty when
    //            unavailable; implementations must tolerate an empty string.
    virtual bool fetchFlightInfo(const String &callsign,
                                 const String &icao24,
                                 FlightInfo   &outInfo) = 0;

    // Look up just the airframe — registration and ICAO type — by transponder address.
    // For general-aviation and military traffic, which has no route to look up and whose
    // position feed (OpenSky) may carry neither field.  Fills registration / typeCode when
    // found; both are left untouched otherwise.  A fetcher with no airframe source keeps
    // this default.
    virtual AirframeResult lookupAirframe(const String &icao24,
                                          String       &registration,
                                          String       &typeCode)
    {
        (void)icao24; (void)registration; (void)typeCode;
        return AirframeResult::Unavailable;
    }
};
