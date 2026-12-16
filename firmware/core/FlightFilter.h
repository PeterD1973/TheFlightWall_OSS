#pragma once
/*
Purpose: The single definition of which flights may be described on screen.

The fetcher admits every aircraft it can see so the radar scope can plot all of
them.  This decides which of those the cards and the radar detail column are
allowed to talk about:

  private   always, whatever the two settings below say — an aircraft whose
            owner is known (OwnerStore) is the point of the owner table.  No
            route is needed: a private jet rarely has one.
  airline   once a complete route is known, so a card never shows a blank route
            for an airliner whose lookup failed.  Once the lookup has finished and
            found no complete route, the flight follows show_ga instead and the
            card says "No route" (see core/RouteText.h)
  military  when show_military is on
  GA        when show_ga is on

Kept in one place because the fetcher (to know when it has found the nearest
displayable flight) and the display (to build its cycle) must agree exactly.
*/

#include <vector>
#include "models/FlightInfo.h"
#include "core/RouteText.h"
#include "config/RuntimeConfig.h"

inline bool hasCompleteRoute(const FlightInfo &f)
{
    return f.origin.code_icao.length() > 0 && f.destination.code_icao.length() > 0;
}

inline bool isDisplayable(const FlightInfo &f)
{
    if (f.owner.length() > 0)
        return true;

    switch (f.category)
    {
        case FLIGHT_CATEGORY_MILITARY: return g_config.show_military;
        case FLIGHT_CATEGORY_GA:       return g_config.show_ga;
        case FLIGHT_CATEGORY_AIRLINE:
        default:                       return airlineRouteDisplayable(
                                           hasCompleteRoute(f), f.route_looked_up, g_config.show_ga);
    }
}

// True when there is nothing on the wall to look at, so the weather screen takes over.
// Card views describe only displayable flights, so a list the filter empties counts as
// nothing.  The radar plots every aircraft in the list, filtered or not, so it is
// showing something unless the list itself is empty.
// Kept beside isDisplayable() because the display (what to draw) and main (whether to
// fetch weather at all) must agree.
inline bool noFlightsVisible(const std::vector<FlightInfo> &flights)
{
    if (g_config.display_view == DISPLAY_VIEW_RADAR)
        return flights.empty();
    for (const FlightInfo &f : flights)
        if (isDisplayable(f))
            return false;
    return true;
}
