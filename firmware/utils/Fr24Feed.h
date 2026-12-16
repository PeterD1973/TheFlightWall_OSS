#pragma once
/*
Purpose: Reading Flightradar24's feed.js reply, which FlightRadar24Fetcher consumes.
Arduino-free (ArduinoJson and the standard library only) so it can be tested on the host.

  !!  feed.js is FR24's internal web feed, not an API.  The layout below is what it was on
  2026-12-16 and can change without notice; see FlightRadar24Fetcher.h.  !!

The reply is one JSON object.  Two keys are metadata ("full_count", "version") and every
other key is an opaque flight id whose value is a positional array:

   [0] ICAO24 hex (upper-case)   [1] lat          [2] lon       [3] track, degrees
   [4] altitude, feet            [5] speed, knots [6] squawk    [7] receiver id
   [8] ICAO aircraft type        [9] registration [10] timestamp, Unix seconds
  [11] origin, IATA             [12] destination, IATA          [13] flight number
  [14] on ground, 0 or 1        [15] vertical rate, ft/min      [16] callsign
  [17] glider flag              [18] operator, ICAO

A box over a busy airport is tens of aircraft, and the object has dynamic keys, so it cannot
be parsed whole on a board with no PSRAM.  RowScanner therefore cuts each flight's array out
of the byte stream as it arrives, and parseRow() reads one array at a time: memory use is one
row, however many aircraft there are.

Derived from FlightRadar24Fetcher in TheFlightWall_OSS by Charles Schwartz (chaim354) —
https://github.com/chaim354/TheFlightWall_OSS — licensed under the Apache License 2.0 (see
LICENSE and NOTICE at the repository root).  Modified for this project: the row layout and
its field meanings are taken from that file's comment; the reading is split out of the
fetcher, works on a stream instead of a parsed document, and is tested on the host.
*/

#include <ArduinoJson.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string>

namespace Fr24
{
    // Longest row kept.  A real row is about 140 bytes; this leaves room for long callsigns
    // and registrations.  A longer one is dropped whole rather than cut short.
    constexpr size_t kMaxRowBytes = 384;

    // Fewest elements a row must have for every field we read (index 16 is the callsign).
    constexpr size_t kMinRowFields = 17;

    struct Row
    {
        std::string icao24;           // lower-case
        double lat = NAN, lon = NAN;
        double trackDeg = NAN;
        double altitudeFt = NAN;
        double speedKt = NAN;
        double vrateFpm = NAN;
        bool   onGround = false;
        std::string aircraftType;     // ICAO, "B772"
        std::string registration;
        std::string originIata;       // empty unless exactly three letters
        std::string destIata;
        std::string flightNumber;     // "BA227"
        std::string callsign;
        std::string airlineIcao;      // empty unless exactly three letters
    };

    // A finite number, or NAN when the element is missing, null or not a number.
    inline double number(JsonVariantConst v)
    {
        if (!v.is<double>())
            return NAN;
        const double d = v.as<double>();
        return isfinite(d) ? d : NAN;
    }

    inline std::string text(JsonVariantConst v)
    {
        const char *s = v.is<const char *>() ? v.as<const char *>() : nullptr;
        std::string out = s ? s : "";
        const size_t a = out.find_first_not_of(" \t");
        const size_t b = out.find_last_not_of(" \t");
        return a == std::string::npos ? std::string() : out.substr(a, b - a + 1);
    }

    // Exactly `n` letters, upper-cased; anything else (empty, "N/A", a number) is dropped, so
    // a junk code can never reach the airport lookups.
    inline std::string letters(JsonVariantConst v, size_t n)
    {
        std::string s = text(v);
        if (s.size() != n)
            return std::string();
        for (char &c : s)
        {
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            if (c < 'A' || c > 'Z')
                return std::string();
        }
        return s;
    }

    // Reads one row, "[...]".  False when it is not an array, is too short, or has no
    // position (an aircraft we cannot place is of no use).  `out` is overwritten.
    inline bool parseRow(const char *json, size_t len, Row &out)
    {
        JsonDocument doc;
        if (deserializeJson(doc, json, len))
            return false;
        JsonArrayConst a = doc.as<JsonArrayConst>();
        if (a.isNull() || a.size() < kMinRowFields)
            return false;

        Row r;
        r.lat = number(a[1]);
        r.lon = number(a[2]);
        if (isnan(r.lat) || isnan(r.lon))
            return false;

        r.icao24 = text(a[0]);
        for (char &c : r.icao24)
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        r.trackDeg     = number(a[3]);
        r.altitudeFt   = number(a[4]);
        r.speedKt      = number(a[5]);
        r.vrateFpm     = number(a[15]);
        r.onGround     = number(a[14]) > 0.5;
        r.aircraftType = text(a[8]);
        r.registration = text(a[9]);
        r.originIata   = letters(a[11], 3);
        r.destIata     = letters(a[12], 3);
        r.flightNumber = text(a[13]);
        r.callsign     = text(a[16]);
        r.airlineIcao  = a.size() > 18 ? letters(a[18], 3) : std::string();
        out = r;
        return true;
    }

    // Cuts the array value of every top-level member out of the byte stream and hands each,
    // complete, to a callback — "[...]" text, ready for parseRow().  Members whose value is
    // not an array (the two metadata scalars) are skipped.  Feed it the body in any number
    // of pieces, of any size.
    class RowScanner
    {
    public:
        // The root `{` was seen: the body at least looks like a feed.
        bool sawRoot() const { return _sawRoot; }
        // Rows handed over, and rows dropped for being longer than kMaxRowBytes.
        unsigned rows() const { return _rows; }
        unsigned oversized() const { return _oversized; }

        // F is callable as void(const char *json, size_t len).
        template <typename F>
        void feed(const uint8_t *data, size_t n, F &&onRow)
        {
            for (size_t i = 0; i < n; ++i)
                step((char)data[i], onRow);
        }

    private:
        int    _depth = 0;               // 0 outside the root object, 1 at its members
        bool   _inString = false;
        bool   _escape = false;
        bool   _collecting = false;
        bool   _overflow = false;
        bool   _sawRoot = false;
        size_t _len = 0;
        unsigned _rows = 0, _oversized = 0;
        char   _buf[kMaxRowBytes];

        template <typename F>
        void step(char c, F &onRow)
        {
            if (_collecting)
            {
                if (_len < kMaxRowBytes) _buf[_len++] = c; else _overflow = true;
                if (_inString)
                {
                    if (_escape)          _escape = false;
                    else if (c == '\\')   _escape = true;
                    else if (c == '"')    _inString = false;
                    return;
                }
                if (c == '"')                         _inString = true;
                else if (c == '[' || c == '{')        ++_depth;
                else if (c == ']' || c == '}')
                {
                    if (--_depth == 1)
                    {
                        _collecting = false;
                        if (_overflow) ++_oversized;
                        else { ++_rows; onRow((const char *)_buf, _len); }
                    }
                }
                return;
            }

            if (_inString)
            {
                if (_escape)          _escape = false;
                else if (c == '\\')   _escape = true;
                else if (c == '"')    _inString = false;
                return;
            }
            switch (c)
            {
                case '"': _inString = true; break;
                case '{': if (_depth == 0) _sawRoot = true; ++_depth; break;
                case '[':
                    if (_depth == 1)
                    {
                        _collecting = true; _overflow = false;
                        _buf[0] = '['; _len = 1;
                    }
                    ++_depth;
                    break;
                case '}': case ']': if (_depth > 0) --_depth; break;
                default: break;
            }
        }
    };
}
