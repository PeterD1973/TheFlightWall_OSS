#pragma once

#include <stdint.h>

// What kind of traffic an aircraft is.  Decided once per fetch cycle from the
// transponder address and callsign by AircraftClassifier, and used to colour
// the radar scope and to filter what the cards and the radar detail column
// describe.
enum FlightCategory : uint8_t
{
    FLIGHT_CATEGORY_AIRLINE  = 0,  // scheduled / commercial: an airline-style callsign
    FLIGHT_CATEGORY_MILITARY = 1,  // a military address block or callsign prefix
    FLIGHT_CATEGORY_GA       = 2,  // everything else: general aviation, private, unidentified
};
