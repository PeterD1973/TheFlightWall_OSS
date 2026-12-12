/*
Purpose: Binary search the LittleFS aircraft-owner table (see OwnerStore.h).
Responsibilities:
- Validate the file header once at startup and cache the table geometry.
- Resolve ICAO24 -> owner name with ~log2(count) seeks per lookup.
- Fail silently on a miss so callers can carry on with no owner.
*/
#include "adapters/OwnerStore.h"
#include <LittleFS.h>
#include "core/AircraftClassifier.h"   // parseIcao24
#include "core/OwnerTable.h"
#include "utils/TelnetLogger.h"

static constexpr const char *kPath = "/owners.bin";

static bool readFromFile(void *ctx, uint32_t offset, uint8_t *buf, size_t len)
{
    File *f = static_cast<File *>(ctx);
    return f->seek(offset) && f->read(buf, len) == (int)len;
}

bool OwnerStore::initialize()
{
    _available = false;

    File f = LittleFS.open(kPath, "r");
    if (!f)
    {
        // Not an error: the table is optional and generated per user.
        Log.printf("OwnerStore: %s not found — aircraft owners disabled. "
                   "Run tools/gen_celeb_owners.py then 'pio run --target uploadfs'.\n", kPath);
        return false;
    }

    uint8_t header[kOwnerHeaderLen];
    OwnerTableInfo info;
    if (f.read(header, kOwnerHeaderLen) != (int)kOwnerHeaderLen ||
        !parseOwnerHeader(header, info))
    {
        Log.printf("OwnerStore: %s has a bad header — aircraft owners disabled\n", kPath);
        f.close();
        return false;
    }

    const size_t expected = ownerTableBytes(info);
    if (f.size() != expected)
    {
        Log.printf("OwnerStore: size mismatch — got %u bytes, expected %u "
                   "— aircraft owners disabled\n", (unsigned)f.size(), (unsigned)expected);
        f.close();
        return false;
    }
    f.close();

    _count     = info.count;
    _nameLen   = info.nameLen;
    _available = true;

    Log.printf("OwnerStore: %u aircraft owners loaded (%u bytes)\n",
               _count, (unsigned)expected);
    return true;
}

bool OwnerStore::getOwner(const String &icao24Hex, String &outOwner)
{
    outOwner = String();

    uint32_t address;
    if (!_available || !parseIcao24(icao24Hex.c_str(), address))
        return false;

    File f = LittleFS.open(kPath, "r");
    if (!f)
        return false;

    OwnerTableInfo info;
    info.count   = _count;
    info.nameLen = _nameLen;

    char name[kOwnerMaxNameLen + 1];
    const bool hit = findOwner(readFromFile, &f, info, address, name, sizeof(name));
    f.close();

    if (hit)
        outOwner = String(name);
    return hit;
}
