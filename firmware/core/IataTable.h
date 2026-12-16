#pragma once
/*
Purpose: Read the airport-code table (/iata.bin) in both directions — ICAO -> IATA and
IATA -> ICAO — with no dependency on Arduino or LittleFS, so it can be tested on a host
compiler against the file tools/gen_icao_iata.py actually writes.

Why both: OpenSky returns ICAO airport codes and the display wants IATA (ICAO -> IATA).
Flightradar24 returns IATA codes, but the airport name and position tables are keyed by
ICAO, so a route from it has to be turned back into ICAO first (IATA -> ICAO).

File format, version 2:

    header:  "FWIA" | uint8 version | uint8 iata_len | uint16 count (LE)
             | uint16 index_count (LE)                                 (10 bytes)
    records: char icao[4] | char iata[iata_len]   (neither is terminated)
             `count` of them, sorted by ICAO, byte-wise
    index:   uint16 record_number (LE), `index_count` of them, sorted by the IATA code
             of the record each one names

The records are what an ICAO lookup binary searches in place.  The index is a second view
of the same records, ordered by IATA: an IATA lookup binary searches the index, reading
each probe's record to compare its IATA code, then reads that record's ICAO code.  It costs
two bytes per airport rather than a second copy of the table.  An IATA code names one
airport, so the index holds each code once, which can make index_count smaller than count
(the generator drops an ICAO whose IATA code another airport has already claimed).

Version 1 had an 8-byte header (no index_count) and no index.  It is still accepted, for
ICAO -> IATA only, so a firmware update flashed without a filesystem upload keeps working;
IATA -> ICAO lookups then miss.

A caller supplies the reader that pulls bytes out of the file.
*/

#include <stdint.h>
#include <stddef.h>
#include <string.h>

static constexpr uint8_t kIataTableHeaderLenV1 = 8;
static constexpr uint8_t kIataTableHeaderLenV2 = 10;
static constexpr uint8_t kIataTableIcaoLen     = 4;
static constexpr uint8_t kIataTableMaxIataLen  = 4;    // bounds the stack buffer in the lookups

struct IataTableInfo
{
    uint8_t  version     = 0;
    uint8_t  headerLen   = 0;
    uint8_t  iataLen     = 0;
    uint16_t count       = 0;    // records
    uint16_t indexCount  = 0;    // index entries; 0 = no IATA -> ICAO lookups

    size_t recordLen()   const { return (size_t)kIataTableIcaoLen + iataLen; }
    size_t indexOffset() const { return (size_t)headerLen + (size_t)count * recordLen(); }
    size_t totalBytes()  const { return indexOffset() + (size_t)indexCount * 2; }
    bool   hasReverse()  const { return indexCount > 0; }
};

// Reads len bytes from byte offset `offset` of the file into buf.  False on any failure.
typedef bool (*IataReadFn)(void *ctx, uint32_t offset, uint8_t *buf, size_t len);

// Validates the first kIataTableHeaderLenV2 bytes of the file (a version 1 file has only
// 8 header bytes; the last two are then the start of its first record and are not read as
// header) and extracts the geometry.  The caller then checks the file size against
// info.totalBytes().
inline bool parseIataTableHeader(const uint8_t header[kIataTableHeaderLenV2], IataTableInfo &out)
{
    if (memcmp(header, "FWIA", 4) != 0)
        return false;

    const uint8_t  version = header[4];
    const uint8_t  iataLen = header[5];
    const uint16_t count   = (uint16_t)header[6] | ((uint16_t)header[7] << 8);

    if ((version != 1 && version != 2) ||
        iataLen == 0 || iataLen > kIataTableMaxIataLen || count == 0)
        return false;

    uint16_t indexCount = 0;
    if (version == 2)
    {
        indexCount = (uint16_t)header[8] | ((uint16_t)header[9] << 8);
        if (indexCount > count)
            return false;                       // each index entry names a distinct record
    }

    out.version    = version;
    out.headerLen  = (version == 2) ? kIataTableHeaderLenV2 : kIataTableHeaderLenV1;
    out.iataLen    = iataLen;
    out.count      = count;
    out.indexCount = indexCount;
    return true;
}

// ICAO -> IATA.  `icao` must be exactly 4 characters (any case).  On a hit copies the IATA
// code into out, NUL-terminated, so out must hold at least info.iataLen + 1 bytes.  An
// unreadable table is treated as a miss.
inline bool findIataByIcao(IataReadFn read, void *ctx, const IataTableInfo &info,
                           const char *icao, char *out, size_t outSize)
{
    if (read == nullptr || icao == nullptr || out == nullptr ||
        info.count == 0 || info.iataLen == 0 || info.iataLen > kIataTableMaxIataLen ||
        outSize < (size_t)info.iataLen + 1 ||
        strlen(icao) != kIataTableIcaoLen)
        return false;

    char want[kIataTableIcaoLen];
    for (uint8_t i = 0; i < kIataTableIcaoLen; ++i)
        want[i] = (icao[i] >= 'a' && icao[i] <= 'z') ? (char)(icao[i] - 'a' + 'A') : icao[i];

    const size_t recordLen = info.recordLen();
    uint8_t record[kIataTableIcaoLen + kIataTableMaxIataLen];

    int lo = 0;
    int hi = (int)info.count - 1;
    while (lo <= hi)
    {
        const int mid = lo + (hi - lo) / 2;
        if (!read(ctx, (uint32_t)info.headerLen + (uint32_t)mid * (uint32_t)recordLen,
                  record, recordLen))
            return false;                       // truncated or unreadable: a miss

        const int cmp = memcmp(want, record, kIataTableIcaoLen);
        if (cmp == 0)
        {
            memcpy(out, record + kIataTableIcaoLen, info.iataLen);
            out[info.iataLen] = '\0';           // stored codes are not terminated
            return out[0] != '\0';
        }
        if (cmp < 0) hi = mid - 1;
        else         lo = mid + 1;
    }
    return false;
}

// IATA -> ICAO.  `iata` must be exactly info.iataLen characters (any case).  On a hit
// copies the ICAO code into out, NUL-terminated, so out must hold at least 5 bytes.  A
// table with no index (version 1) misses.
inline bool findIcaoByIata(IataReadFn read, void *ctx, const IataTableInfo &info,
                           const char *iata, char *out, size_t outSize)
{
    if (read == nullptr || iata == nullptr || out == nullptr ||
        !info.hasReverse() || info.iataLen == 0 || info.iataLen > kIataTableMaxIataLen ||
        outSize < (size_t)kIataTableIcaoLen + 1 ||
        strlen(iata) != info.iataLen)
        return false;

    char want[kIataTableMaxIataLen];
    for (uint8_t i = 0; i < info.iataLen; ++i)
        want[i] = (iata[i] >= 'a' && iata[i] <= 'z') ? (char)(iata[i] - 'a' + 'A') : iata[i];

    const size_t   recordLen   = info.recordLen();
    const uint32_t indexOffset = (uint32_t)info.indexOffset();
    uint8_t record[kIataTableIcaoLen + kIataTableMaxIataLen];

    int lo = 0;
    int hi = (int)info.indexCount - 1;
    while (lo <= hi)
    {
        const int mid = lo + (hi - lo) / 2;

        uint8_t entry[2];
        if (!read(ctx, indexOffset + (uint32_t)mid * 2, entry, 2))
            return false;
        const uint16_t rec = (uint16_t)entry[0] | ((uint16_t)entry[1] << 8);
        if (rec >= info.count)
            return false;                       // corrupt index entry: a miss

        if (!read(ctx, (uint32_t)info.headerLen + (uint32_t)rec * (uint32_t)recordLen,
                  record, recordLen))
            return false;

        const int cmp = memcmp(want, record + kIataTableIcaoLen, info.iataLen);
        if (cmp == 0)
        {
            memcpy(out, record, kIataTableIcaoLen);
            out[kIataTableIcaoLen] = '\0';
            return true;
        }
        if (cmp < 0) hi = mid - 1;
        else         lo = mid + 1;
    }
    return false;
}
