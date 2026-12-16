#pragma once
/*
Purpose: Decide which route to believe for a flight, using where the aircraft is.

adsbdb and hexdb both key a route by callsign alone, so a callsign flown on a different
sector last week shows last week's route today.  Measured on 262 live flights over the UK
and Europe, the two sources agreed on 59%, and where they disagreed adsbdb's route did not
fit the aircraft's position about ten times as often as hexdb's.  The aircraft says which
one is right: a route is believable when the aircraft is near the line between its two
airports and is not flying away from the destination.

No Arduino dependency, so it can be unit-tested on a host compiler.

How a route is judged ("extra" is how much longer origin -> aircraft -> destination is than
origin -> destination):
  distance   extra <= max(20% of the direct distance, 60 km).  Generous on purpose: real
             flights are routed round weather, airspace and the Bay of Biscay; of 155 routes
             both sources agreed on, only one failed it, and that one was wrong in both.
  heading    the aircraft is not flying more than 110 degrees away from the destination.
             Stricter and noisier (a departure or a hold points anywhere), so it is used
             only to choose between two routes that both pass the distance test, and only
             while the aircraft is clear of both airports: within kHeadingFreeZoneKm of
             either end it is in the circuit, a departure turn or a hold, and can be
             heading anywhere (BAW32J, Heathrow -> Munich, climbing west 6 km out, was
             rejected as "flying away from Munich").  The heading still ranks routes there.
  unknown    an airport with no position leaves the route unjudged, and unjudged routes are
             never rejected, so a missing airport degrades to the old behaviour.

Choosing (chooseRoute):
  1. A route both sources give is used, unless it is wildly off the aircraft's track.
  2. Where they differ, a route that passes both tests wins.  If both sources' routes do,
     hexdb's is used: where one source was demonstrably wrong in the sample it was adsbdb
     29 times and hexdb 3.
  3. With only one source, its route is used unless it fails the distance test.
  4. With no route that fits, there is no route, and the flight is shown as "No route"
     rather than with a wrong one.
hexdb answers with a whole rotation ("EGKK-EHAM-EGKK"); each leg is a candidate, so the
leg the aircraft is actually flying is the one chosen.
*/

#include <cctype>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace RoutePlausibility
{
    struct GeoPoint { double lat = NAN; double lon = NAN; };

    struct RouteLeg
    {
        std::string origin;        // ICAO
        std::string destination;
        bool operator==(const RouteLeg &o) const { return origin == o.origin && destination == o.destination; }
    };

    // Position of an airport by ICAO code; false when it is not known.
    using AirportLookup = std::function<bool(const std::string &icao, GeoPoint &out)>;

    constexpr double kExtraFraction   = 0.20;    // allowed extra, as a share of the direct distance
    constexpr double kExtraFloorKm    = 60.0;    // ...but never less than this
    constexpr double kHeadingLimitDeg = 110.0;
    constexpr double kHeadingFreeZoneKm = 50.0;   // no heading rejection this close to either airport
    constexpr double kPi              = 3.14159265358979323846;

    inline double toRad(double d) { return d * kPi / 180.0; }

    inline double distanceKm(const GeoPoint &a, const GeoPoint &b)
    {
        const double p1 = toRad(a.lat), p2 = toRad(b.lat);
        const double dp = p2 - p1, dl = toRad(b.lon - a.lon);
        const double h = std::sin(dp / 2) * std::sin(dp / 2) +
                         std::cos(p1) * std::cos(p2) * std::sin(dl / 2) * std::sin(dl / 2);
        return 6371.0 * 2.0 * std::asin(std::fmin(1.0, std::sqrt(h)));
    }

    // Initial bearing from a to b, degrees 0..360.
    inline double bearingDeg(const GeoPoint &a, const GeoPoint &b)
    {
        const double p1 = toRad(a.lat), p2 = toRad(b.lat), dl = toRad(b.lon - a.lon);
        const double y = std::sin(dl) * std::cos(p2);
        const double x = std::cos(p1) * std::sin(p2) - std::sin(p1) * std::cos(p2) * std::cos(dl);
        return std::fmod(std::atan2(y, x) * 180.0 / kPi + 360.0, 360.0);
    }

    // Smallest angle between two headings, 0..180.
    inline double angleDiffDeg(double a, double b)
    {
        const double d = std::fabs(std::fmod(a - b, 360.0));
        return d > 180.0 ? 360.0 - d : d;
    }

    struct LegMetrics
    {
        bool   known = false;          // both airports and the aircraft's position were available
        double directKm = 0;
        double extraKm = 0;
        double headingErrorDeg = 0;    // 0 when the heading is unknown
        bool   nearAirport = false;    // within kHeadingFreeZoneKm of the origin or destination

        bool distanceFits() const
        {
            return !known || extraKm <= std::fmax(kExtraFraction * directKm, kExtraFloorKm);
        }
        bool strictFits() const
        {
            return distanceFits() && (!known || nearAirport || headingErrorDeg <= kHeadingLimitDeg);
        }
        // Lower is a better fit; only used to rank legs that already pass.
        double score() const
        {
            return extraKm / std::fmax(directKm, 150.0) * 100.0 + headingErrorDeg / 3.0;
        }
    };

    inline LegMetrics measure(const RouteLeg &leg, const GeoPoint &aircraft, double headingDeg,
                              const AirportLookup &lookup)
    {
        LegMetrics m;
        GeoPoint o, d;
        if (!std::isfinite(aircraft.lat) || !std::isfinite(aircraft.lon) || !lookup ||
            !lookup(leg.origin, o) || !lookup(leg.destination, d))
            return m;
        m.known    = true;
        m.directKm = distanceKm(o, d);
        const double toOrigin = distanceKm(o, aircraft), toDest = distanceKm(aircraft, d);
        m.extraKm  = toOrigin + toDest - m.directKm;
        m.nearAirport = std::fmin(toOrigin, toDest) < kHeadingFreeZoneKm;
        m.headingErrorDeg = std::isfinite(headingDeg)
                          ? angleDiffDeg(bearingDeg(aircraft, d), headingDeg) : 0.0;
        return m;
    }

    inline bool validIcao(const std::string &s)
    {
        if (s.size() != 4) return false;
        for (char c : s)
            if (!std::isalpha((unsigned char)c)) return false;
        return true;
    }

    // Every leg of a hexdb route string ("EGKK-EHAM-EGKK").  Junk such as "Varies" and
    // legs that start and end at the same airport are dropped.
    inline std::vector<RouteLeg> parseLegs(const std::string &route)
    {
        std::vector<std::string> codes;
        size_t start = 0;
        while (true)
        {
            const size_t dash = route.find('-', start);
            const std::string part =
                route.substr(start, dash == std::string::npos ? std::string::npos : dash - start);
            const size_t a = part.find_first_not_of(" \t\r\n");
            const size_t b = part.find_last_not_of(" \t\r\n");
            codes.push_back(a == std::string::npos ? std::string() : part.substr(a, b - a + 1));
            if (dash == std::string::npos) break;
            start = dash + 1;
        }
        std::vector<RouteLeg> legs;
        for (size_t i = 0; i + 1 < codes.size(); ++i)
        {
            std::string o = codes[i], d = codes[i + 1];
            if (!validIcao(o) || !validIcao(d)) continue;
            for (char &c : o) c = (char)std::toupper((unsigned char)c);
            for (char &c : d) c = (char)std::toupper((unsigned char)c);
            if (o == d) continue;
            legs.push_back({o, d});
        }
        return legs;
    }

    enum class Source { None, Agreed, Adsbdb, Hexdb };

    struct Choice
    {
        Source      source = Source::None;
        RouteLeg    leg;
        std::string note;          // for the log: why a route was dropped or preferred
    };

    inline const char *sourceName(Source s)
    {
        switch (s)
        {
            case Source::Agreed: return "agreed";
            case Source::Adsbdb: return "adsbdb";
            case Source::Hexdb:  return "hexdb";
            default:             return "none";
        }
    }

    // adsbdb is null when it had no route; hexdbLegs is empty when hexdb had none.
    inline Choice chooseRoute(const RouteLeg *adsbdb, const std::vector<RouteLeg> &hexdbLegs,
                              const GeoPoint &aircraft, double headingDeg,
                              const AirportLookup &lookup)
    {
        Choice out;
        const bool competing = adsbdb != nullptr && !hexdbLegs.empty();

        // 1. Both sources give the same leg.
        if (adsbdb)
            for (const RouteLeg &l : hexdbLegs)
                if (l == *adsbdb)
                {
                    if (!measure(l, aircraft, headingDeg, lookup).distanceFits())
                    {
                        out.note = "both sources agree but the route is far off the aircraft's track";
                        return out;
                    }
                    out.source = Source::Agreed;
                    out.leg = l;
                    return out;
                }

        // A leg is acceptable when it passes the test that applies: the strict one where two
        // routes compete, the distance-only one where there is nothing to compare it with.
        auto acceptable = [&](const LegMetrics &m) { return competing ? m.strictFits() : m.distanceFits(); };

        // 2. The best-fitting hexdb leg, if any.  Legs that cannot be judged are kept apart, so
        // that a leg we can actually judge always beats one we cannot.
        const RouteLeg *bestHex = nullptr;
        const RouteLeg *unjudgedHex = nullptr;
        double bestScore = 0;
        for (const RouteLeg &l : hexdbLegs)
        {
            const LegMetrics m = measure(l, aircraft, headingDeg, lookup);
            if (!m.known) { if (!unjudgedHex) unjudgedHex = &l; continue; }
            if (!acceptable(m)) continue;
            if (!bestHex || m.score() < bestScore) { bestHex = &l; bestScore = m.score(); }
        }
        if (bestHex)
        {
            out.source = Source::Hexdb;
            out.leg = *bestHex;
            if (adsbdb) out.note = "adsbdb's route differs; hexdb's fits the aircraft";
            return out;
        }

        // 3. adsbdb's route, if it can be believed.
        if (adsbdb)
        {
            const LegMetrics m = measure(*adsbdb, aircraft, headingDeg, lookup);
            if (!m.known || acceptable(m))
            {
                // A route we can judge and that fits, or one we cannot judge at all: as before.
                out.source = Source::Adsbdb;
                out.leg = *adsbdb;
                return out;
            }
            // adsbdb's route is judged and fails.  An unjudged hexdb leg is then the only candidate.
            if (unjudgedHex)
            {
                out.source = Source::Hexdb;
                out.leg = *unjudgedHex;
                out.note = "adsbdb's route does not fit the aircraft; hexdb's could not be checked";
                return out;
            }
            out.note = "adsbdb's route does not fit the aircraft and hexdb has nothing that does";
            return out;
        }

        // 4. hexdb alone, unjudged (no position, or airports not in the table): the first leg.
        if (unjudgedHex)
        {
            out.source = Source::Hexdb;
            out.leg = *unjudgedHex;
            return out;
        }
        if (!hexdbLegs.empty())
            out.note = "hexdb's route does not fit the aircraft";
        return out;
    }
}
