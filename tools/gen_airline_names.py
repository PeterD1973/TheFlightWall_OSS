#!/usr/bin/env python3
"""
Generate firmware/data/airlines.bin from tools/data/airline_names.csv.

The file is a sorted, fixed-record table of ICAO airline designator -> short display name,
binary searched on-device by AirlineNameStore (see firmware/core/NameTable.h for the
layout).  It lives in LittleFS rather than in the firmware image for the same reason
airports.bin does: every byte in the binary is spent twice, because OTA needs two app slots.

Names are curated by hand in the CSV; this script only validates and packs them, so it
needs no network.  It checks that:
  - each ICAO code is 3 letters or digits, and appears once;
  - each name is plain ASCII (the panel's font only has glyphs 32-126);
  - no name is over 20 characters (the field width) — that is an error;
  - names over 15 characters are listed: 15 is the text column beside a logo, so a longer
    name is cut off there with "..." — that is a warning;
  - every airline that has a logo in firmware/data/logos has a name.

Usage:
    python tools/gen_airline_names.py             # write firmware/data/airlines.bin
    python tools/gen_airline_names.py --dump      # print the table instead
    python tools/gen_airline_names.py --strict    # also fail on warnings

Afterwards:
    pio run --target uploadfs        # push LittleFS (logos + the name tables)
"""

import argparse
import re
import sys

import name_tables as nt

CSV_PATH = nt.DATA_CSV_DIR / "airline_names.csv"
OUT_PATH = nt.FIRMWARE_DATA / "airlines.bin"

MAGIC = b"FWAL"
KEY_LEN = 3
NAME_LEN = 20          # field width on disk
FIT = 15               # the text column beside a logo


def load():
    errors, warnings, entries, seen = [], [], [], set()
    for line, row in enumerate(nt.read_csv(CSV_PATH), start=1):
        icao = (row.get("icao") or "").strip().upper()
        name = (row.get("name") or "").strip()
        where = f"row {line} ({icao or '?'})"
        if not re.fullmatch(r"[A-Z0-9]{3}", icao):
            errors.append(f"{where}: ICAO code must be 3 letters or digits")
            continue
        if icao in seen:
            errors.append(f"{where}: duplicate code")
            continue
        seen.add(icao)
        if not name:
            errors.append(f"{where}: no name")
            continue
        if nt.ascii_fold(name) != name:
            errors.append(f"{where}: {name!r} has characters the panel font cannot draw "
                          f"(try {nt.ascii_fold(name)!r})")
            continue
        if len(name) > NAME_LEN:
            errors.append(f"{where}: {name!r} is {len(name)} characters, over the {NAME_LEN} limit")
            continue
        if len(name) > FIT:
            warnings.append(f"{where}: {name!r} is {len(name)} characters; "
                            f"beside a logo only {FIT} show")
        entries.append((icao, name, ""))

    logos = set(nt.logo_icaos())
    named = {e[0] for e in entries}
    for icao in sorted(logos - named):
        warnings.append(f"{icao}: has a logo but no name in {CSV_PATH.name} "
                        f"(run tools/seed_name_tables.py airlines)")
    return entries, errors, warnings


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dump", action="store_true",
                        help="Print every ICAO -> name pair instead of writing the file")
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
        for icao, name, _ in sorted(entries):
            print(f"{icao}  {name}")
        return

    size = nt.write_table(OUT_PATH, MAGIC, KEY_LEN, NAME_LEN, 0, entries)
    print(f"Wrote {OUT_PATH} — {len(entries)} airlines, {size} bytes", file=sys.stderr)


if __name__ == "__main__":
    main()
