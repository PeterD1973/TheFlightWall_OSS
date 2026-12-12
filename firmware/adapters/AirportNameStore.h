#pragma once
/*
Purpose: Resolve an ICAO airport code to a short human-readable name.

File format: /airports.bin in LittleFS — an 8-byte header followed by
fixed-width records sorted by ICAO code, binary searched in place:

    header:  "FWAP" | uint8 version | uint8 name_len | uint16 count (LE)
    record:  char icao[4] (no terminator) | char name[name_len] (NUL-padded)

The table lives in the filesystem rather than PROGMEM for two reasons: at ~93 KB
it would crowd out the app partition, and keeping static data out of the binary
leaves OTA viable — both app slots must hold the firmware, so every byte in the
binary is spent twice.  See firmware/partitions.csv for the sizes.

Only scheduled-service airports are included (FlightDataFetcher discards
non-commercial callsigns, so nothing else can reach the display).  A miss is
normal and callers fall back to the IATA or ICAO code.

Populate: run tools/gen_airport_names.py, then 'pio run --target uploadfs'.
*/

#include <Arduino.h>

class AirportNameStore
{
public:
    // Validates the table header.  LittleFS must already be mounted — call
    // after LocalLogoStore::initialize().  Returns false when the file is
    // missing or malformed, after which lookups return false silently.
    bool initialize();

    // Binary searches the table.  Returns true and fills outName on a hit.
    bool getAirportName(const String &airportIcao, String &outName);

    bool available() const { return _available; }

private:
    // Upper bound on the on-disk name_len, so lookups can use a stack buffer.
    static constexpr uint8_t kMaxNameLen = 32;
    static constexpr uint8_t kIcaoLen    = 4;
    static constexpr uint8_t kHeaderLen  = 8;

    bool     _available  = false;
    uint16_t _count      = 0;
    uint8_t  _nameLen    = 0;
    uint8_t  _recordLen  = 0;
};
