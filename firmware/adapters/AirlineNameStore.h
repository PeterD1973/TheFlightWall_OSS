#pragma once
/*
Purpose: Resolve an ICAO airline designator to a curated short display name — "BAW" to
"British Airways", "SAS" to "SAS" — from /airlines.bin in LittleFS.

The names are written by hand in tools/data/airline_names.csv and kept to 15 characters,
the text column beside a logo.  They take precedence over the name adsbdb supplies, which
is the airline's legal name and often too long ("Scandinavian Airlines System"), and they
are what fills the slot when adsbdb has no route for the flight at all.  An airline that is
not in the table keeps whatever name the lookup returned.

Populate: run tools/gen_airline_names.py, then 'pio run --target uploadfs'.
*/

#include "adapters/NameTableStore.h"

class AirlineNameStore : public NameTableStore
{
public:
    AirlineNameStore()
        : NameTableStore("/airlines.bin", "FWAL", "airline names", "tools/gen_airline_names.py") {}

    // True and fills outName on a hit.
    bool getAirlineName(const String &airlineIcao, String &outName)
    {
        return lookup(airlineIcao, outName);
    }
};
