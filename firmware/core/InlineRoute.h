#pragma once
/*
Purpose: Decide whether to believe a route that arrived inside the position feed
(Flightradar24), and turn its IATA airport codes into ICAO.

An inline route saves the adsbdb / hexdb round trips, but it is a claim, not a fact: it comes
from the flight's schedule, so a flight diverted, swapped or flying a different leg than the
timetable says carries the wrong one.  The aircraft's position is the check, the same one
adsbdb and hexdb routes get (core/RoutePlausibility.h) — and as for a lookup that has a single
source, the route is believed unless it fails the distance test:

  NoRoute   the feed gave no origin or no destination, so there is nothing to judge and the
            normal lookups run.
  Accepted  the route fits the aircraft, or cannot be judged.  An airport the tables do not
            know leaves the route unjudged, and unjudged routes are never rejected (a missing
            airport must degrade to "trust the feed", as it does for the lookups).  The codes
            that could be resolved are returned; the rest stay empty and the display uses the
            IATA code it has.
  Rejected  the aircraft is far from the line between the two airports, or the two are the
            same: the route is dropped and the normal lookups run, which may well find the
            right one.

The IATA -> ICAO step is the reverse lookup in /iata.bin (IataCodeStore::getIcaoCode).

No Arduino dependency, so it can be unit-tested on a host compiler.
*/

#include <functional>
#include <string>
#include "core/RoutePlausibility.h"

namespace InlineRoute
{
    enum class Verdict { NoRoute, Accepted, Rejected };

    struct Decision
    {
        Verdict     verdict = Verdict::NoRoute;
        std::string originIcao;        // empty when the airport is not in the table
        std::string destinationIcao;
        std::string note;              // for the log: why it was rejected or left unchecked
    };

    // IATA code -> ICAO code; false when unknown.
    using IataToIcao = std::function<bool(const std::string &iata, std::string &icao)>;

    inline Decision judge(const std::string &originIata, const std::string &destinationIata,
                          const RoutePlausibility::GeoPoint &aircraft, double headingDeg,
                          const IataToIcao &toIcao,
                          const RoutePlausibility::AirportLookup &position)
    {
        Decision d;
        if (originIata.empty() || destinationIata.empty())
            return d;                                   // NoRoute

        if (originIata == destinationIata)
        {
            d.verdict = Verdict::Rejected;
            d.note = "origin and destination are the same airport";
            return d;
        }

        if (toIcao)
        {
            toIcao(originIata, d.originIcao);
            toIcao(destinationIata, d.destinationIcao);
        }

        d.verdict = Verdict::Accepted;
        if (d.originIcao.empty() || d.destinationIcao.empty())
        {
            d.note = std::string("no ICAO code for ") +
                     (d.originIcao.empty() ? originIata : destinationIata) +
                     ", route not checked";
            return d;
        }

        const RoutePlausibility::LegMetrics m = RoutePlausibility::measure(
            {d.originIcao, d.destinationIcao}, aircraft, headingDeg, position);
        if (!m.known)
        {
            d.note = "airport or aircraft position unknown, route not checked";
            return d;
        }
        if (!m.distanceFits())
        {
            d.verdict = Verdict::Rejected;
            d.note = "aircraft is " + std::to_string((int)(m.extraKm + 0.5)) +
                     " km off the " + std::to_string((int)(m.directKm + 0.5)) + " km route";
        }
        return d;
    }
}
