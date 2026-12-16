#!/usr/bin/env python3
"""
Generate firmware/data/iata.bin from OurAirports public-domain data.

The table converts airport codes in both directions:

  ICAO -> IATA  served the OpenSky route lookup, which is gone; kept because the table is
                symmetric and the reader supports both directions.
  IATA -> ICAO  for Flightradar24, whose feed carries IATA codes while the airport name
                and position tables (airports.bin) are keyed by ICAO.

The records are sorted by ICAO.  Appended after them is an index of 2-byte record numbers
sorted by IATA, so the reverse lookup needs no second copy of the table.  It is read
straight off LittleFS by IataCodeStore — see core/IataTable.h for the file format — so it
has to be uploaded to the device separately:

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
VERSION = 2            # 2 appended the IATA-sorted index after the records
ICAO_LEN = 4
IATA_LEN = 3
RECORD_LEN = ICAO_LEN + IATA_LEN
HEADER_LEN = 10
INDEX_ENTRY_LEN = 2


def build_index(pairs):
    """Record numbers (positions in `pairs`, which is sorted by ICAO) ordered by IATA code.

    An IATA code names one airport, so each code gets one entry.  If the source data gives
    the same code to two airports the winner is the one with scheduled service, then the
    lower ICAO code; the loser keeps its record (ICAO -> IATA still works) but is not
    reachable from its IATA code.  Never happens in the current data, but a data update
    could introduce it, and the lookup must not depend on which of two it finds.
    """
    best = {}                                   # iata -> record number
    for rec, (icao, iata, scheduled) in enumerate(pairs):
        cur = best.get(iata)
        if cur is None:
            best[iata] = rec
            continue
        c_icao, _, c_sched = pairs[cur]
        winner, loser = (rec, cur) if (scheduled and not c_sched) else (cur, rec)
        print(f"Warning: IATA {iata} is claimed by {c_icao} and {icao}; "
              f"indexing {pairs[winner][0]}", file=sys.stderr)
        best[iata] = winner
    assert len(pairs) < 0x10000, "record numbers no longer fit in 16 bits"
    return [best[iata] for iata in sorted(best)]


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

    # (icao, iata, scheduled) — scheduled breaks a tie if two airports claim one IATA code.
    pairs = []
    seen = set()
    for row in rows:
        icao = row.get("ident", "").strip().upper()
        iata = row.get("iata_code", "").strip().upper()
        # Strict: 4-char alpha ICAO, 3-char alpha IATA, no duplicate ICAO
        if (len(icao) == ICAO_LEN and icao.isalpha() and
                len(iata) == IATA_LEN and iata.isalpha() and
                icao not in seen):
            scheduled = row.get("scheduled_service", "").strip() == "yes"
            pairs.append((icao, iata, scheduled))
            seen.add(icao)

    # Sorted by ICAO so IataCodeStore can binary search the records in place.
    pairs.sort(key=lambda x: x[0])
    n = len(pairs)
    print(f"Found {n} ICAO→IATA pairs", file=sys.stderr)

    index = build_index(pairs)
    print(f"IATA index: {len(index)} codes", file=sys.stderr)

    if args.dump:
        for icao, iata, _ in pairs:
            print(f"{icao}  {iata}")
        return

    blob = bytearray()
    blob += MAGIC
    blob += struct.pack("<BBHH", VERSION, IATA_LEN, n, len(index))
    assert len(blob) == HEADER_LEN
    for icao, iata, _ in pairs:
        blob += icao.encode("ascii")
        blob += iata.encode("ascii")
    assert len(blob) == HEADER_LEN + n * RECORD_LEN
    for rec in index:
        blob += struct.pack("<H", rec)
    assert len(blob) == HEADER_LEN + n * RECORD_LEN + len(index) * INDEX_ENTRY_LEN

    OUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    OUT_PATH.write_bytes(blob)

    print(f"Written {OUT_PATH}", file=sys.stderr)
    print(f"  {n} airports, {len(index)} in the IATA index, {len(blob)} bytes "
          f"({len(blob) / 1024:.0f} KB in LittleFS)", file=sys.stderr)


if __name__ == "__main__":
    main()
