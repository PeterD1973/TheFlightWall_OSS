/*
Purpose: Header validation and binary search for the aircraft-owner table.
See OwnerTable.h for the format and the contract.
*/
#include "core/OwnerTable.h"
#include <string.h>

bool parseOwnerHeader(const uint8_t header[kOwnerHeaderLen], OwnerTableInfo &out)
{
    if (memcmp(header, "FWOW", 4) != 0)
        return false;

    const uint8_t  version = header[4];
    const uint8_t  nameLen = header[5];
    const uint16_t count   = (uint16_t)header[6] | ((uint16_t)header[7] << 8);

    if (version != 1 || nameLen == 0 || nameLen > kOwnerMaxNameLen || count == 0)
        return false;

    out.count   = count;
    out.nameLen = nameLen;
    return true;
}

size_t ownerTableBytes(const OwnerTableInfo &info)
{
    return (size_t)kOwnerHeaderLen + (size_t)info.count * (kOwnerAddrLen + info.nameLen);
}

bool findOwner(OwnerReadFn read, void *ctx, const OwnerTableInfo &info,
               uint32_t icao24, char *outName, size_t outSize)
{
    if (read == nullptr || outName == nullptr || outSize < (size_t)info.nameLen + 1 ||
        info.count == 0 || info.nameLen == 0 || info.nameLen > kOwnerMaxNameLen)
        return false;

    const size_t recordLen = (size_t)kOwnerAddrLen + info.nameLen;
    uint8_t record[kOwnerAddrLen + kOwnerMaxNameLen];

    int lo = 0;
    int hi = (int)info.count - 1;
    while (lo <= hi)
    {
        const int mid = lo + (hi - lo) / 2;
        if (!read(ctx, (uint32_t)kOwnerHeaderLen + (uint32_t)mid * (uint32_t)recordLen,
                  record, recordLen))
            return false;                       // truncated or unreadable: a miss

        const uint32_t addr = ((uint32_t)record[0] << 16) |
                              ((uint32_t)record[1] << 8)  |
                               (uint32_t)record[2];
        if (addr == icao24)
        {
            memcpy(outName, record + kOwnerAddrLen, info.nameLen);
            outName[info.nameLen] = '\0';       // stored names are NUL-padded, not terminated
            return outName[0] != '\0';
        }
        if (icao24 < addr) hi = mid - 1;
        else               lo = mid + 1;
    }
    return false;
}
