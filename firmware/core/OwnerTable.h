#pragma once
/*
Purpose: Read the aircraft-owner table (/owners.bin) — header validation and the
binary search — with no dependency on Arduino or LittleFS, so it can be tested on
a host compiler against the file the generator actually writes.

File format, written by tools/gen_celeb_owners.py:

    header:  "FWOW" | uint8 version | uint8 name_len | uint16 count (LE)
    record:  uint8 addr[3] (24-bit ICAO address, big-endian)
             | char name[name_len] (NUL-padded, not terminated)

Records are sorted by address and searched in place.  OwnerStore supplies the
reader that pulls bytes out of LittleFS.
*/

#include <stdint.h>
#include <stddef.h>

static constexpr uint8_t kOwnerHeaderLen  = 8;
static constexpr uint8_t kOwnerAddrLen    = 3;
static constexpr uint8_t kOwnerMaxNameLen = 32;   // bounds the stack buffer in findOwner

struct OwnerTableInfo
{
    uint16_t count   = 0;
    uint8_t  nameLen = 0;
};

// Reads len bytes from byte offset `offset` of the table into buf.  False on any failure.
typedef bool (*OwnerReadFn)(void *ctx, uint32_t offset, uint8_t *buf, size_t len);

// Validates an 8-byte header and extracts the geometry.
bool parseOwnerHeader(const uint8_t header[kOwnerHeaderLen], OwnerTableInfo &out);

// The exact file size a table of this geometry must have.
size_t ownerTableBytes(const OwnerTableInfo &info);

// Binary searches for icao24.  On a hit copies the name into outName (NUL-terminated;
// outSize must be at least info.nameLen + 1) and returns true.  An unreadable table
// is treated as a miss.
bool findOwner(OwnerReadFn read, void *ctx, const OwnerTableInfo &info,
               uint32_t icao24, char *outName, size_t outSize);
