#pragma once
/*
Purpose: Reading METAR observations from aviationweather.gov's Data API, and
choosing the one nearest the wall.  Arduino-free (ArduinoJson + libc only) so it can
be tested on the host against real captured rows.

GET https://aviationweather.gov/api/data/metar?bbox=lat0,lon0,lat1,lon1&format=json
GET https://aviationweather.gov/api/data/metar?ids=EGNM&format=json
Row (every field optional in practice): icaoId, name, lat, lon, obsTime (epoch s),
temp / dewp (°C), wdir (degrees, or the string "VRB"), wspd / wgst (knots),
visib (statute miles — a number, or a string such as "6+" or "10+" meaning "at least"),
altim (hPa, whatever the station reports), wxString, fltCat (VFR/MVFR/IFR/LIFR),
clouds [{cover, base (feet AGL, may be null)}], cover (worst layer, "OVX" for a
vertical-visibility sky) and rawOb.

What has to be right:
  - Absent is not zero.  A station that does not report temperature has no
    temperature, not 0 °C; a missing visibility is not "fog".  Every reading carries
    its own "have it" flag, and the display prints nothing for a reading it lacks.
  - Visibility "6+" is a lower bound.  The API converts a UK/ICAO 9999 ("10 km or
    more") to "6+" statute miles; read as a number it would say 6 miles (9.7 km).
  - Ceiling is the base of the lowest BROKEN or OVERCAST layer (or a vertical
    visibility), not the lowest cloud: a few-at-500-ft sky is not a ceiling.
  - The nearest station is not always the best one.  Some report nothing but the
    time ("//// //////"), and would blank the screen from a few km nearer than a
    working neighbour.  A station that gave a flight category wins over one that
    did not, nearer or not.
*/

#include <ArduinoJson.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "utils/GeoUtils.h"

namespace Metar
{
    enum class Category : uint8_t { Unknown, VFR, MVFR, IFR, LIFR };

    struct Layer
    {
        char cover[4] = "";        // FEW SCT BKN OVC (VV for a vertical visibility)
        int  baseFt   = -1;        // feet above the station; -1 = not reported
    };

    struct Observation
    {
        bool     valid        = false;
        char     icao[8]      = "";
        char     name[40]     = "";     // "Leeds Bradford Intl" — the API's name up to its first comma
        double   distanceKm   = NAN;    // from the configured location
        Category category     = Category::Unknown;
        uint32_t obsTime      = 0;      // epoch seconds; 0 = unknown

        bool     hasWind      = false;
        bool     windVariable = false;  // "VRB": direction is meaningless
        int      windDirDeg   = 0;
        int      windKt       = 0;
        int      gustKt       = 0;      // 0 = no gust reported

        bool     hasVis       = false;
        bool     visAtLeast   = false;  // the figure is a floor ("6+"), not a measurement
        float    visKm        = 0;
        float    visSm        = 0;      // the same, in statute miles as the API gave it

        char     wx[24]       = "";     // present weather, as reported: "-DZ BR", "+TSRA"

        Layer    layers[4];
        uint8_t  layerCount   = 0;
        bool     skyClear     = false;  // CLR / SKC / NSC / CAVOK: reported, and nothing there
        bool     skyObscured  = false;  // vertical visibility: the sky cannot be seen
        int      ceilingFt    = -1;     // -1 = no ceiling (or unknown)

        bool     hasTemp      = false;
        float    tempC        = 0;
        bool     hasDew       = false;
        float    dewC         = 0;

        bool     hasPressure  = false;
        float    pressureHpa  = 0;
    };

    // A finite number, or NAN when absent/null/non-numeric/non-finite.
    inline double number(JsonVariantConst v)
    {
        if (!v.is<double>())
            return NAN;
        const double d = v.as<double>();
        return isfinite(d) ? d : NAN;
    }

    inline Category parseCategory(const char *s)
    {
        if (!s) return Category::Unknown;
        if (strcmp(s, "VFR")  == 0) return Category::VFR;
        if (strcmp(s, "MVFR") == 0) return Category::MVFR;
        if (strcmp(s, "IFR")  == 0) return Category::IFR;
        if (strcmp(s, "LIFR") == 0) return Category::LIFR;
        return Category::Unknown;
    }

    inline const char *categoryName(Category c)
    {
        switch (c)
        {
            case Category::VFR:  return "VFR";
            case Category::MVFR: return "MVFR";
            case Category::IFR:  return "IFR";
            case Category::LIFR: return "LIFR";
            default:             return "";
        }
    }

    // The fields parseObservation() reads from each row.  The rest of the reply —
    // rawOb, receiptTime, qcField, slp, precip, elev and so on — is discarded while
    // it streams.
    inline void filter(JsonDocument &f)
    {
        JsonObject row = f[0].to<JsonObject>();
        row["icaoId"]   = true;
        row["name"]     = true;
        row["lat"]      = true;
        row["lon"]      = true;
        row["obsTime"]  = true;
        row["temp"]     = true;
        row["dewp"]     = true;
        row["wdir"]     = true;
        row["wspd"]     = true;
        row["wgst"]     = true;
        row["visib"]    = true;
        row["altim"]    = true;
        row["wxString"] = true;
        row["fltCat"]   = true;
        row["cover"]    = true;
        row["clouds"]   = true;
    }

    inline void copyTo(char *dst, size_t cap, const char *src)
    {
        if (!src) { dst[0] = '\0'; return; }
        strncpy(dst, src, cap - 1);
        dst[cap - 1] = '\0';
    }

    // Read one row.  Needs only an identifier; every reading is optional.  Returns
    // false for a row with no usable identity (the caller skips it).
    inline bool parseObservation(JsonObjectConst row, Observation &o)
    {
        o = Observation();

        const char *id = row["icaoId"].is<const char *>() ? row["icaoId"].as<const char *>() : nullptr;
        if (!id || !*id)
            return false;
        copyTo(o.icao, sizeof(o.icao), id);

        // "Leeds Bradford Intl, EN, GB" → "Leeds Bradford Intl".  "null, , null" is
        // what the API says for a station it has no name for.
        if (row["name"].is<const char *>())
        {
            copyTo(o.name, sizeof(o.name), row["name"].as<const char *>());
            if (char *comma = strchr(o.name, ','))
                *comma = '\0';
            if (strcmp(o.name, "null") == 0)
                o.name[0] = '\0';
        }

        o.category = parseCategory(row["fltCat"].is<const char *>() ? row["fltCat"].as<const char *>() : nullptr);

        const double ot = number(row["obsTime"]);
        if (!isnan(ot) && ot > 0)
            o.obsTime = (uint32_t)ot;

        // Wind: direction is a number, or "VRB".  Speed alone is enough to report.
        const double wspd = number(row["wspd"]);
        if (!isnan(wspd))
        {
            o.hasWind = true;
            o.windKt  = (int)lround(wspd);
            const double wdir = number(row["wdir"]);
            if (!isnan(wdir))
                o.windDirDeg = ((int)lround(wdir) % 360 + 360) % 360;
            else
                o.windVariable = (o.windKt > 0);     // calm needs no direction
            const double g = number(row["wgst"]);
            if (!isnan(g) && g > 0)
                o.gustKt = (int)lround(g);
        }

        // Visibility: statute miles, as a number or as "6+" / "10+".
        {
            JsonVariantConst v = row["visib"];
            double sm = number(v);
            if (!isnan(sm))
            {
                o.hasVis = true;
                o.visSm  = (float)sm;
                o.visKm  = (float)(sm * 1.609344);
            }
            else if (v.is<const char *>())
            {
                const char *s = v.as<const char *>();
                char *end = nullptr;
                sm = strtod(s, &end);
                if (end != s && isfinite(sm))
                {
                    o.hasVis     = true;
                    o.visAtLeast = (*end == '+');
                    o.visSm      = (float)sm;
                    o.visKm      = (float)(sm * 1.609344);
                }
            }
        }

        if (row["wxString"].is<const char *>())
            copyTo(o.wx, sizeof(o.wx), row["wxString"].as<const char *>());

        // Cloud.  A layer's base is feet AGL and may be null (no base reported).
        const char *topCover = row["cover"].is<const char *>() ? row["cover"].as<const char *>() : nullptr;
        JsonArrayConst clouds = row["clouds"].as<JsonArrayConst>();
        for (JsonObjectConst c : clouds)
        {
            const char *cover = c["cover"].is<const char *>() ? c["cover"].as<const char *>() : nullptr;
            if (!cover)
                continue;
            const double base = number(c["base"]);
            const bool   isBase = !isnan(base) && base >= 0;

            // OVX and VV are a vertical visibility: the sky is hidden, and its
            // "base" is how high you can see, which is the effective ceiling.
            if (strcmp(cover, "OVX") == 0 || strcmp(cover, "VV") == 0)
            {
                o.skyObscured = true;
                if (isBase && (o.ceilingFt < 0 || (int)base < o.ceilingFt))
                    o.ceilingFt = (int)lround(base);
                continue;
            }
            if (strcmp(cover, "CLR") == 0 || strcmp(cover, "SKC") == 0 ||
                strcmp(cover, "NSC") == 0 || strcmp(cover, "NCD") == 0 ||
                strcmp(cover, "CAVOK") == 0)
            {
                o.skyClear = true;
                continue;
            }
            if (o.layerCount < sizeof(o.layers) / sizeof(o.layers[0]))
            {
                Layer &l = o.layers[o.layerCount++];
                copyTo(l.cover, sizeof(l.cover), cover);
                l.baseFt = isBase ? (int)lround(base) : -1;
            }
            if ((strcmp(cover, "BKN") == 0 || strcmp(cover, "OVC") == 0) && isBase)
                if (o.ceilingFt < 0 || (int)base < o.ceilingFt)
                    o.ceilingFt = (int)lround(base);
        }
        // No layers listed.  The top-level `cover` says whether that is "clear" or
        // "vertical visibility with no height" — and OVX with an empty list is real:
        // it is what a fog report with VV/// looks like.
        if (o.layerCount == 0 && !o.skyObscured)
        {
            if (topCover && strcmp(topCover, "OVX") == 0)
                o.skyObscured = true;
            else if (topCover && (strcmp(topCover, "CLR") == 0 || strcmp(topCover, "SKC") == 0 ||
                                  strcmp(topCover, "NSC") == 0 || strcmp(topCover, "CAVOK") == 0))
                o.skyClear = true;
        }

        const double t = number(row["temp"]);
        if (!isnan(t)) { o.hasTemp = true; o.tempC = (float)t; }
        const double d = number(row["dewp"]);
        if (!isnan(d)) { o.hasDew = true; o.dewC = (float)d; }

        // Sanity floor: a pressure outside this range is a bad decode, not weather.
        const double p = number(row["altim"]);
        if (!isnan(p) && p > 800 && p < 1100)
        {
            o.hasPressure = true;
            o.pressureHpa = (float)p;
        }

        o.valid = true;
        return true;
    }

    // True when a row carries enough to be worth showing.
    inline bool hasReadings(const Observation &o)
    {
        return o.category != Category::Unknown || o.hasWind || o.hasVis || o.hasTemp;
    }

    // Choose, from an array of METAR rows, the observation to show for a wall at
    // (lat, lon): the nearest station that reports something, else the nearest at
    // all.  Rows without coordinates cannot be placed and are skipped.
    // Returns false when no row qualifies.
    inline bool pickNearest(JsonArrayConst rows, double lat, double lon, Observation &best)
    {
        bool   have = false;
        double bestKm = INFINITY;
        bool   bestUseful = false;

        for (JsonObjectConst row : rows)
        {
            const double rlat = number(row["lat"]);
            const double rlon = number(row["lon"]);
            if (isnan(rlat) || isnan(rlon))
                continue;

            Observation o;
            if (!parseObservation(row, o))
                continue;
            o.distanceKm = haversineKm(lat, lon, rlat, rlon);

            const bool useful = hasReadings(o);
            const bool better = !have
                             || (useful && !bestUseful)
                             || (useful == bestUseful && o.distanceKm < bestKm);
            if (better)
            {
                best       = o;
                bestKm     = o.distanceKm;
                bestUseful = useful;
                have       = true;
            }
        }
        return have;
    }

    // ── Risk levels, for colouring the rows ─────────────────────────────────
    // Visibility and ceiling use the flight-category boundaries (the US National
    // Weather Service's, which is also what the API's own `fltCat` uses), so a row's
    // colour is the category that row alone would give — and the header's category is
    // the worse of the two.  Category is ordered by severity: VFR < MVFR < IFR < LIFR.
    //   visibility  VFR > 5 SM   MVFR 3 to 5   IFR 1 to <3   LIFR < 1
    //   ceiling     VFR > 3000   MVFR 1000-3000 IFR 500 to <1000  LIFR < 500   (feet AGL)
    // Unknown means "not reported": the row is not drawn, so there is nothing to colour.

    inline Category visibilityCategory(const Observation &o)
    {
        if (!o.hasVis)       return Category::Unknown;
        if (o.visSm >  5.0f) return Category::VFR;
        if (o.visSm >= 3.0f) return Category::MVFR;
        if (o.visSm >= 1.0f) return Category::IFR;
        return Category::LIFR;
    }

    // No ceiling (few/scattered cloud only, or clear) is VFR.  A sky hidden by fog
    // with no height reported counts as the lowest category — the API itself calls
    // such a report LIFR — rather than as "no ceiling".
    inline Category ceilingCategory(const Observation &o)
    {
        if (o.ceilingFt >= 0)
        {
            if (o.ceilingFt >  3000) return Category::VFR;
            if (o.ceilingFt >= 1000) return Category::MVFR;
            if (o.ceilingFt >=  500) return Category::IFR;
            return Category::LIFR;
        }
        if (o.skyObscured)                             return Category::LIFR;
        if (o.layerCount > 0 || o.skyClear)            return Category::VFR;
        return Category::Unknown;
    }

    // Wind has no official category.  Graded on the stronger of the sustained wind and
    // the gust, since the gust is what a pilot has to cope with:
    //   Low <= 10 kt   Caution 11-17   High 18-24   Severe >= 25
    enum class WindLevel : uint8_t { None, Low, Caution, High, Severe };

    inline WindLevel windLevel(const Observation &o)
    {
        if (!o.hasWind) return WindLevel::None;
        const int kt = o.gustKt > o.windKt ? o.gustKt : o.windKt;
        if (kt <= 10) return WindLevel::Low;
        if (kt <= 17) return WindLevel::Caution;
        if (kt <= 24) return WindLevel::High;
        return WindLevel::Severe;
    }

    // ── Formatting ──────────────────────────────────────────────────────────
    // Each writes at most `cap` bytes, always NUL-terminated, and an empty string
    // when the reading is missing.

    // "Wind 150/4kt", "Wind 150/4kt G15", "Wind VRB/3kt", "Wind calm".
    inline void formatWind(const Observation &o, char *out, size_t cap)
    {
        if (!o.hasWind)                    { out[0] = '\0'; return; }
        if (o.windKt == 0)                 { snprintf(out, cap, "Wind calm"); return; }
        char dir[8];
        if (o.windVariable) snprintf(dir, sizeof(dir), "VRB");
        else                snprintf(dir, sizeof(dir), "%03d", o.windDirDeg);
        if (o.gustKt > 0) snprintf(out, cap, "Wind %s/%dkt G%d", dir, o.windKt, o.gustKt);
        else              snprintf(out, cap, "Wind %s/%dkt", dir, o.windKt);
    }

    // "Vis 1100m", "Vis 4800m", "Vis 8km", "Vis 10km+".  Metres below 5 km, as a
    // METAR reports them (the API gives statute miles, so these are the nearest 100 m
    // to the converted figure), whole kilometres above.
    inline void formatVisibility(const Observation &o, char *out, size_t cap)
    {
        if (!o.hasVis) { out[0] = '\0'; return; }
        if (o.visAtLeast && o.visKm >= 9.0f) { snprintf(out, cap, "Vis 10km+"); return; }
        const char *plus = o.visAtLeast ? "+" : "";
        if (o.visKm < 5.0f)
            snprintf(out, cap, "Vis %dm%s", (int)(lround(o.visKm * 10.0) * 100), plus);
        else
            snprintf(out, cap, "Vis %dkm%s", (int)lround(o.visKm), plus);
    }

    // Up to three layers, "SCT020 BKN032"; "Sky clear"; "Sky obscured"; or "" when
    // the report said nothing about cloud.  Base in hundreds of feet, as in a METAR.
    inline void formatSky(const Observation &o, char *out, size_t cap)
    {
        out[0] = '\0';
        if (o.layerCount > 0)
        {
            size_t n = 0;
            for (uint8_t i = 0; i < o.layerCount && i < 3; ++i)
            {
                const Layer &l = o.layers[i];
                char one[12];
                if (l.baseFt >= 0) snprintf(one, sizeof(one), "%s%03d", l.cover, (l.baseFt + 50) / 100);
                else               snprintf(one, sizeof(one), "%s", l.cover);
                n += snprintf(out + n, n < cap ? cap - n : 0, "%s%s", i ? " " : "", one);
                if (n >= cap) break;
            }
        }
        else if (o.skyObscured) snprintf(out, cap, "Sky obscured");
        else if (o.skyClear)    snprintf(out, cap, "Sky clear");
    }

    // "Ceiling 3200ft", "Ceiling none", "Ceiling VV" (hidden sky, no height), or ""
    // when the report said nothing about cloud.
    inline void formatCeiling(const Observation &o, char *out, size_t cap)
    {
        if (o.ceilingFt >= 0)
            snprintf(out, cap, o.skyObscured ? "Ceiling VV %dft" : "Ceiling %dft", o.ceilingFt);
        else if (o.skyObscured)
            snprintf(out, cap, "Ceiling VV");
        else if (o.layerCount > 0 || o.skyClear)
            snprintf(out, cap, "Ceiling none");
        else
            out[0] = '\0';
    }

    // "11/11C Q1015" — temperature / dew point, then QNH in hPa.  Either half is
    // dropped when not reported.
    inline void formatTempPressure(const Observation &o, char *out, size_t cap)
    {
        out[0] = '\0';
        size_t n = 0;
        if (o.hasTemp)
        {
            if (o.hasDew) n += snprintf(out + n, cap - n, "%d/%dC", (int)lround(o.tempC), (int)lround(o.dewC));
            else          n += snprintf(out + n, cap - n, "%dC",     (int)lround(o.tempC));
        }
        if (o.hasPressure && n < cap)
            snprintf(out + n, cap - n, "%sQ%d", n ? " " : "", (int)lround(o.pressureHpa));
    }
}
