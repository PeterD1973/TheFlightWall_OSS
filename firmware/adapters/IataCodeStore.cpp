/*
Purpose: Look up airport codes in the LittleFS ICAO/IATA table (see IataCodeStore.h and
core/IataTable.h).
Responsibilities:
- Validate the file header and size once at startup and cache the table geometry.
- Resolve ICAO -> IATA (~log2(count) seeks) and IATA -> ICAO (about twice that, as each
  probe reads an index entry and then its record).
- Fail silently on a miss so callers can fall back to the code they already have.
*/
#include "adapters/IataCodeStore.h"
#include <LittleFS.h>
#include "utils/TelnetLogger.h"

static constexpr const char *kPath = "/iata.bin";

static bool readFromFile(void *ctx, uint32_t offset, uint8_t *buf, size_t len)
{
    File *f = static_cast<File *>(ctx);
    return f->seek(offset) && f->read(buf, len) == (int)len;
}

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

    uint8_t header[kIataTableHeaderLenV2];
    IataTableInfo info;
    if (f.read(header, sizeof(header)) != (int)sizeof(header) ||
        !parseIataTableHeader(header, info))
    {
        Log.printf("IataCodeStore: %s has a bad or unsupported header — IATA codes disabled\n",
                   kPath);
        f.close();
        return false;
    }

    const size_t expectedBytes = info.totalBytes();
    if (f.size() != expectedBytes)
    {
        Log.printf("IataCodeStore: size mismatch — got %u bytes, expected %u "
                   "— IATA codes disabled\n",
                   (unsigned)f.size(), (unsigned)expectedBytes);
        f.close();
        return false;
    }
    f.close();

    _info      = info;
    _available = true;

    Log.printf("IataCodeStore: %u airports loaded, %u in the IATA index (%u bytes)\n",
               (unsigned)_info.count, (unsigned)_info.indexCount, (unsigned)expectedBytes);
    if (!_info.hasReverse())
        Log.println("IataCodeStore: version 1 table has no IATA index — IATA to ICAO lookups "
                    "will miss. Run tools/gen_icao_iata.py then 'pio run --target uploadfs'.");
    return true;
}

bool IataCodeStore::getIataCode(const String &airportIcao, String &outIata)
{
    outIata = String();

    if (!_available || airportIcao.length() != kIataTableIcaoLen)
        return false;

    File f = LittleFS.open(kPath, "r");
    if (!f)
        return false;

    char iata[kIataTableMaxIataLen + 1];
    const bool hit = findIataByIcao(readFromFile, &f, _info, airportIcao.c_str(),
                                    iata, sizeof(iata));
    f.close();

    if (!hit)
        return false;
    outIata = String(iata);
    return true;
}

bool IataCodeStore::getIcaoCode(const String &airportIata, String &outIcao)
{
    outIcao = String();

    if (!hasReverse() || airportIata.length() != _info.iataLen)
        return false;

    File f = LittleFS.open(kPath, "r");
    if (!f)
        return false;

    char icao[kIataTableIcaoLen + 1];
    const bool hit = findIcaoByIata(readFromFile, &f, _info, airportIata.c_str(),
                                    icao, sizeof(icao));
    f.close();

    if (!hit)
        return false;
    outIcao = String(icao);
    return true;
}
