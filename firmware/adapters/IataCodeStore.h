#pragma once
/*
Purpose: Translate airport codes between ICAO and IATA, both ways, from /iata.bin in
LittleFS.

  ICAO -> IATA  for OpenSkyRouteFetcher: the OpenSky flights endpoint returns ICAO airport
                codes, and the display prefers IATA.  The other route sources return IATA
                codes directly, so a miss costs nothing beyond showing the ICAO code.
  IATA -> ICAO  for Flightradar24, whose feed carries IATA codes only, while the airport
                name and position tables (airports.bin) are keyed by ICAO.

The file format, and the binary searches, are in core/IataTable.h.  An older file with no
IATA index (version 1) still loads: ICAO -> IATA works and IATA -> ICAO always misses (see
hasReverse()).

The table lives in the filesystem rather than the binary because at ~72 KB it would be the
single largest object in the firmware.  Both OTA slots must hold the firmware, so every
byte in the binary is spent twice.

Populate: run tools/gen_icao_iata.py, then 'pio run --target uploadfs'.
*/

#include <Arduino.h>
#include "core/IataTable.h"

class IataCodeStore
{
public:
    // Validates the table header and size.  LittleFS must already be mounted — call
    // after LocalLogoStore::initialize().  Returns false when the file is missing or
    // malformed, after which lookups return false silently.
    bool initialize();

    // ICAO -> IATA.  Returns true and fills outIata on a hit.
    bool getIataCode(const String &airportIcao, String &outIata);

    // IATA -> ICAO.  Returns true and fills outIcao on a hit.  Always false when the file
    // has no IATA index; check hasReverse() to tell that from an unknown airport.
    bool getIcaoCode(const String &airportIata, String &outIcao);

    bool available()  const { return _available; }
    bool hasReverse() const { return _available && _info.hasReverse(); }

private:
    bool          _available = false;
    IataTableInfo _info;
};
