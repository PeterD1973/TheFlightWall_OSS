"""
Shared helpers for the name-table tools:

    seed_name_tables.py     proposes the curated CSVs (network)
    gen_airline_names.py    tools/data/airline_names.csv  -> firmware/data/airlines.bin
    gen_aircraft_names.py   tools/data/aircraft_names.csv -> firmware/data/aircraft.bin

The CSVs are the source of truth and are edited by hand; the generators read only the
CSVs, so they need no network and always produce the same bytes.

The binary layout is documented in firmware/core/NameTable.h and read on the device by
the code in firmware/adapters; the host tests in firmware/test/test_nametable read the
generated files themselves, so the two cannot drift apart unnoticed.
"""

import csv
import re
import struct
import subprocess
import unicodedata
from pathlib import Path

TOOLS_DIR = Path(__file__).parent
ROOT = TOOLS_DIR.parent
DATA_CSV_DIR = TOOLS_DIR / "data"
FIRMWARE_DATA = ROOT / "firmware" / "data"
LOGO_DIR = FIRMWARE_DATA / "logos"

HEADER_LEN = 10
VERSION = 1

# Characters unicodedata cannot decompose into ASCII.  The Adafruit GFX built-in font
# only has glyphs 32-127, so anything outside that range must be folded or it renders
# as garbage on the panel.
TRANSLITERATE = {
    "ß": "ss", "æ": "ae", "Æ": "AE", "ø": "o", "Ø": "O",
    "đ": "d",  "Đ": "D",  "ł": "l",  "Ł": "L", "ð": "d",
    "Þ": "Th", "þ": "th", "œ": "oe", "Œ": "OE",
    "–": "-",  "—": "-",  "‘": "'",  "’": "'",
    "“": '"',  "”": '"',  "·": "-",
}


def ascii_fold(text):
    """Reduce to printable ASCII: transliterate, strip combining marks, drop the rest."""
    text = "".join(TRANSLITERATE.get(c, c) for c in text)
    text = "".join(c for c in unicodedata.normalize("NFKD", text)
                   if not unicodedata.combining(c))
    text = "".join(c if 32 <= ord(c) <= 126 else " " for c in text)
    return re.sub(r"\s+", " ", text).strip()


def fetch(url, timeout=30):
    """
    GET a URL as text, through curl.  Python's own urllib has no CA bundle on some
    machines (macOS python.org builds among them) and fails every HTTPS request.
    """
    result = subprocess.run(
        ["curl", "-fsSL", "--max-time", str(timeout),
         "-A", "TheFlightWall-tools/1.0", url],
        capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(f"curl failed for {url}: {result.stderr.strip()}")
    return result.stdout


def read_csv(path):
    """
    Rows of a hand-edited CSV as dicts.  Lines starting with '#' and blank lines are
    skipped, so the file can carry its own attribution and notes.
    """
    with open(path, encoding="utf-8", newline="") as f:
        lines = [ln for ln in f if ln.strip() and not ln.lstrip().startswith("#")]
    return list(csv.DictReader(lines))


def csv_header_comments(path):
    """The leading '#' comment block of a CSV, so a rewrite can preserve it."""
    out = []
    with open(path, encoding="utf-8") as f:
        for ln in f:
            if ln.lstrip().startswith("#") or not ln.strip():
                out.append(ln.rstrip("\n"))
            else:
                break
    return out


def logo_icaos():
    """The airline ICAO codes that have a logo on the wall (file names in data/logos)."""
    if not LOGO_DIR.is_dir():
        return []
    return sorted(p.stem.upper() for p in LOGO_DIR.glob("*.bin"))


def write_table(path, magic, key_len, name1_len, name2_len, rows):
    """
    Write a name table.  rows: (key, name1, name2) tuples, already validated.  Keys are
    space-padded to key_len and sorted byte-wise (they are ASCII upper-case), so a short key
    ("H47") sorts exactly where the reader's padded binary search expects it; names are
    NUL-padded to their width.
    """
    rows = sorted(((k.ljust(key_len), a, b) for k, a, b in rows), key=lambda r: r[0])
    if not rows or len(rows) > 0xFFFF:
        raise ValueError(f"table must have 1..65535 rows, has {len(rows)}")

    def pad(text, width):
        raw = text.encode("ascii")
        if len(raw) > width:
            raise ValueError(f"{text!r} is longer than its {width}-byte field")
        return raw + b"\0" * (width - len(raw))

    out = bytearray()
    out += magic + struct.pack("<BBBBH", VERSION, key_len, name1_len, name2_len, len(rows))
    for key, n1, n2 in rows:
        if len(key) != key_len:
            raise ValueError(f"key {key!r} is longer than {key_len} characters")
        out += pad(key, key_len) + pad(n1, name1_len) + pad(n2, name2_len)

    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(out))
    return len(out)
