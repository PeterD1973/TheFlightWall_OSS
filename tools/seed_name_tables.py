#!/usr/bin/env python3
"""
Propose the curated name tables, for a human to review and edit.

    python tools/seed_name_tables.py airlines     # tools/data/airline_names.csv
    python tools/seed_name_tables.py aircraft     # tools/data/aircraft_names.csv

airlines  One row for every airline that has a logo in firmware/data/logos.  The name is
          proposed from adsbdb.com's airline name (kept as the adsbdb_name column for
          reference) by dropping noise words only as far as needed to fit the panel.
          The result is a starting point, not an answer: it makes bad names too
          ("Scandinavian Airlines System" -> "Scandinavian"), and the rows it prints
          under REVIEW are the ones to read.  Edit the CSV by hand afterwards.

aircraft  One row per ICAO type in OpenFlights' planes.dat, with a short name made by
          stripping the manufacturer.  Also a starting point.

Existing rows are never changed, so curated work is safe.  Re-run after adding a logo to
append just the new airline.  --force starts again from scratch.

Network is used here only; gen_airline_names.py and gen_aircraft_names.py read the CSVs.

The aircraft data comes from OpenFlights (https://openflights.org/data.php), which is made
available under the Open Database Licence with rights in individual contents under the
Database Contents Licence.  Anything derived from it must credit OpenFlights and be shared
under the same licence; the CSV and the generated table carry that notice.
"""

import argparse
import csv
import io
import json
import re
import sys
import time

import name_tables as nt

ADSBDB_AIRLINE = "https://api.adsbdb.com/v0/airline/{}"
PLANES_URL = "https://raw.githubusercontent.com/jpatokal/openflights/master/data/planes.dat"

AIRLINES_CSV = nt.DATA_CSV_DIR / "airline_names.csv"
AIRCRAFT_CSV = nt.DATA_CSV_DIR / "aircraft_names.csv"

AIRLINE_FIT = 15        # the text column beside a logo; see gen_airline_names.py

AIRLINES_HEADER = [
    "# Curated short airline names, shown on the panel and the web page.",
    "#",
    "# icao         3-character ICAO airline designator; every logo in firmware/data/logos should have a row",
    f"# name         what is displayed: aim for {AIRLINE_FIT} characters or fewer so it fits beside a logo",
    "# adsbdb_name  adsbdb.com's name, for reference only; the generator ignores it",
    "#",
    "# Edit freely.  tools/seed_name_tables.py airlines appends rows for new logos and never",
    "# changes a row that is already here.  Regenerate with tools/gen_airline_names.py.",
]

AIRCRAFT_HEADER = [
    "# Curated aircraft type names, shown on the panel and the web page.",
    "#",
    "# icao   2-4 character ICAO aircraft type designator, as broadcast by the aircraft",
    "# short  name for tight spaces ('A320neo'); aim for 14 characters or fewer",
    "# full   name when there is room ('Airbus A320neo'); 28 characters at most",
    "#",
    "# Derived in part from OpenFlights planes.dat (https://openflights.org/data.php), which is",
    "# available under the Open Database Licence (ODbL) and the Database Contents Licence.",
    "# This file is a derived database: it credits OpenFlights and is shared under the ODbL.",
    "# Rows added or reworded by hand are the maintainers' own work.",
    "#",
    "# tools/seed_name_tables.py aircraft appends types it does not have yet and never changes",
    "# a row that is already here.  Regenerate with tools/gen_aircraft_names.py.",
]

# ── airlines ────────────────────────────────────────────────────────────────

# Dropped first: legal form, which says nothing to a person looking up at an aircraft.
LEGAL = re.compile(
    r"\b(limited|ltd|inc|incorporated|plc|llc|gmbh|ag|s\.?a\.?|s\.?a\.?s\.?|a\.?s\.?|n\.?v\.?|"
    r"oy|ab|company|co|aoc|corporation|corp|pty)\b\.?", re.I)
# Dropped only if the name still does not fit.
BULKY = [
    re.compile(r"\binternational\b", re.I),
    re.compile(r"\bair\s*lines?\b|\bairlines?\b|\bairways\b", re.I),
    re.compile(r"\baviation\b|\baerolineas\b|\blinhas\b|\baereas\b|\baeronautica\b", re.I),
]


def propose_airline_name(name):
    """The shortest-needed form of an airline's name, in order of how little each cut costs."""
    folded = nt.ascii_fold(name)

    def tidy(s):
        return re.sub(r"\s+", " ", s).strip(" -,./")

    current = tidy(LEGAL.sub(" ", folded)) or folded
    if len(current) <= AIRLINE_FIT:
        return current
    for rule in BULKY:
        trimmed = tidy(rule.sub(" ", current))
        if trimmed:
            current = trimmed
        if len(current) <= AIRLINE_FIT:
            break
    return current


def adsbdb_airline_name(icao):
    try:
        body = nt.fetch(ADSBDB_AIRLINE.format(icao), timeout=15)
    except RuntimeError:
        return None          # 404 (unknown airline) and network trouble look the same here
    response = json.loads(body).get("response")
    if isinstance(response, list) and response:
        return response[0].get("name")
    return None


def seed_airlines(force):
    existing = {}
    if AIRLINES_CSV.exists() and not force:
        existing = {r["icao"].strip().upper(): r for r in nt.read_csv(AIRLINES_CSV)}

    logos = nt.logo_icaos()
    todo = [i for i in logos if i not in existing]
    print(f"{len(logos)} logos; {len(existing)} airlines already curated; "
          f"proposing {len(todo)}", file=sys.stderr)

    rows = dict(existing)
    review, missing = [], []
    for n, icao in enumerate(todo, 1):
        source = adsbdb_airline_name(icao)
        time.sleep(0.08)                         # be polite to a free API
        if source is None:
            missing.append(icao)
            rows[icao] = {"icao": icao, "name": "", "adsbdb_name": ""}
            continue
        name = propose_airline_name(source)
        rows[icao] = {"icao": icao, "name": name, "adsbdb_name": source}
        if len(name) > AIRLINE_FIT or name != source:
            review.append((icao, source, name))

    write_airlines(rows)
    print(f"\nwrote {AIRLINES_CSV}", file=sys.stderr)
    if missing:
        print(f"\nNO adsbdb NAME — fill in by hand: {', '.join(missing)}")
    if review:
        print(f"\nREVIEW — {len(review)} proposals differ from adsbdb's name (or are over "
              f"{AIRLINE_FIT} characters):")
        for icao, source, name in sorted(review, key=lambda r: -len(r[2])):
            flag = "  <-- too long" if len(name) > AIRLINE_FIT else ""
            print(f"  {icao}  {source!r:48} -> {name!r}{flag}")


def write_airlines(rows):
    with open(AIRLINES_CSV, "w", encoding="utf-8", newline="") as f:
        f.write("\n".join(AIRLINES_HEADER) + "\n")
        w = csv.DictWriter(f, fieldnames=["icao", "name", "adsbdb_name"], lineterminator="\n")
        w.writeheader()
        for icao in sorted(rows):
            w.writerow({k: rows[icao].get(k, "") for k in ("icao", "name", "adsbdb_name")})


# ── aircraft ────────────────────────────────────────────────────────────────

# Manufacturers whose name is dropped to make the short form.  Longest first, so
# "McDonnell Douglas" is tried before "Douglas".
MAKERS = [
    "Aerospatiale/Alenia", "Aerospatiale (Sud Aviation)", "Aerospatiale (Nord)", "Aerospatiale",
    "McDonnell Douglas", "British Aerospace", "De Havilland Canada", "De Havilland",
    "Bombardier", "Canadair", "Embraer", "Airbus", "Boeing", "Fokker", "Douglas", "Lockheed",
    "Antonov", "Ilyushin", "Tupolev", "Yakovlev", "Saab", "Avro", "BAe", "Dornier",
    "Beechcraft", "Cessna", "Piper", "Gulfstream", "Dassault", "Learjet", "ATR", "Sukhoi",
    "Mitsubishi", "Comac", "Shorts", "Short", "Britten-Norman", "Pilatus", "Cirrus",
]


def short_aircraft_name(full):
    for maker in sorted(MAKERS, key=len, reverse=True):
        if full.lower().startswith(maker.lower() + " "):
            rest = full[len(maker):].strip()
            if rest:
                return rest
    return full


def seed_aircraft(force):
    existing = {}
    if AIRCRAFT_CSV.exists() and not force:
        existing = {r["icao"].strip().upper(): r for r in nt.read_csv(AIRCRAFT_CSV)}

    text = nt.fetch(PLANES_URL)
    rows = dict(existing)
    added, review = 0, []
    for rec in csv.reader(io.StringIO(text)):
        if len(rec) < 3:
            continue
        full = nt.ascii_fold(rec[0])
        icao = rec[2].strip().upper()
        if not re.fullmatch(r"[A-Z0-9]{2,4}", icao) or icao in rows:
            continue
        short = short_aircraft_name(full)
        rows[icao] = {"icao": icao, "short": short, "full": full}
        added += 1
        if len(short) > 14 or len(full) > 28 or short == full:
            review.append((icao, short, full))

    with open(AIRCRAFT_CSV, "w", encoding="utf-8", newline="") as f:
        f.write("\n".join(AIRCRAFT_HEADER) + "\n")
        w = csv.DictWriter(f, fieldnames=["icao", "short", "full"], lineterminator="\n")
        w.writeheader()
        for icao in sorted(rows):
            w.writerow({k: rows[icao][k] for k in ("icao", "short", "full")})

    print(f"added {added} types ({len(existing)} already curated) -> {AIRCRAFT_CSV}", file=sys.stderr)
    if review:
        print(f"\nREVIEW — {len(review)} proposals too long, or with nothing stripped:")
        for icao, short, full in review:
            print(f"  {icao}  short={short!r:30} full={full!r}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("table", choices=("airlines", "aircraft"))
    p.add_argument("--force", action="store_true",
                   help="discard existing rows and start again (loses hand edits!)")
    args = p.parse_args()
    nt.DATA_CSV_DIR.mkdir(parents=True, exist_ok=True)
    (seed_airlines if args.table == "airlines" else seed_aircraft)(args.force)


if __name__ == "__main__":
    main()
