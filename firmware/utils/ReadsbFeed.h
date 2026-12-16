#pragma once
/*
Purpose: Reading the readsb / tar1090 aircraft JSON that both Tar1090Fetcher and
AdsbLolFetcher consume.  Arduino-free (ArduinoJson only) so it can be tested on the
host against real captured rows.

The one thing that has to be right is altitude.  `alt_baro` is a number of feet for
an aircraft in the air and the STRING "ground" for one on the surface.  Read as a
number the string comes out as 0, which is sea level — an aircraft that looks like it
is flying at zero feet, and one that slips past a minimum-altitude filter because
"ground" is not a number it can compare.  So the sentinel is recognised first and
reported separately, and callers drop those aircraft.

The filter and the "finite number or unknown" reader are derived from
AdsbLolFetcher in TheFlightWall_OSS by Charles Schwartz (chaim354) —
https://github.com/chaim354/TheFlightWall_OSS — Apache License 2.0 (see LICENSE and
NOTICE).  Modified for this project: split out of the fetcher, shared with
Tar1090Fetcher, and tested on the host.
*/

#include <ArduinoJson.h>
#include <math.h>
#include <string.h>

namespace Readsb
{
    // A finite number, or NAN when the field is absent, null, not a number, or
    // not finite.  Not `x | 0`: that turns a missing altitude into sea level, a
    // missing speed into "stationary" and a missing climb rate into level flight,
    // and a viewer would believe all three.
    inline double number(JsonVariantConst v)
    {
        if (!v.is<double>())
            return NAN;
        const double d = v.as<double>();
        return isfinite(d) ? d : NAN;
    }

    // `alt_baro` in feet, or NAN when unknown.  Sets `ground` for the "ground"
    // sentinel (and then returns NAN: a surface aircraft has no altitude).
    inline double altitudeFeet(JsonVariantConst v, bool &ground)
    {
        ground = false;
        if (v.is<const char *>())
        {
            const char *s = v.as<const char *>();
            ground = (s != nullptr && strcmp(s, "ground") == 0);
            return NAN;
        }
        return number(v);
    }

    // The fields AdsbLolFetcher reads from each row of `ac`.  Everything else —
    // ias/tas/mach/wind/nav_* and the rest of readsb's ~50 fields — is discarded
    // while the response streams, which is what keeps a 30 KB reply out of the heap.
    inline void adsbLolFilter(JsonDocument &f)
    {
        JsonObject row = f["ac"][0].to<JsonObject>();
        row["hex"]       = true;
        row["flight"]    = true;
        row["r"]         = true;   // registration
        row["t"]         = true;   // ICAO type
        row["dbFlags"]   = true;   // database flags; bit 0 = military
        row["lat"]       = true;
        row["lon"]       = true;
        row["alt_baro"]  = true;
        row["alt_geom"]  = true;
        row["gs"]        = true;
        row["track"]     = true;
        row["baro_rate"] = true;
        row["geom_rate"] = true;
        row["seen_pos"]  = true;
    }
}
