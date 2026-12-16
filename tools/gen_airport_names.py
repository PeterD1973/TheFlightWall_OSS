#!/usr/bin/env python3
"""
Generate firmware/data/airports.bin from OurAirports public-domain data.

The file is a sorted, fixed-record table of ICAO -> short display name and position, binary
searched on-device by AirportNameStore.  The position lets the firmware check a route
against where the aircraft actually is (firmware/core/RoutePlausibility.h).  It lives in LittleFS rather than
PROGMEM: at ~93 KB it would not fit in the 1.25 MB app partition, and keeping
it out of the binary leaves the OTA slot viable (both app slots must hold the
firmware, so every byte in the binary costs twice).

Only airports with scheduled service are included.  FlightDataFetcher already
discards non-commercial callsigns, so unscheduled fields can never reach the
display.  That halves the table.

Usage:
    python tools/gen_airport_names.py                        # download fresh CSV
    python tools/gen_airport_names.py --local airports.csv   # use a local copy
    python tools/gen_airport_names.py --dump                 # print the table as text

Afterwards:
    pio run --target uploadfs        # push LittleFS (logos + airports.bin)
"""

import argparse
import csv
import re
import struct
import sys
import unicodedata
import urllib.request
from pathlib import Path

CSV_URL = "https://davidmegginson.github.io/ourairports-data/airports.csv"
OUT_PATH = Path(__file__).parent.parent / "firmware" / "data" / "airports.bin"

MAGIC = b"FWAP"
VERSION = 2            # 2 added the position after each name
NAME_LEN = 20          # the full-width display line is 20 chars at size-1
ICAO_LEN = 4
POSITION_LEN = 4       # int16 latitude, int16 longitude, little-endian, in 0.01 degrees (~1 km)
RECORD_LEN = ICAO_LEN + NAME_LEN + POSITION_LEN
HEADER_LEN = 8

# Characters unicodedata cannot decompose into ASCII.  The Adafruit GFX built-in
# font only has glyphs 32-127, so anything outside that range must be folded or
# it renders as garbage on the panel.
TRANSLITERATE = {
    "ß": "ss", "æ": "ae", "Æ": "AE", "ø": "o", "Ø": "O",
    "đ": "d",  "Đ": "D",  "ł": "l",  "Ł": "L", "ð": "d",
    "Þ": "Th", "þ": "th", "œ": "oe", "Œ": "OE",
    "–": "-",  "—": "-",  "‘": "'",  "’": "'",
    "“": '"',  "”": '"',  "·": "-",
}

# Words that carry no information on a 20-character line.  "London Heathrow
# Airport" and "Amsterdam Airport Schiphol" both reduce to something useful.
NOISE = re.compile(
    r"\b(international|intl|regional|municipal|metropolitan|airport|airfield"
    r"|aerodrome|airbase|air\s+base|air\s+force\s+base|field|airstrip)\b",
    re.IGNORECASE,
)


def ascii_fold(text):
    """Reduce to printable ASCII: transliterate, strip combining marks, drop the rest."""
    text = "".join(TRANSLITERATE.get(c, c) for c in text)
    text = "".join(c for c in unicodedata.normalize("NFKD", text)
                   if not unicodedata.combining(c))
    text = "".join(c if 32 <= ord(c) <= 126 else " " for c in text)
    return re.sub(r"\s+", " ", text).strip()


def strip_noise(name):
    """Remove uninformative words, repeatedly — "X International Airport" -> "X"."""
    folded = ascii_fold(name)
    current, previous = folded, None
    while previous != current:
        previous = current
        current = re.sub(r"\s+", " ", NOISE.sub(" ", current)).strip(" -,/")
    return current or folded


def shorten(name, municipality):
    """
    Pick the best <=NAME_LEN display string, and say which rule produced it.

    Preference order matters: the stripped name is kept wherever it fits, because
    the municipality alone cannot distinguish Heathrow from Gatwick (both
    "London") or Charles de Gaulle from Orly (both "Paris").  The municipality is
    the fallback only for names too long to show, where "Atlanta" beats a
    truncated "Hartsfield Jackson".
    """
    stripped = strip_noise(name)
    if len(stripped) <= NAME_LEN:
        return stripped, "name"

    # "Paris (Roissy-en-France, Val-d'Oise)" -> "Paris"
    muni = re.sub(r"\s*\(.*?\)\s*", "", ascii_fold(municipality)).strip()
    if muni and len(muni) <= NAME_LEN:
        return muni, "municipality"

    # Many long names are "<place>/<suburb>-<dignitary>"; the leading segment is the place.
    for separator in ("/", " - ", "-", ","):
        if separator in stripped:
            head = stripped.split(separator)[0].strip()
            if head and len(head) <= NAME_LEN:
                return head, "segment"

    words = stripped.split()
    while len(words) > 1 and len(" ".join(words)) > NAME_LEN:
        words.pop()
    result = " ".join(words)
    if len(result) <= NAME_LEN:
        return result, "words"
    return result[:NAME_LEN].rstrip(), "truncated"


def load_extras():
    """ICAO codes from tools/data/airport_extras.csv: airports wanted although unscheduled."""
    path = Path(__file__).parent / "data" / "airport_extras.csv"
    if not path.exists():
        return set()
    with open(path, encoding="utf-8", newline="") as handle:
        lines = [ln for ln in handle if ln.strip() and not ln.lstrip().startswith("#")]
    return {(row.get("icao") or "").strip().upper() for row in csv.DictReader(lines)} - {""}


def select(rows, extras=frozenset()):
    """
    Airports with a 4-letter alpha ICAO, deduplicated, sorted: those with scheduled service,
    plus any named in the extras file.
    """
    entries, seen = [], set()
    for row in rows:
        icao = row.get("ident", "").strip().upper()
        if len(icao) != ICAO_LEN or not icao.isalpha() or icao in seen:
            continue
        if row.get("scheduled_service", "").strip() != "yes" and icao not in extras:
            continue
        name, rule = shorten(row.get("name", ""), row.get("municipality", ""))
        if not name:
            continue
        try:
            lat = int(round(float(row["latitude_deg"]) * 100))
            lon = int(round(float(row["longitude_deg"]) * 100))
        except (KeyError, ValueError):
            continue
        if not (-9000 <= lat <= 9000 and -18000 <= lon <= 18000):
            continue
        entries.append((icao, name, rule, lat, lon))
        seen.add(icao)
    entries.sort(key=lambda e: e[0])
    return entries


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--local", metavar="FILE",
                        help="Use a local airports.csv instead of downloading")
    parser.add_argument("--dump", action="store_true",
                        help="Print every ICAO -> name pair instead of writing the file")
    args = parser.parse_args()

    if args.local:
        with open(args.local, newline="", encoding="utf-8") as handle:
            rows = list(csv.DictReader(handle))
    else:
        print(f"Downloading {CSV_URL} ...", file=sys.stderr)
        with urllib.request.urlopen(CSV_URL) as response:
            content = response.read().decode("utf-8")
        rows = list(csv.DictReader(content.splitlines()))

    extras = load_extras()
    entries = select(rows, extras)
    missing = sorted(extras - {e[0] for e in entries})
    if missing:
        print(f"WARNING: not found in the airport data, so not included: {', '.join(missing)}",
              file=sys.stderr)
    if not entries:
        sys.exit("No airports selected — is the CSV in the expected format?")

    if args.dump:
        for icao, name, rule, lat, lon in entries:
            print(f"{icao}  {name:<{NAME_LEN}}  [{rule}]  {lat / 100:.2f},{lon / 100:.2f}")
        return

    blob = bytearray()
    blob += MAGIC
    blob += struct.pack("<BBH", VERSION, NAME_LEN, len(entries))
    assert len(blob) == HEADER_LEN
    for icao, name, _, lat, lon in entries:
        blob += icao.encode("ascii")
        blob += name.encode("ascii").ljust(NAME_LEN, b"\0")
        blob += struct.pack("<hh", lat, lon)

    OUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    OUT_PATH.write_bytes(blob)

    rules = {}
    for _, _, rule, _, _ in entries:
        rules[rule] = rules.get(rule, 0) + 1
    average = sum(len(name) for _, name, _, _, _ in entries) / len(entries)

    print(f"Written {OUT_PATH}", file=sys.stderr)
    print(f"  {len(entries)} airports, {len(blob)} bytes "
          f"({len(blob) / 1024:.0f} KB in LittleFS)", file=sys.stderr)
    print(f"  average name {average:.1f} chars; by rule: "
          + ", ".join(f"{k}={v}" for k, v in sorted(rules.items())), file=sys.stderr)
    if rules.get("truncated"):
        print(f"  WARNING: {rules['truncated']} names hard-truncated at {NAME_LEN} chars",
              file=sys.stderr)


if __name__ == "__main__":
    main()
