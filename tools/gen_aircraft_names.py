#!/usr/bin/env python3
"""
Generate firmware/data/aircraft.bin from tools/data/aircraft_names.csv.

The file is a sorted, fixed-record table of ICAO aircraft type designator -> short name and
full name, binary searched on-device by AircraftTypeStore (see firmware/core/NameTable.h
for the layout).  The short form ("A320neo") is for tight spaces, the full form
("Airbus A320neo") for when there is room.  It lives in LittleFS rather than in the firmware
image, as airports.bin does.

The CSV is curated by hand (seeded from OpenFlights; see its header for the licence), and
this script only validates and packs it, so it needs no network.  It checks that:
  - each type code is 2 to 4 letters or digits, and appears once;
  - names are plain ASCII (the panel's font only has glyphs 32-126);
  - a short name is at most 16 characters and a full name at most 28 — errors;
  - short names over 14 characters are listed — a warning: that is about as much as the
    narrowest line can show.

Usage:
    python tools/gen_aircraft_names.py             # write firmware/data/aircraft.bin
    python tools/gen_aircraft_names.py --dump      # print the table instead
    python tools/gen_aircraft_names.py --strict    # also fail on warnings

Afterwards:
    pio run --target uploadfs        # push LittleFS (logos + the name tables)
"""

import argparse
import re
import sys

import name_tables as nt

CSV_PATH = nt.DATA_CSV_DIR / "aircraft_names.csv"
OUT_PATH = nt.FIRMWARE_DATA / "aircraft.bin"

MAGIC = b"FWAC"
KEY_LEN = 4
SHORT_LEN = 16         # field widths on disk
FULL_LEN = 28
SHORT_FIT = 14


def load():
    errors, warnings, entries, seen = [], [], [], set()
    for line, row in enumerate(nt.read_csv(CSV_PATH), start=1):
        code = (row.get("icao") or "").strip().upper()
        short = (row.get("short") or "").strip()
        full = (row.get("full") or "").strip()
        where = f"row {line} ({code or '?'})"
        if not re.fullmatch(r"[A-Z0-9]{2,4}", code):
            errors.append(f"{where}: type code must be 2 to 4 letters or digits")
            continue
        if code in seen:
            errors.append(f"{where}: duplicate code")
            continue
        seen.add(code)
        if not short or not full:
            errors.append(f"{where}: needs both a short and a full name")
            continue
        bad = [n for n in (short, full) if nt.ascii_fold(n) != n]
        if bad:
            errors.append(f"{where}: {bad[0]!r} has characters the panel font cannot draw "
                          f"(try {nt.ascii_fold(bad[0])!r})")
            continue
        if len(short) > SHORT_LEN or len(full) > FULL_LEN:
            errors.append(f"{where}: {short!r} / {full!r} exceed the {SHORT_LEN}/{FULL_LEN} "
                          f"character limits")
            continue
        if len(short) > SHORT_FIT:
            warnings.append(f"{where}: short name {short!r} is {len(short)} characters")
        entries.append((code, short, full))
    return entries, errors, warnings


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dump", action="store_true",
                        help="Print every code -> names row instead of writing the file")
    parser.add_argument("--strict", action="store_true", help="Treat warnings as errors")
    args = parser.parse_args()

    entries, errors, warnings = load()
    for w in warnings:
        print(f"warning: {w}", file=sys.stderr)
    for e in errors:
        print(f"error: {e}", file=sys.stderr)
    if errors or (args.strict and warnings):
        sys.exit(1)

    if args.dump:
        for code, short, full in sorted(entries):
            print(f"{code}  {short:16} {full}")
        return

    size = nt.write_table(OUT_PATH, MAGIC, KEY_LEN, SHORT_LEN, FULL_LEN, entries)
    print(f"Wrote {OUT_PATH} — {len(entries)} aircraft types, {size} bytes", file=sys.stderr)


if __name__ == "__main__":
    main()
