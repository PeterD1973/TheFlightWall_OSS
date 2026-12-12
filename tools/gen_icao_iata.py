#!/usr/bin/env python3
"""
Generate firmware/data/iata.bin from OurAirports public-domain data.

The table maps ICAO airport codes to IATA codes for OpenSkyRouteFetcher, which
is the one route source that returns ICAO codes where the display wants IATA.
It is read straight off LittleFS by IataCodeStore — see that header for the
file format — so it has to be uploaded to the device separately:

    python tools/gen_icao_iata.py
    pio run --target uploadfs

Usage:
    python tools/gen_icao_iata.py                        # download fresh CSV
    python tools/gen_icao_iata.py --local airports.csv   # use a local copy
    python tools/gen_icao_iata.py --dump                 # print the table as text
"""

import argparse
import csv
import struct
import sys
import urllib.request
from pathlib import Path

CSV_URL = "https://davidmegginson.github.io/ourairports-data/airports.csv"
OUT_PATH = Path(__file__).parent.parent / "firmware" / "data" / "iata.bin"

MAGIC = b"FWIA"
VERSION = 1
ICAO_LEN = 4
IATA_LEN = 3
RECORD_LEN = ICAO_LEN + IATA_LEN
HEADER_LEN = 8


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--local", metavar="FILE",
                        help="Use a local airports.csv instead of downloading")
    parser.add_argument("--dump", action="store_true",
                        help="Print the table as text instead of writing it")
    args = parser.parse_args()

    if args.local:
        with open(args.local, newline="", encoding="utf-8") as f:
            rows = list(csv.DictReader(f))
    else:
        print(f"Downloading {CSV_URL} ...", file=sys.stderr)
        with urllib.request.urlopen(CSV_URL) as resp:
            content = resp.read().decode("utf-8")
        rows = list(csv.DictReader(content.splitlines()))

    pairs = []
    seen = set()
    for row in rows:
        icao = row.get("ident", "").strip().upper()
        iata = row.get("iata_code", "").strip().upper()
        # Strict: 4-char alpha ICAO, 3-char alpha IATA, no duplicates
        if (len(icao) == ICAO_LEN and icao.isalpha() and
                len(iata) == IATA_LEN and iata.isalpha() and
                icao not in seen):
            pairs.append((icao, iata))
            seen.add(icao)

    # Sorted by ICAO so IataCodeStore can binary search the file in place.
    pairs.sort(key=lambda x: x[0])
    n = len(pairs)
    print(f"Found {n} ICAO→IATA pairs", file=sys.stderr)

    if args.dump:
        for icao, iata in pairs:
            print(f"{icao}  {iata}")
        return

    blob = bytearray()
    blob += MAGIC
    blob += struct.pack("<BBH", VERSION, IATA_LEN, n)
    assert len(blob) == HEADER_LEN
    for icao, iata in pairs:
        blob += icao.encode("ascii")
        blob += iata.encode("ascii")
    assert len(blob) == HEADER_LEN + n * RECORD_LEN

    OUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    OUT_PATH.write_bytes(blob)

    print(f"Written {OUT_PATH}", file=sys.stderr)
    print(f"  {n} airports, {len(blob)} bytes "
          f"({len(blob) / 1024:.0f} KB in LittleFS)", file=sys.stderr)


if __name__ == "__main__":
    main()
