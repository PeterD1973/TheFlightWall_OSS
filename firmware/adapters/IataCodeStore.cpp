/*
Purpose: Binary search the LittleFS ICAO→IATA table (see IataCodeStore.h).
Responsibilities:
- Validate the file header once at startup and cache the record geometry.
- Resolve ICAO -> IATA with ~log2(count) seeks per lookup.
- Fail silently on a miss so callers can fall back to the ICAO code.
*/
#include "adapters/IataCodeStore.h"
#include <LittleFS.h>
#include "utils/TelnetLogger.h"

static constexpr const char *kPath  = "/iata.bin";
static constexpr const char *kMagic = "FWIA";

bool IataCodeStore::initialize()
{
    _available = false;

    File f = LittleFS.open(kPath, "r");
    if (!f)
    {
        Log.printf("IataCodeStore: %s not found — IATA codes disabled. "
                   "Run tools/gen_icao_iata.py then 'pio run --target uploadfs'.\n",
                   kPath);
        return false;
    }

    uint8_t header[kHeaderLen];
    if (f.read(header, kHeaderLen) != (int)kHeaderLen ||
        memcmp(header, kMagic, 4) != 0)
    {
        Log.printf("IataCodeStore: %s has a bad header — IATA codes disabled\n", kPath);
        f.close();
        return false;
    }

    const uint8_t  version = header[4];
    const uint8_t  iataLen = header[5];
    const uint16_t count   = (uint16_t)header[6] | ((uint16_t)header[7] << 8);

    if (version != 1 || iataLen == 0 || iataLen > kMaxIataLen || count == 0)
    {
        Log.printf("IataCodeStore: unsupported table (version %u, iata_len %u, "
                   "count %u) — IATA codes disabled\n",
                   version, iataLen, count);
        f.close();
        return false;
    }

    const size_t expectedBytes = (size_t)kHeaderLen + (size_t)count * (kIcaoLen + iataLen);
    if (f.size() != expectedBytes)
    {
        Log.printf("IataCodeStore: size mismatch — got %u bytes, expected %u "
                   "— IATA codes disabled\n",
                   (unsigned)f.size(), (unsigned)expectedBytes);
        f.close();
        return false;
    }
    f.close();

    _count     = count;
    _iataLen   = iataLen;
    _recordLen = kIcaoLen + iataLen;
    _available = true;

    Log.printf("IataCodeStore: %u airports loaded (%u bytes)\n",
               _count, (unsigned)expectedBytes);
    return true;
}

bool IataCodeStore::getIataCode(const String &airportIcao, String &outIata)
{
    outIata = String();

    if (!_available || airportIcao.length() != kIcaoLen)
        return false;

    String icao = airportIcao;
    icao.toUpperCase();

    File f = LittleFS.open(kPath, "r");
    if (!f)
        return false;

    char record[kIcaoLen + kMaxIataLen];
    int  lo = 0;
    int  hi = (int)_count - 1;

    while (lo <= hi)
    {
        const int mid = lo + (hi - lo) / 2;

        if (!f.seek((uint32_t)kHeaderLen + (uint32_t)mid * _recordLen) ||
            f.read((uint8_t *)record, _recordLen) != (int)_recordLen)
            break;   // truncated or unreadable — treat as a miss

        const int cmp = strncmp(icao.c_str(), record, kIcaoLen);
        if (cmp == 0)
        {
            char iata[kMaxIataLen + 1];
            memcpy(iata, record + kIcaoLen, _iataLen);
            iata[_iataLen] = '\0';   // stored codes are not terminated
            f.close();
            outIata = String(iata);
            return outIata.length() > 0;
        }

        if (cmp < 0) hi = mid - 1;
        else         lo = mid + 1;
    }

    f.close();
    return false;
}
