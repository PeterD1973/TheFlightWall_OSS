#pragma once
/*
Purpose: Resolve an ICAO aircraft type designator to display names — "A20N" to "A320neo"
(short) and "Airbus A320neo" (full) — from /aircraft.bin in LittleFS.

The short form is for tight spaces and the full form for when there is room; see
NeoMatrixDisplay::aircraftLabel.  A type that is not in the table is simply shown by its
ICAO code.  The table is curated in tools/data/aircraft_names.csv, which was seeded from
OpenFlights data (ODbL) — see its header and NOTICE.

Populate: run tools/gen_aircraft_names.py, then 'pio run --target uploadfs'.
*/

#include "adapters/NameTableStore.h"

class AircraftTypeStore : public NameTableStore
{
public:
    AircraftTypeStore()
        : NameTableStore("/aircraft.bin", "FWAC", "aircraft type names", "tools/gen_aircraft_names.py") {}

    // True and fills both names on a hit.
    bool getAircraftNames(const String &typeCode, String &outShort, String &outFull)
    {
        return lookup(typeCode, outShort, &outFull);
    }
};
