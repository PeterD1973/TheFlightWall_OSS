#pragma once
/*
Purpose: The single definition of which flights may be described on screen.

The fetcher admits every aircraft it can see so the radar scope can plot all of
them.  This decides which of those the cards and the radar detail column are
allowed to talk about:

  airline   only once a complete route is known — as it always has been, so a
            card never shows a blank route for an airliner whose lookup failed
  military  when show_military is on
  GA        when show_ga is on

Kept in one place because the fetcher (to know when it has found the nearest
displayable flight) and the display (to build its cycle) must agree exactly.
*/

#include "models/FlightInfo.h"
#include "config/RuntimeConfig.h"

inline bool hasCompleteRoute(const FlightInfo &f)
{
    return f.origin.code_icao.length() > 0 && f.destination.code_icao.length() > 0;
}

inline bool isDisplayable(const FlightInfo &f)
{
    switch (f.category)
    {
        case FLIGHT_CATEGORY_MILITARY: return g_config.show_military;
        case FLIGHT_CATEGORY_GA:       return g_config.show_ga;
        case FLIGHT_CATEGORY_AIRLINE:
        default:                       return hasCompleteRoute(f);
    }
}
