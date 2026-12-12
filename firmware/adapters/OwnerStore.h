#pragma once
/*
Purpose: Resolve an aircraft's transponder address to the name of its owner.

File format: /owners.bin in LittleFS — see core/OwnerTable.h.  Generated per user
by tools/gen_celeb_owners.py from the celebplanes.com API, then uploaded with
'pio run --target uploadfs'.  It is not committed to the repository: the API's
terms forbid redistributing the data.  Owner data (c) celebplanes.com.

Only aircraft with a known owner appear, so a miss is the normal case and callers
treat the aircraft as having no owner.  A missing file is not an error either:
lookups simply return false, exactly as AirportNameStore does when its table is
absent.
*/

#include <Arduino.h>

class OwnerStore
{
public:
    // Validates the table header.  LittleFS must already be mounted — call after
    // LocalLogoStore::initialize().  Returns false when the file is missing or
    // malformed, after which lookups return false silently.
    bool initialize();

    // Looks up a six-hex-digit address as the data sources give it ("a370be").
    // Returns true and fills outOwner on a hit.
    bool getOwner(const String &icao24Hex, String &outOwner);

    bool available() const { return _available; }

private:
    bool     _available = false;
    uint16_t _count     = 0;
    uint8_t  _nameLen   = 0;
};
