#pragma once
/*
Purpose: Local wall-clock time for the user's location, daylight saving included.
Arduino-free (libc only) so the zone table can be checked on the host.

A zone is a POSIX TZ string — "GMT0BST,M3.5.0/1,M10.5.0" is UK time: GMT, BST from
01:00 UTC on the last Sunday of March to 01:00 UTC on the last Sunday of October.  The
C library does the rule arithmetic; this file holds the table of zones offered in the
web UI and the one conversion everything shares.

Why a zone and not a UTC offset: an offset is right for half the year in most places.
There is no offset setting; a saved one from an earlier build is carried over as a fixed
zone by fixedOffsetZone(), which keeps that install's local time exactly as it was.

The zone is applied to the process (setenv TZ + tzset) by apply(), once, when settings
load or change — not on every conversion, which the main loop makes every 10 ms.
configTime() on the ESP32 resets TZ to a fixed offset, so apply() must be called again
after it.
*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// One entry per distinct rule; the label names the places that share it.  Names in the
// TZ strings are at least three letters (no <+03> forms), so the strings are safe to
// drop into an HTML attribute unescaped.  Each rule is checked against real dates in
// test/test_localtime.
#define FW_TIMEZONE_LIST(X) \
    X("UTC",                                        "UTC0") \
    X("UK, Ireland (GMT/BST)",                      "GMT0BST,M3.5.0/1,M10.5.0") \
    X("Portugal (WET/WEST)",                        "WET0WEST,M3.5.0/1,M10.5.0") \
    X("Central Europe (CET/CEST)",                  "CET-1CEST,M3.5.0,M10.5.0/3") \
    X("Eastern Europe (EET/EEST)",                  "EET-2EEST,M3.5.0/3,M10.5.0/4") \
    X("Moscow, Istanbul (UTC+3)",                   "MSK-3") \
    X("Gulf (UTC+4)",                               "GST-4") \
    X("India (UTC+5:30)",                           "IST-5:30") \
    X("Thailand, Vietnam (UTC+7)",                  "ICT-7") \
    X("China, Singapore, Perth (UTC+8)",            "AWST-8") \
    X("Japan, Korea (UTC+9)",                       "JST-9") \
    X("Adelaide (ACST/ACDT)",                       "ACST-9:30ACDT,M10.1.0,M4.1.0/3") \
    X("Sydney, Melbourne (AEST/AEDT)",              "AEST-10AEDT,M10.1.0,M4.1.0/3") \
    X("Brisbane (AEST, no DST)",                    "AEST-10") \
    X("New Zealand (NZST/NZDT)",                    "NZST-12NZDT,M9.5.0,M4.1.0/3") \
    X("South Africa (SAST)",                        "SAST-2") \
    X("Brazil, Argentina (UTC-3)",                  "BRT3") \
    X("Newfoundland (NST/NDT)",                     "NST3:30NDT,M3.2.0,M11.1.0") \
    X("Atlantic Canada (AST/ADT)",                  "AST4ADT,M3.2.0,M11.1.0") \
    X("US/Canada Eastern (EST/EDT)",                "EST5EDT,M3.2.0,M11.1.0") \
    X("US/Canada Central (CST/CDT)",                "CST6CDT,M3.2.0,M11.1.0") \
    X("Mexico City (CST, no DST)",                  "CST6") \
    X("US/Canada Mountain (MST/MDT)",               "MST7MDT,M3.2.0,M11.1.0") \
    X("Arizona (MST, no DST)",                      "MST7") \
    X("US/Canada Pacific (PST/PDT)",                "PST8PDT,M3.2.0,M11.1.0") \
    X("Alaska (AKST/AKDT)",                         "AKST9AKDT,M3.2.0,M11.1.0") \
    X("Hawaii (HST)",                               "HST10")

namespace LocalTime
{
    struct Preset { const char *label; const char *tz; };

#define FW_TZ_ENTRY(label, tz) { label, tz },
    static const Preset kPresets[] = { FW_TIMEZONE_LIST(FW_TZ_ENTRY) };
#undef FW_TZ_ENTRY
    static const size_t kPresetCount = sizeof(kPresets) / sizeof(kPresets[0]);

    // Make `zone` the process time zone.  Empty means UTC.
    inline void apply(const char *zone)
    {
        setenv("TZ", (zone && *zone) ? zone : "UTC0", 1);
        tzset();
    }

    // Local broken-down time for `utc`, in the zone set by apply(), daylight saving
    // included.  False before the clock has been set (anything before 2000 is the
    // un-synced epoch) or if the conversion fails.
    inline bool convert(time_t utc, struct tm &out)
    {
        if (utc < 946684800L)
            return false;
        return localtime_r(&utc, &out) != nullptr;
    }

    // The POSIX zone for a fixed offset east of UTC, in minutes: 60 -> "UTC-1" (POSIX
    // counts the other way), 330 -> "UTC-5:30", -300 -> "UTC5", 0 -> "UTC0".  No
    // daylight saving.  Used once, to carry over the old "UTC offset" setting.
    inline void fixedOffsetZone(int32_t offsetMinutes, char *out, size_t cap)
    {
        if (offsetMinutes >  14 * 60) offsetMinutes =  14 * 60;
        if (offsetMinutes < -12 * 60) offsetMinutes = -12 * 60;
        if (offsetMinutes == 0) { snprintf(out, cap, "UTC0"); return; }
        const int  mag  = offsetMinutes < 0 ? -offsetMinutes : offsetMinutes;
        const char *sign = offsetMinutes > 0 ? "-" : "";
        if (mag % 60) snprintf(out, cap, "UTC%s%d:%02d", sign, mag / 60, mag % 60);
        else          snprintf(out, cap, "UTC%s%d",      sign, mag / 60);
    }
}
