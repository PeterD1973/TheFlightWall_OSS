#pragma once
/*
Purpose: Copy a JSON string field into a FlightInfo String.
Shared by the enrichment fetchers (AdsbdbFetcher, HexDbFetcher), which both build a
FlightInfo from several lookups and must never let a later, weaker source overwrite
a value an earlier one already supplied.
*/

#include <Arduino.h>
#include <ArduinoJson.h>

namespace JsonFields
{
    // The field's value, or nullptr when it is absent, null, not a string or empty.
    inline const char *text(JsonVariantConst v)
    {
        const char *s = v.is<const char *>() ? v.as<const char *>() : nullptr;
        return (s && *s) ? s : nullptr;
    }

    // dst = v when v holds text and dst is still empty.
    inline void fillIfEmpty(String &dst, JsonVariantConst v)
    {
        if (dst.length() == 0)
            if (const char *s = text(v))
                dst = s;
    }
}
