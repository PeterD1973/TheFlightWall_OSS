#pragma once
/*
Purpose: Resolve an ICAO airport code to its IATA code.

File format: /iata.bin in LittleFS — an 8-byte header followed by fixed-width
records sorted by ICAO code, binary searched in place:

    header:  "FWIA" | uint8 version | uint8 iata_len | uint16 count (LE)
    record:  char icao[4] | char iata[iata_len]   (neither is terminated)

Only OpenSkyRouteFetcher needs this: the OpenSky flights endpoint returns ICAO
airport codes, and the display prefers IATA.  The other route sources return
IATA codes directly, so a miss here costs nothing beyond showing the ICAO code.

The table lives in the filesystem rather than the binary because at ~56 KB it
was the single largest object in the firmware — over a quarter of all the code
this project compiles.  Both OTA slots must hold the firmware, so every byte in
the binary is spent twice.

Populate: run tools/gen_icao_iata.py, then 'pio run --target uploadfs'.
*/

#include <Arduino.h>

class IataCodeStore
{
public:
    // Validates the table header.  LittleFS must already be mounted — call
    // after LocalLogoStore::initialize().  Returns false when the file is
    // missing or malformed, after which lookups return false silently.
    bool initialize();

    // Binary searches the table.  Returns true and fills outIata on a hit.
    bool getIataCode(const String &airportIcao, String &outIata);

    bool available() const { return _available; }

private:
    // Upper bound on the on-disk iata_len, so lookups can use a stack buffer.
    static constexpr uint8_t kMaxIataLen = 4;
    static constexpr uint8_t kIcaoLen    = 4;
    static constexpr uint8_t kHeaderLen  = 8;

    bool     _available = false;
    uint16_t _count     = 0;
    uint8_t  _iataLen   = 0;
    uint8_t  _recordLen = 0;
};
