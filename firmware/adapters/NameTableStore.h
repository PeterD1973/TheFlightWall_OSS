#pragma once
/*
Purpose: A name table in LittleFS, looked up by key — the device side of
core/NameTable.h.  AirlineNameStore and AircraftTypeStore are thin wrappers that give
it a path, a magic number and a domain-specific lookup.

The tables are generated at build time by tools/gen_airline_names.py and
tools/gen_aircraft_names.py and uploaded with 'pio run --target uploadfs'.  A missing or
malformed table is not an error: lookups simply miss, and callers fall back to whatever
they had before (an adsbdb airline name, or the bare ICAO type code).
*/

#include <Arduino.h>
#include "core/NameTable.h"

class NameTableStore
{
public:
    // label is for the log ("airline names"), generator is the tool that makes the file.
    NameTableStore(const char *path, const char *magic, const char *label, const char *generator)
        : _path(path), _magic(magic), _label(label), _generator(generator) {}

    // Validates the table header.  LittleFS must already be mounted — call after
    // LocalLogoStore::initialize().  Returns false when the file is missing or malformed,
    // after which lookups miss silently.
    bool initialize();

    bool available() const { return _available; }

protected:
    // Binary searches the table.  Returns true and fills name1 (and name2, when the table
    // has a second name and the pointer is given) on a hit.  Both are cleared on a miss.
    bool lookup(const String &key, String &name1, String *name2 = nullptr);

private:
    const char    *_path;
    const char    *_magic;
    const char    *_label;
    const char    *_generator;
    bool           _available = false;
    NameTableInfo  _info;
};
