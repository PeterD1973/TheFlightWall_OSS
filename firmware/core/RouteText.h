#pragma once
/*
Purpose: The text for a route line, and whether an airline flight with an incomplete
route may be shown at all.  No Arduino dependency, so both can be unit-tested on a
host compiler.

Route text:
  both airports   "LHR-JFK"
  origin only     "LHR-?"
  destination     "?-JFK"
  neither         ""            (the caller then says "No route", "Military" or "Private")

Visibility: an airline flight is described once a route is known.  Where the lookup
has finished and found no complete route, it is treated like GA traffic and follows
the "show GA" setting, so a flight with no route data (an offshore helicopter on an
airline-style callsign, say, or an airliner missing from the route database) can still
appear.  A flight whose lookup has not finished — it failed in transit, or was never
attempted — stays hidden, so the card does not flash "No route" for an airliner whose
route is only a retry away.
*/

#include <string>

inline std::string formatRoute(const std::string &origin, const std::string &destination)
{
    if (origin.empty() && destination.empty())
        return std::string();
    // A missing end reads "?", with the same dash as a complete route.
    return (origin.empty() ? "?" : origin) + "-" + (destination.empty() ? "?" : destination);
}

inline bool airlineRouteDisplayable(bool completeRoute, bool routeLookedUp, bool showGa)
{
    return completeRoute || (routeLookedUp && showGa);
}
