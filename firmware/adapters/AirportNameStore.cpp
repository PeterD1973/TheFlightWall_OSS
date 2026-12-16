/*
Purpose: Binary search the LittleFS airport-name table (see AirportNameStore.h).
Responsibilities:
- Validate the file header once at startup and cache the record geometry.
- Resolve ICAO -> short display name with ~log2(count) seeks per lookup.
- Fail silently on a miss so callers can fall back to the IATA / ICAO code.
*/
#include "adapters/AirportNameStore.h"
#include <LittleFS.h>
#include "utils/TelnetLogger.h"

static constexpr const char *kPath  = "/airports.bin";
static constexpr const char *kMagic = "FWAP";

bool AirportNameStore::initialize()
{
    _available = false;

    File f = LittleFS.open(kPath, "r");
    if (!f)
    {
        Log.printf("AirportNameStore: %s not found — airport names disabled. "
                   "Run tools/gen_airport_names.py then 'pio run --target uploadfs'.\n",
                   kPath);
        return false;
    }

    uint8_t header[kHeaderLen];
    if (f.read(header, kHeaderLen) != (int)kHeaderLen ||
        memcmp(header, kMagic, 4) != 0)
    {
        Log.printf("AirportNameStore: %s has a bad header — airport names disabled\n", kPath);
        f.close();
        return false;
    }

    const uint8_t  version = header[4];
    const uint8_t  nameLen = header[5];
    const uint16_t count   = (uint16_t)header[6] | ((uint16_t)header[7] << 8);

    if (version != 2 || nameLen == 0 || nameLen > kMaxNameLen || count == 0)
    {
        Log.printf("AirportNameStore: unsupported table (version %u, name_len %u, "
                   "count %u) — airport names disabled\n",
                   version, nameLen, count);
        f.close();
        return false;
    }

    const size_t expectedBytes = (size_t)kHeaderLen + (size_t)count * (kIcaoLen + nameLen + kPosLen);
    if (f.size() != expectedBytes)
    {
        Log.printf("AirportNameStore: size mismatch — got %u bytes, expected %u "
                   "— airport names disabled\n",
                   (unsigned)f.size(), (unsigned)expectedBytes);
        f.close();
        return false;
    }
    f.close();

    _count     = count;
    _nameLen   = nameLen;
    _recordLen = kIcaoLen + nameLen + kPosLen;
    _available = true;

    Log.printf("AirportNameStore: %u airports loaded (%u bytes, %u-char names)\n",
               _count, (unsigned)expectedBytes, _nameLen);
    return true;
}

bool AirportNameStore::getAirportName(const String &airportIcao, String &outName)
{
    outName = String();

    uint8_t record[kIcaoLen + kMaxNameLen + kPosLen];
    if (!findRecord(airportIcao, record))
        return false;

    char name[kMaxNameLen + 1];
    memcpy(name, record + kIcaoLen, _nameLen);
    name[_nameLen] = '\0';   // stored names are NUL-padded, not terminated
    outName = String(name);
    return outName.length() > 0;
}

bool AirportNameStore::getAirportPosition(const String &airportIcao, double &lat, double &lon)
{
    uint8_t record[kIcaoLen + kMaxNameLen + kPosLen];
    if (!findRecord(airportIcao, record))
        return false;

    const uint8_t *p = record + kIcaoLen + _nameLen;
    lat = (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)) / 100.0;
    lon = (int16_t)((uint16_t)p[2] | ((uint16_t)p[3] << 8)) / 100.0;
    return true;
}

bool AirportNameStore::findRecord(const String &airportIcao, uint8_t *record)
{
    if (!_available || airportIcao.length() != kIcaoLen)
        return false;

    String icao = airportIcao;
    icao.toUpperCase();

    File f = LittleFS.open(kPath, "r");
    if (!f)
        return false;

    int  lo = 0;
    int  hi = (int)_count - 1;

    while (lo <= hi)
    {
        const int mid = lo + (hi - lo) / 2;

        if (!f.seek((uint32_t)kHeaderLen + (uint32_t)mid * _recordLen) ||
            f.read(record, _recordLen) != (int)_recordLen)
            break;   // truncated or unreadable — treat as a miss

        const int cmp = strncmp(icao.c_str(), (const char *)record, kIcaoLen);
        if (cmp == 0)
        {
            f.close();
            return true;
        }

        if (cmp < 0) hi = mid - 1;
        else         lo = mid + 1;
    }

    f.close();
    return false;
}
