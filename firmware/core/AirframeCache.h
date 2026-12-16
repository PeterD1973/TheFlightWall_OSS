#pragma once
/*
Purpose: Remember what an airframe lookup (registration and ICAO type for a transponder
address) answered, so a general-aviation or military aircraft costs one lookup rather
than one per cycle.  No Arduino dependency, so it can be unit-tested on a host compiler.

Why it exists: GA and military traffic is admitted from the position feed alone, with no
enrichment lookup.  adsb.lol and tar1090 carry the registration and type in the feed, but
OpenSky carries neither, so those aircraft arrived with nothing to show.  FlightDataFetcher
asks adsbdb (then hexdb.io) for the airframe, only when the feed left a gap, and keeps the
answer here.

How long an answer is kept depends on what it was:
  Found      12 h   an airframe's registration and type do not change
  NotFound    1 h   the sources answered "no such aircraft"; databases do get filled in
  Failed     60 s   a transport error: a short pause, then try again

The cache is bounded.  When full it drops what has expired, and if that is not enough it
starts again, as the other small caches in this firmware do.  Times are millis() values and
compare wrap-safely as 32-bit values, as millis() does on the ESP32.
*/

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

namespace Airframe
{
    // How many airframe lookups one fetch cycle may make.  The aircraft are taken nearest
    // first, so the budget goes to the ones most likely to be on the display; the rest are
    // asked about on a later cycle.  Each lookup is up to two requests (adsbdb, then hexdb.io).
    static constexpr int kLookupsPerCycle = 3;

    enum class Kind { Found, NotFound, Failed };

    struct Entry
    {
        Kind          kind = Kind::Failed;
        std::string   registration;     // empty unless Found
        std::string   type;             // ICAO type code; empty unless Found
        uint32_t      expiryMs = 0;
    };

    inline unsigned long ttlMs(Kind k)
    {
        switch (k)
        {
            case Kind::Found:    return 12UL * 60UL * 60UL * 1000UL;
            case Kind::NotFound: return        60UL * 60UL * 1000UL;
            case Kind::Failed:
            default:             return             60UL * 1000UL;
        }
    }

    class Cache
    {
    public:
        static constexpr size_t kMaxEntries = 64;

        // The current entry for `icao24`, or nullptr when there is none or it has expired.
        const Entry *find(const std::string &icao24, unsigned long nowMs) const
        {
            auto it = _entries.find(icao24);
            if (it == _entries.end() || expired(it->second, nowMs))
                return nullptr;
            return &it->second;
        }

        void put(const std::string &icao24, Kind kind, const std::string &registration,
                 const std::string &type, unsigned long nowMs)
        {
            if (_entries.find(icao24) == _entries.end() && _entries.size() >= kMaxEntries)
            {
                for (auto it = _entries.begin(); it != _entries.end(); )
                    it = expired(it->second, nowMs) ? _entries.erase(it) : std::next(it);
                if (_entries.size() >= kMaxEntries)
                    _entries.clear();
            }
            Entry e;
            e.kind         = kind;
            e.registration = kind == Kind::Found ? registration : std::string();
            e.type         = kind == Kind::Found ? type         : std::string();
            e.expiryMs     = (uint32_t)(nowMs + ttlMs(kind));
            _entries[icao24] = e;
        }

        size_t size() const { return _entries.size(); }

    private:
        std::map<std::string, Entry> _entries;

        static bool expired(const Entry &e, unsigned long nowMs)
        {
            return (int32_t)((uint32_t)nowMs - e.expiryMs) >= 0;
        }
    };

    // Whether an aircraft needs an airframe lookup at all: the feed gave a gap in what the
    // card describes.  OpenSky gives neither field; adsb.lol sometimes gives only one.
    inline bool wantsLookup(bool haveRegistration, bool haveType, bool haveAddress)
    {
        return haveAddress && !(haveRegistration && haveType);
    }
}
