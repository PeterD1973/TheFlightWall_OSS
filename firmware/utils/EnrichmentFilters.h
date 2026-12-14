#pragma once
/*
Purpose: ArduinoJson filters for the enrichment APIs, so only the fields we use
are kept while a response is parsed.  adsbdb's route answer, for one, carries
coordinates, elevations and country names for both airports that nothing here reads.

Arduino-free (ArduinoJson only) so test/test_enrichment can check each filter
against real response bodies on the host.  A typo in a filter key does not fail
loudly — the field just silently never arrives — which is exactly what those tests
are for.
*/

#include <ArduinoJson.h>

namespace EnrichmentFilters
{
    // GET https://api.adsbdb.com/v0/callsign/{callsign}
    inline void adsbdbRoute(JsonDocument &f)
    {
        JsonObject fr = f["response"]["flightroute"].to<JsonObject>();
        fr["airline"]["name"]            = true;
        fr["airline"]["icao"]            = true;
        fr["origin"]["icao_code"]        = true;
        fr["origin"]["iata_code"]        = true;
        fr["destination"]["icao_code"]   = true;
        fr["destination"]["iata_code"]   = true;
    }

    // GET https://api.adsbdb.com/v0/aircraft/{icao24}
    inline void adsbdbAircraft(JsonDocument &f)
    {
        JsonObject ac = f["response"]["aircraft"].to<JsonObject>();
        ac["icao_type"]                         = true;
        ac["registration"]                      = true;
        ac["registered_owner"]                  = true;
        ac["registered_owner_operator_flag_code"] = true;
    }

    // GET https://hexdb.io/api/v1/aircraft/{ICAO24}
    inline void hexdbAircraft(JsonDocument &f)
    {
        f["Registration"]     = true;
        f["ICAOTypeCode"]     = true;
        f["OperatorFlagCode"] = true;
        f["RegisteredOwners"] = true;
    }

    // GET https://hexdb.io/api/v1/route/icao/{callsign}
    inline void hexdbRoute(JsonDocument &f)
    {
        f["route"] = true;
    }

    // GET https://hexdb.io/api/v1/airport/icao/{icao}
    inline void hexdbAirport(JsonDocument &f)
    {
        f["iata"] = true;
    }
}
