#pragma once
/*
Purpose: Read a small sorted lookup table of names — header validation and binary
search — with no dependency on Arduino or LittleFS, so it can be tested on a host
compiler against the files the generators actually write.

Used for the airline-name table (/airlines.bin) and the aircraft-type table
(/aircraft.bin).  Both live in LittleFS rather than in the firmware image, as the
airport table does: every byte in the binary is spent twice because OTA needs two
app slots.

File format, written by tools/gen_airline_names.py and tools/gen_aircraft_names.py:

    header:  magic[4] | uint8 version | uint8 key_len | uint8 name1_len
             | uint8 name2_len | uint16 count (LE)                      (10 bytes)
    record:  char key[key_len] (upper-case; space-padded when shorter; no terminator)
             | char name1[name1_len] (NUL-padded, not terminated)
             | char name2[name2_len] (NUL-padded; absent when name2_len is 0)

Records are sorted by (padded) key, byte-wise, and searched in place.  Keys shorter than
key_len are padded with spaces — ICAO aircraft type designators run from 2 to 4 characters
("H47", "B738") — and a lookup key is padded the same way.  A caller supplies the
reader that pulls bytes out of the file.  The airline table has one name (the short
display name); the aircraft table has two (short, then full).
*/

#include <stdint.h>
#include <stddef.h>
#include <string.h>

static constexpr uint8_t kNameTableHeaderLen  = 10;
static constexpr uint8_t kNameTableMaxKeyLen  = 4;
static constexpr uint8_t kNameTableMaxNameLen = 32;   // bounds the stack buffer in findName

struct NameTableInfo
{
    uint16_t count    = 0;
    uint8_t  keyLen   = 0;
    uint8_t  name1Len = 0;
    uint8_t  name2Len = 0;     // 0 = the table has one name per record

    size_t recordLen() const { return (size_t)keyLen + name1Len + name2Len; }
};

// Reads len bytes from byte offset `offset` of the table into buf.  False on any failure.
typedef bool (*NameReadFn)(void *ctx, uint32_t offset, uint8_t *buf, size_t len);

// Validates a header against the table's expected 4-byte magic and extracts the geometry.
inline bool parseNameTableHeader(const uint8_t header[kNameTableHeaderLen],
                                 const char magic[4], NameTableInfo &out)
{
    if (memcmp(header, magic, 4) != 0)
        return false;

    const uint8_t  version  = header[4];
    const uint8_t  keyLen   = header[5];
    const uint8_t  name1Len = header[6];
    const uint8_t  name2Len = header[7];
    const uint16_t count    = (uint16_t)header[8] | ((uint16_t)header[9] << 8);

    if (version != 1 ||
        keyLen == 0 || keyLen > kNameTableMaxKeyLen ||
        name1Len == 0 || name1Len > kNameTableMaxNameLen ||
        name2Len > kNameTableMaxNameLen ||
        count == 0)
        return false;

    out.count    = count;
    out.keyLen   = keyLen;
    out.name1Len = name1Len;
    out.name2Len = name2Len;
    return true;
}

// The exact file size a table of this geometry must have.
inline size_t nameTableBytes(const NameTableInfo &info)
{
    return (size_t)kNameTableHeaderLen + (size_t)info.count * info.recordLen();
}

// Binary searches for `key` (case-insensitive; 1..info.keyLen characters, padded with
// spaces like the stored keys).
// On a hit copies name1 into out1 and, when the table has a second name and out2 is
// given, name2 into out2 — both NUL-terminated, so each buffer must be at least its
// field's length + 1.  An unreadable table is treated as a miss.  Returns true only
// when name1 is non-empty.
inline bool findName(NameReadFn read, void *ctx, const NameTableInfo &info,
                     const char *key, char *out1, size_t out1Size,
                     char *out2 = nullptr, size_t out2Size = 0)
{
    if (read == nullptr || key == nullptr || out1 == nullptr ||
        info.count == 0 || info.keyLen == 0 || info.keyLen > kNameTableMaxKeyLen ||
        info.name1Len == 0 || info.name1Len > kNameTableMaxNameLen ||
        info.name2Len > kNameTableMaxNameLen ||
        out1Size < (size_t)info.name1Len + 1)
        return false;
    if (info.name2Len > 0 && out2 != nullptr && out2Size < (size_t)info.name2Len + 1)
        return false;
    const size_t keyChars = strlen(key);
    if (keyChars == 0 || keyChars > info.keyLen)
        return false;

    char want[kNameTableMaxKeyLen];
    for (uint8_t i = 0; i < info.keyLen; ++i)
    {
        const char c = (i < keyChars) ? key[i] : ' ';
        want[i] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }

    const size_t recordLen = info.recordLen();
    uint8_t record[kNameTableMaxKeyLen + 2 * kNameTableMaxNameLen];

    int lo = 0;
    int hi = (int)info.count - 1;
    while (lo <= hi)
    {
        const int mid = lo + (hi - lo) / 2;
        if (!read(ctx, (uint32_t)kNameTableHeaderLen + (uint32_t)mid * (uint32_t)recordLen,
                  record, recordLen))
            return false;                       // truncated or unreadable: a miss

        const int cmp = memcmp(want, record, info.keyLen);
        if (cmp == 0)
        {
            memcpy(out1, record + info.keyLen, info.name1Len);
            out1[info.name1Len] = '\0';         // stored names are NUL-padded, not terminated
            if (out2 != nullptr && info.name2Len > 0)
            {
                memcpy(out2, record + info.keyLen + info.name1Len, info.name2Len);
                out2[info.name2Len] = '\0';
            }
            else if (out2 != nullptr && out2Size > 0)
            {
                out2[0] = '\0';
            }
            return out1[0] != '\0';
        }
        if (cmp < 0) hi = mid - 1;
        else         lo = mid + 1;
    }
    return false;
}
