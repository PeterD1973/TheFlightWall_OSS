/*
Purpose: Binary search a LittleFS name table (see NameTableStore.h and core/NameTable.h).
Responsibilities:
- Validate the file header and size once at startup and cache the table geometry.
- Resolve key -> name(s) with ~log2(count) seeks per lookup.
- Fail silently on a miss so callers can carry on with what they already have.
*/
#include "adapters/NameTableStore.h"
#include <LittleFS.h>
#include "utils/TelnetLogger.h"

static bool readFromFile(void *ctx, uint32_t offset, uint8_t *buf, size_t len)
{
    File *f = static_cast<File *>(ctx);
    return f->seek(offset) && f->read(buf, len) == (int)len;
}

bool NameTableStore::initialize()
{
    _available = false;

    File f = LittleFS.open(_path, "r");
    if (!f)
    {
        Log.printf("NameTableStore: %s not found — %s disabled. "
                   "Run %s then 'pio run --target uploadfs'.\n", _path, _label, _generator);
        return false;
    }

    uint8_t header[kNameTableHeaderLen];
    NameTableInfo info;
    if (f.read(header, kNameTableHeaderLen) != (int)kNameTableHeaderLen ||
        !parseNameTableHeader(header, _magic, info))
    {
        Log.printf("NameTableStore: %s has a bad header — %s disabled\n", _path, _label);
        f.close();
        return false;
    }

    const size_t expected = nameTableBytes(info);
    if (f.size() != expected)
    {
        Log.printf("NameTableStore: %s size mismatch — got %u bytes, expected %u — %s disabled\n",
                   _path, (unsigned)f.size(), (unsigned)expected, _label);
        f.close();
        return false;
    }
    f.close();

    _info      = info;
    _available = true;
    Log.printf("NameTableStore: %u %s loaded (%u bytes)\n",
               (unsigned)info.count, _label, (unsigned)expected);
    return true;
}

bool NameTableStore::lookup(const String &key, String &name1, String *name2)
{
    name1 = String();
    if (name2)
        *name2 = String();

    if (!_available || key.length() == 0)
        return false;

    File f = LittleFS.open(_path, "r");
    if (!f)
        return false;

    char a[kNameTableMaxNameLen + 1];
    char b[kNameTableMaxNameLen + 1];
    const bool hit = findName(readFromFile, &f, _info, key.c_str(), a, sizeof(a),
                              name2 ? b : nullptr, sizeof(b));
    f.close();

    if (!hit)
        return false;
    name1 = String(a);
    if (name2)
        *name2 = String(b);
    return true;
}
