#!/usr/bin/env python3
"""
Generate firmware/data/owners.bin from the celebplanes.com API.

The file is a sorted, fixed-record table of ICAO24 address -> owner name, binary
searched on-device by OwnerStore.  It lets the display show who owns a private
aircraft in place of the airline.  Like airports.bin and iata.bin it lives in
LittleFS, so no API key, no TLS and no network call ever touches the device.

Owner data (c) celebplanes.com.  The API's terms forbid redistributing it, so
owners.bin and the response cache are gitignored: every user generates their own
from their own key, and nothing derived from the API should be committed.

How it works, and why it costs what it does
-------------------------------------------
The API has no lookup by tail or address.  /celebrities lists owners (up to 100
per page) but the rows carry no aircraft; the fleet, with each aircraft's
icao_hex, only comes from a per-owner call.  A full run is therefore roughly:

    one list call per 100 owners per kind  +  one detail call per owner that has
    aircraft                                (1 credit each)

about 430 credits for all three default kinds, against 1,200 free per month.
Every response is cached under tools/.celebplanes_cache/, so re-running (or
changing how names are shortened) spends nothing; --refresh ignores the cache.

Usage:
    CELEBPLANES_API_KEY=cp_live_... python3 tools/gen_celeb_owners.py --dry-run
    CELEBPLANES_API_KEY=cp_live_... python3 tools/gen_celeb_owners.py
    python3 tools/gen_celeb_owners.py --cache-only      # rebuild from cache, no key
    python3 tools/gen_celeb_owners.py --dump            # print the table instead
    python3 tools/gen_celeb_owners.py --self-test       # offline tests, no key

The key is read from the environment, never from an argument, so it stays out of
shell history and the process list.  --dry-run makes only the list calls (about
5 credits) and reports what a full run would cost.

Afterwards:
    pio run --target uploadfs        # push LittleFS (logos + tables + owners.bin)

Records whose address does not decode to their stated tail number are rejected,
for US N-numbers, where the two are linked by a published algorithm.  The
API's free-text bios are never used: they can be stale.  See --self-test.
"""

import argparse
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import unicodedata
from pathlib import Path

API_BASE = "https://api.celebplanes.com/api/v1"
ROOT = Path(__file__).parent.parent
OUT_PATH = ROOT / "firmware" / "data" / "owners.bin"
CACHE_DIR = Path(__file__).parent / ".celebplanes_cache"

MAGIC = b"FWOW"
VERSION = 1
NAME_LEN = 20          # the card's text column is 15 chars at size-1; 20 leaves
                       # the display room to choose, and matches airports.bin
HEX_LEN = 3            # a 24-bit address, big-endian
RECORD_LEN = HEX_LEN + NAME_LEN
HEADER_LEN = 8

PAGE_SIZE = 100        # the API's maximum
PACE_SECONDS = 0.15    # the limit is 10 requests a second; stay well under it
DEFAULT_MAX_CREDITS = 600

# What the user calls them -> what the API calls them.  Coaches are left out on
# purpose.  Priority decides who wins when two owners list the same aircraft
# (a company jet is often also an executive's): the individual does.
KIND_ALIASES = {"individuals": "celebrity", "corporations": "corporation",
                "officials": "official"}
DEFAULT_KINDS = ["individuals", "corporations", "officials"]
KIND_PRIORITY = {"celebrity": 0, "official": 1, "corporation": 2}


# ── US N-number <-> ICAO24 address ───────────────────────────────────────────
# Civil US registrations map onto A00001..ADF7C7 by a published algorithm, which
# lets every tail/address pair the API gives us be checked independently.
# Layout: for each prefix, the number itself comes first, then its letter
# suffixes, then its digit children in order.
N_CHARSET = "ABCDEFGHJKLMNPQRSTUVWXYZ"           # 24 letters: no I, no O
N_FIRST = 0xA00001
N_LAST = 0xADF7C7
_N_OWN = {1: 601, 2: 601, 3: 601, 4: 25}         # itself + letter suffixes
_N_CHILD = {1: 10111, 2: 951, 3: 35, 4: 1}       # size of each digit child
_N_TOP = 101711                                   # block for one first digit
_N_SYNTAX = re.compile(r"^N[1-9][0-9]{0,4}[A-HJ-NP-Z]{0,2}$")


def valid_n_number(tail):
    """True for a syntactically valid N-number (digits then up to two letters, max 5 chars)."""
    if not _N_SYNTAX.match(tail):
        return False
    body = tail[1:]
    digits = len(re.match(r"[0-9]*", body).group(0))
    letters = len(body) - digits
    if digits + letters > 5:
        return False
    if digits == 5 and letters:
        return False
    if digits == 4 and letters > 1:
        return False
    return True


def _n_suffix(letters, k):
    if not letters:
        return 0
    if k == 4:
        return 1 + N_CHARSET.index(letters[0])
    off = N_CHARSET.index(letters[0]) * 25 + 1
    if len(letters) == 2:
        off += N_CHARSET.index(letters[1]) + 1
    return off


def n_to_icao(tail):
    """ICAO24 address of a valid N-number, as an int."""
    s = tail.upper()[1:]
    digits = re.match(r"[0-9]*", s).group(0)
    letters = s[len(digits):]
    off = (int(digits[0]) - 1) * _N_TOP
    k = 1
    for d in digits[1:]:
        off += _N_OWN[k] + int(d) * _N_CHILD[k]
        k += 1
    if k < 5:
        off += _n_suffix(letters, k)
    return N_FIRST + off


def all_n_numbers():
    """Every valid N-number, enumerated from the registration rules alone."""
    def rec(prefix, k):
        yield prefix
        if k < 5:
            two_letters_ok = k <= 3
            for a in N_CHARSET:
                yield prefix + a
                if two_letters_ok:
                    for b in N_CHARSET:
                        yield prefix + a + b
            for d in "0123456789":
                yield from rec(prefix + d, k + 1)
    for d in "123456789":
        yield from rec("N" + d, 1)


# ── Names ────────────────────────────────────────────────────────────────────
# The Adafruit GFX built-in font only has glyphs 32-127; anything else renders
# as garbage on the panel, so fold to ASCII exactly as gen_airport_names.py does.
TRANSLITERATE = {
    "ß": "ss", "æ": "ae", "Æ": "AE", "ø": "o", "Ø": "O",
    "đ": "d",  "Đ": "D",  "ł": "l",  "Ł": "L", "ð": "d",
    "Þ": "Th", "þ": "th", "œ": "oe", "Œ": "OE",
    "–": "-",  "—": "-",  "‘": "'",  "’": "'",
    "“": '"',  "”": '"',  "·": "-",
}

LEGAL_SUFFIX = re.compile(
    r"[\s,]+(inc|incorporated|llc|l\.l\.c|llp|lp|ltd|limited|corp|corporation"
    r"|co|company|plc|gmbh|ag|sa)\.?$", re.IGNORECASE)
TRAILING_CONNECTOR = re.compile(r"[\s,&\-]+(and|of|the|&)?$", re.IGNORECASE)


def ascii_fold(text):
    text = "".join(TRANSLITERATE.get(c, c) for c in text)
    text = "".join(c for c in unicodedata.normalize("NFKD", text)
                   if not unicodedata.combining(c))
    text = "".join(c if 32 <= ord(c) <= 126 else " " for c in text)
    return re.sub(r"\s+", " ", text).strip()


def shorten(name):
    """Best <=NAME_LEN display name, and which rule produced it."""
    folded = ascii_fold(name)
    if len(folded) <= NAME_LEN:
        return folded, "as-is"

    work = folded
    previous = None
    while previous != work:                       # "X Holdings, Inc." -> "X Holdings"
        previous = work
        work = LEGAL_SUFFIX.sub("", work).strip(" ,")
    work = re.sub(r"^the\s+", "", work, flags=re.IGNORECASE)
    if len(work) <= NAME_LEN:
        return work, "legal-suffix"

    words = work.split()
    while len(words) > 1 and len(" ".join(words)) > NAME_LEN:
        words.pop()
    result = TRAILING_CONNECTOR.sub("", " ".join(words)).strip(" ,&-")
    if len(result) <= NAME_LEN and result:
        return result, "dropped-words"
    return work[:NAME_LEN].rstrip(), "truncated"


# ── The API ──────────────────────────────────────────────────────────────────
def clean_key(raw):
    """Tidy what the shell handed us, and say what was wrong without revealing it.

    Pasting into a terminal wraps text in invisible bracketed-paste markers
    (ESC[200~ ... ESC[201~) that `read` can keep.  Returns (key, notes, bad_chars).
    """
    notes = []
    cleaned = re.sub(r"\x1b\[20[01]~", "", raw)
    if cleaned != raw:
        notes.append("removed terminal paste markers")
    stripped = cleaned.strip()
    if stripped != cleaned:
        notes.append("trimmed surrounding whitespace")
    # Printable ASCII, and nothing that could break out of curl's quoted config.
    bad = sorted({c for c in stripped if not ("!" <= c <= "~") or c in '"\\'})
    return stripped, notes, bad


class ApiError(Exception):
    def __init__(self, status, body):
        super().__init__(f"HTTP {status}: {body[:200]}")
        self.status = status


def explain_api_error(e):
    """What an ApiError means, in terms of what to do about it."""
    hints = {
        401: "The API rejected the key.  Check it was copied completely and that the "
             "account is active.",
        402: "The account is out of credits.  Check usage in your celebplanes dashboard.",
        403: "The API refused the request.  Check the key's permissions and usage limits.",
        429: "Still rate limited after backing off.  Wait a minute and re-run: everything "
             "already fetched is cached, so nothing is paid for twice.",
        0:   "Could not reach the API.  Check your network connection.",
    }
    return f"{hints.get(e.status, 'The API returned an error.')}  ({e})"


class Api:
    """GET via the system curl.

    Python.org's macOS builds ship without a CA bundle, so urllib fails TLS
    verification outright; curl uses the system trust store.  The key goes to
    curl as a config on stdin, so it never appears in the process list.
    """

    def __init__(self, key):
        self.key = key
        self.credits_spent = 0
        self.calls = 0
        self.quota_remaining = None
        self._curl = shutil.which("curl")
        if not self._curl:
            sys.exit("curl was not found on PATH.")

    def get(self, path):
        url = API_BASE + path
        assert url.startswith("https://api.celebplanes.com/"), "unexpected host"
        config = (f'url = "{url}"\n'
                  f'header = "Authorization: Bearer {self.key}"\n'
                  'header = "User-Agent: TheFlightWall-owner-generator"\n')
        for attempt in range(4):
            time.sleep(PACE_SECONDS)
            r = subprocess.run([self._curl, "-sS", "-i", "--max-time", "30", "-K", "-"],
                               input=config, capture_output=True, text=True)
            if r.returncode != 0:
                raise ApiError(0, f"curl failed ({r.returncode}): {r.stderr.strip()}")
            head, _, body = r.stdout.replace("\r\n", "\n").partition("\n\n")
            lines = head.split("\n")
            status = int(lines[0].split()[1])
            hdrs = {}
            for line in lines[1:]:
                k, _, v = line.partition(":")
                hdrs[k.strip().lower()] = v.strip()
            self.calls += 1
            if status == 429 and attempt < 3:           # rate limited: back off, retry
                time.sleep(2 * (attempt + 1))
                continue
            if status != 200:
                raise ApiError(status, body)
            # Charged credits come from the response header.  /health is free and
            # sends none; for anything else a missing header is assumed to cost 1,
            # so the running total errs towards over-counting, never under.
            default_cost = "0" if path.startswith("/health") else "1"
            try:
                self.credits_spent += int(hdrs.get("x-credits-cost", default_cost))
            except ValueError:
                self.credits_spent += int(default_cost)
            try:
                self.quota_remaining = int(hdrs.get("x-quota-remaining", ""))
            except ValueError:
                pass
            return json.loads(body)
        raise ApiError(429, "still rate limited after retries")


# ── Fetching, with a cache so nothing is paid for twice ──────────────────────
def _cached(name, fetch, cache_dir, refresh, cache_only):
    path = cache_dir / name
    if path.exists() and not refresh:
        return json.loads(path.read_text()), False
    if cache_only:
        return None, False
    data = fetch()
    cache_dir.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data))
    return data, True


def list_owners(api, kind, cache_dir, refresh=False, cache_only=False, page_size=PAGE_SIZE):
    """Every owner of one kind, paging until the roster is exhausted."""
    owners, offset, pages = [], 0, 0
    while True:
        data, _ = _cached(
            f"list_{kind}_{offset}_{page_size}.json",
            lambda o=offset: api.get(f"/celebrities?kind={kind}&limit={page_size}&offset={o}"),
            cache_dir, refresh, cache_only)
        if data is None:
            break
        rows = data.get("celebrities") or []
        owners.extend(r for r in rows if isinstance(r, dict) and r.get("slug"))
        pages += 1
        total = data.get("total", 0)
        nxt = data.get("next_offset")
        # Stop on an empty page, on reaching the total, or if the offset fails to
        # advance — an API that ignored `offset` would otherwise loop forever.
        if not rows or nxt is None or nxt >= total or nxt <= offset or pages >= 100:
            break
        offset = nxt
    return owners


def fetch_detail(api, slug, cache_dir, refresh=False, cache_only=False):
    data, _ = _cached(f"detail_{slug}.json", lambda: api.get(f"/celebrities?slug={slug}"),
                      cache_dir, refresh, cache_only)
    return data


# ── Building the table ───────────────────────────────────────────────────────
HEX6 = re.compile(r"^[0-9a-f]{6}$")


def build_records(details):
    """details: list of (kind, owner-name, [aircraft dicts]) -> (records, report).

    records is a list of (address, name) sorted by address.
    """
    report = {"aircraft_seen": 0, "bad_hex": 0, "mismatch": [], "validated": 0,
              "unvalidated": 0, "duplicates": 0, "rules": {}}
    chosen = {}                                   # address -> (priority, name)

    for kind, owner, aircraft in details:
        name, rule = shorten(owner)
        if not name:
            continue
        for ac in aircraft:
            report["aircraft_seen"] += 1
            hx = str(ac.get("icao_hex", "")).strip().lower()
            tail = str(ac.get("tail_number", "")).strip().upper()
            if not HEX6.match(hx):
                report["bad_hex"] += 1
                continue
            addr = int(hx, 16)

            if valid_n_number(tail):
                if n_to_icao(tail) != addr:
                    report["mismatch"].append((owner, tail, hx, f"{n_to_icao(tail):06x}"))
                    continue
                report["validated"] += 1
            else:
                report["unvalidated"] += 1        # not a US tail: nothing to check against

            prio = KIND_PRIORITY.get(kind, 9)
            if addr in chosen:
                report["duplicates"] += 1
                if (prio, name) >= chosen[addr]:
                    continue
            chosen[addr] = (prio, name)
            report["rules"][rule] = report["rules"].get(rule, 0) + 1

    records = sorted((addr, name) for addr, (_, name) in chosen.items())
    return records, report


def encode_table(records):
    if len(records) > 0xFFFF:
        raise ValueError("too many records for a 16-bit count")
    blob = bytearray(MAGIC)
    blob += struct.pack("<BBH", VERSION, NAME_LEN, len(records))
    assert len(blob) == HEADER_LEN
    for addr, name in records:
        blob += addr.to_bytes(HEX_LEN, "big")
        blob += name.encode("ascii").ljust(NAME_LEN, b"\0")
    assert len(blob) == HEADER_LEN + len(records) * RECORD_LEN
    return bytes(blob)


def decode_table(blob):
    """Independent reader, used by the self-test and by --dump."""
    assert blob[:4] == MAGIC, "bad magic"
    version, name_len, count = struct.unpack("<BBH", blob[4:8])
    assert version == VERSION
    out = []
    for i in range(count):
        o = HEADER_LEN + i * (HEX_LEN + name_len)
        addr = int.from_bytes(blob[o:o + HEX_LEN], "big")
        out.append((addr, blob[o + HEX_LEN:o + HEX_LEN + name_len].rstrip(b"\0").decode("ascii")))
    return out


# ── The run ──────────────────────────────────────────────────────────────────
def run(api, kinds, cache_dir, args, out=print):
    """Fetch (or load) everything and return the build report and records."""
    owners = []                                   # (kind, slug, name, aircraft_count)
    list_before = api.credits_spent if api else 0
    for alias in kinds:
        kind = KIND_ALIASES[alias]
        rows = list_owners(api, kind, cache_dir, args.refresh, args.cache_only)
        wrong = [r for r in rows if r.get("kind") not in (None, kind)]
        if wrong:
            out(f"warning: {len(wrong)} {alias} rows had a different kind; the API may have "
                f"ignored the filter")
        out(f"{alias:<13} {len(rows):>4} owners, "
            f"{sum(1 for r in rows if r.get('aircraft_count', 0) > 0):>4} with aircraft")
        owners += [(kind, r["slug"], r.get("name", ""), int(r.get("aircraft_count") or 0))
                   for r in rows]

    seen, unique = set(), []
    for o in owners:                              # an owner can appear under two kinds
        if o[1] not in seen:
            seen.add(o[1])
            unique.append(o)
    with_aircraft = [o for o in unique if o[3] > 0]

    uncached = [o for o in with_aircraft
                if args.refresh or not (cache_dir / f"detail_{o[1]}.json").exists()]
    projected = len(uncached)
    out(f"\nlist calls cost {api.credits_spent - list_before if api else 0} credits so far")
    out(f"{len(with_aircraft)} owners have aircraft; {len(uncached)} not yet cached "
        f"-> {projected} more credits for the detail calls")
    if args.dry_run:
        out("\n--dry-run: stopping here.  Nothing more has been spent.")
        return None, None

    if not args.cache_only and api and projected > args.max_credits:
        sys.exit(f"Refusing: {projected} credits needed, --max-credits is {args.max_credits}. "
                 f"Raise it, or narrow --kinds.")

    details = []
    for n, (kind, slug, name, _) in enumerate(with_aircraft, 1):
        try:
            data = fetch_detail(api, slug, cache_dir, args.refresh, args.cache_only)
        except ApiError as e:
            if e.status in (401, 402, 403):       # auth or quota: no point carrying on
                sys.exit(explain_api_error(e)
                         + "\nEverything fetched so far is cached; re-running carries on from there.")
            out(f"  skipped {slug}: {e}")
            continue
        if data is None:
            continue
        person = data.get("celebrity") or {}
        details.append((kind, person.get("name") or name, person.get("aircraft") or []))
        if api and n % 50 == 0:
            out(f"  {n}/{len(with_aircraft)} fetched"
                + (f", quota remaining {api.quota_remaining}" if api.quota_remaining is not None else ""))
    return build_records(details)


def print_report(report, records, out=print):
    out(f"\n{report['aircraft_seen']} aircraft seen -> {len(records)} in the table")
    out(f"  tail/address pairs verified against the N-number algorithm : {report['validated']}")
    out(f"  non-US tails, nothing to verify against                    : {report['unvalidated']}")
    out(f"  duplicates (same aircraft under two owners, kept one)      : {report['duplicates']}")
    out(f"  bad addresses dropped                                      : {report['bad_hex']}")
    if report["mismatch"]:
        out(f"\n  REJECTED: {len(report['mismatch'])} aircraft whose address does not decode to "
            f"their stated tail.  The API's data is wrong for these:")
        for owner, tail, claimed, expected in report["mismatch"][:20]:
            out(f"    {owner:<28} {tail:<8} claims {claimed}, tail decodes to {expected}")
    if report["rules"]:
        out("  names by rule: " + ", ".join(f"{k}={v}" for k, v in sorted(report["rules"].items())))


# ── Self-test: everything that can be checked without a key ──────────────────
class FakeApi:
    """Stands in for the API, with pagination, a cost counter and canned data."""

    def __init__(self, rosters, details):
        self.rosters, self.details = rosters, details
        self.credits_spent = 0
        self.calls = 0
        self.quota_remaining = 1000

    def get(self, path):
        self.calls += 1
        self.credits_spent += 1
        self.quota_remaining -= 1
        m = re.match(r"/celebrities\?slug=(.+)$", path)
        if m:
            return {"celebrity": self.details[m.group(1)]}
        m = re.match(r"/celebrities\?kind=(\w+)&limit=(\d+)&offset=(\d+)$", path)
        kind, limit, offset = m.group(1), int(m.group(2)), int(m.group(3))
        rows = self.rosters[kind]
        page = rows[offset:offset + limit]
        return {"total": len(rows), "limit": limit, "offset": offset,
                "next_offset": offset + len(page), "celebrities": page}


def self_test():
    import tempfile
    failures = []

    def check(cond, label):
        print(f"  {'ok  ' if cond else 'FAIL'} {label}")
        if not cond:
            failures.append(label)

    print("N-number algorithm")
    seen = {}
    for n in all_n_numbers():
        a = n_to_icao(n)
        if a in seen:
            check(False, f"collision {n} / {seen[a]}")
            break
        seen[a] = n
    check(len(seen) == 915399, f"all 915,399 valid N-numbers enumerated ({len(seen):,})")
    check(min(seen) == N_FIRST and max(seen) == N_LAST, "they span exactly A00001..ADF7C7")
    check(max(seen) - min(seen) + 1 == len(seen), "with no gaps")
    check(all(valid_n_number(n) for n in seen.values()), "valid_n_number accepts every one of them")
    for tail, want in (("N1", 0xA00001), ("N99999", N_LAST), ("N12345", 0xA061D9),
                       ("N3200X", 0xA370BE)):
        check(n_to_icao(tail) == want, f"{tail} -> {want:06x}")
    for bad in ("N0", "N123456", "N1234AB", "N12345A", "N1I", "N1O", "G-ABCD", "N"):
        check(not valid_n_number(bad), f"{bad!r} is not a valid N-number")

    print("\nnames")
    for raw, want in (("Taylor Swift", "Taylor Swift"),
                      ("Berkshire Hathaway Inc.", "Berkshire Hathaway"),
                      ("The Walt Disney Company", "Walt Disney"),
                      ("Johnson & Johnson Services, Inc.", "Johnson & Johnson"),
                      ("Académie Française", "Academie Francaise"),
                      ("Beyoncé", "Beyonce"),
                      ("Supercalifragilisticexpialidocious Holdings", "Supercalifragilistic")):
        got, _ = shorten(raw)
        check(got == want and len(got) <= NAME_LEN, f"{raw!r} -> {got!r}")

    print("\nthe pipeline, against a fake API")
    def ac(tail, hexv): return {"tail_number": tail, "icao_hex": hexv, "type": "x"}
    rosters = {
        "celebrity": [{"slug": f"p{i}", "name": f"Person {i}", "kind": "celebrity",
                       "aircraft_count": 1 if i != 3 else 0} for i in range(5)],
        "corporation": [{"slug": "acme", "name": "Acme Holdings, Inc.", "kind": "corporation",
                         "aircraft_count": 2}],
        "official": [{"slug": "gov", "name": "Académie Française", "kind": "official",
                      "aircraft_count": 1}],
    }
    shared = "a370be"                              # a real N3200X address, listed twice
    details = {
        "p0": {"name": "Person 0", "aircraft": [ac("N3200X", shared)]},
        "p1": {"name": "Person 1", "aircraft": [ac("N12345", "a061d9")]},
        "p2": {"name": "Person 2", "aircraft": [ac("N1", "a00002")]},          # WRONG address
        "p4": {"name": "Person 4", "aircraft": [ac("G-ABCD", "400abc")]},      # non-US tail
        "acme": {"name": "Acme Holdings, Inc.",
                 "aircraft": [ac("N3200X", shared), ac("N99999", "zzzzzz")]},  # dup + bad hex
        "gov": {"name": "Académie Française", "aircraft": [ac("N99999", "adf7c7")]},
    }
    with tempfile.TemporaryDirectory() as td:
        cache = Path(td)
        ns = argparse.Namespace(refresh=False, cache_only=False, dry_run=False,
                                max_credits=600)

        api = FakeApi(rosters, details)
        listed = list_owners(api, "celebrity", cache, page_size=2)
        check(len(listed) == 5 and api.calls == 3, f"paging: 5 owners in 3 calls of 2 ({api.calls})")
        again = FakeApi(rosters, details)
        check(len(list_owners(again, "celebrity", cache, page_size=2)) == 5 and again.calls == 0,
              "a second run is served from the cache and spends nothing")

        api = FakeApi(rosters, details)
        ns.dry_run = True
        quiet = []
        r = run(api, DEFAULT_KINDS, Path(td) / "dry", ns, out=quiet.append)
        check(r == (None, None), "--dry-run builds nothing")
        check(api.calls == 3 and not any("detail_" in str(p) for p in (Path(td) / "dry").iterdir()),
              f"--dry-run makes only the list calls ({api.calls})")
        check(any("5 more credits" in line or "more credits" in line for line in quiet),
              "--dry-run reports the cost of a full run")

        api = FakeApi(rosters, details)
        ns.dry_run = False
        records, report = run(api, DEFAULT_KINDS, Path(td) / "full", ns, out=lambda *_: None)
        check(api.calls == 3 + 6, f"full run: 3 list + 6 detail calls ({api.calls})")
        got = dict(records)
        check(got.get(0xA370BE) == "Person 0", "duplicate address goes to the individual, not the company")
        check(0xA00002 not in got and len(report["mismatch"]) == 1, "wrong address for N1 is rejected")
        check(report["mismatch"][0][1:] == ("N1", "a00002", "a00001"),
              "and the report says what the tail should have been")
        check(0xADF7C7 in got and got[0xADF7C7] == "Academie Francaise", "official kept, name folded to ASCII")
        check(got.get(0x400ABC) == "Person 4" and report["unvalidated"] == 1,
              "a non-US tail is kept but counted as unverified")
        check(report["bad_hex"] == 1, "a malformed address is dropped")
        check(report["duplicates"] == 1, "one duplicate counted")

        blob = encode_table(records)
        check(decode_table(blob) == records, "the table decodes back to exactly what was written")
        check(len(blob) == HEADER_LEN + len(records) * RECORD_LEN, "size matches the record geometry")
        check([a for a, _ in records] == sorted(a for a, _ in records), "records are sorted by address")

        # Hand the file to the C++ test harness, if one asked for it.
        export = os.environ.get("OWNERS_SELFTEST_EXPORT")
        if export:
            Path(export).write_bytes(blob)
            Path(export + ".txt").write_text(
                "".join(f"{a:06x}\t{n}\n" for a, n in records))
            print(f"  (fixture written to {export} for the C++ test)")

        ns2 = argparse.Namespace(refresh=False, cache_only=True, dry_run=False, max_credits=600)
        again_records, _ = run(None, DEFAULT_KINDS, Path(td) / "full", ns2, out=lambda *_: None)
        check(again_records == records, "--cache-only rebuilds the identical table with no API at all")

        small = argparse.Namespace(refresh=False, cache_only=False, dry_run=False, max_credits=2)
        try:
            run(FakeApi(rosters, details), DEFAULT_KINDS, Path(td) / "guard", small, out=lambda *_: None)
            check(False, "--max-credits refuses an over-budget run")
        except SystemExit as e:
            check("Refusing" in str(e), "--max-credits refuses an over-budget run, before spending")

    print("\nkey handling")
    for raw, ok in (("cp_live_abc123", True), ("\x1b[200~cp_live_abc123\x1b[201~\n", True),
                    ("cp live", False), ('cp"live', False), ("cp\\live", False)):
        key, _, bad = clean_key(raw)
        check((not bad) == ok, f"{raw!r} -> {'accepted' if ok else 'refused'}")

    print("\nerror messages")
    for status, needle in ((401, "rejected the key"), (402, "out of credits"),
                           (429, "cached"), (0, "network"), (500, "returned an error")):
        check(needle in explain_api_error(ApiError(status, "x")),
              f"HTTP {status} is explained ({needle!r})")

    print(f"\n{'all passed' if not failures else 'FAILED: ' + str(len(failures))}")
    return 1 if failures else 0


# ── main ─────────────────────────────────────────────────────────────────────
def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--kinds", nargs="+", choices=sorted(KIND_ALIASES), default=DEFAULT_KINDS,
                   help="which owners to include (default: all three)")
    p.add_argument("--dry-run", action="store_true",
                   help="make only the list calls and report what a full run would cost")
    p.add_argument("--max-credits", type=int, default=DEFAULT_MAX_CREDITS,
                   help=f"refuse to start if the detail calls would cost more (default {DEFAULT_MAX_CREDITS})")
    p.add_argument("--refresh", action="store_true", help="ignore the cache and re-fetch (spends credits)")
    p.add_argument("--cache-only", action="store_true",
                   help="build from the cache alone: no key, no network, no credits")
    p.add_argument("--dump", action="store_true", help="print the table instead of writing it")
    p.add_argument("--self-test", action="store_true", help="run the offline tests and exit")
    args = p.parse_args()

    if args.self_test:
        sys.exit(self_test())

    api = None
    if not args.cache_only:
        raw = os.environ.get("CELEBPLANES_API_KEY", "")
        if not raw.strip():
            sys.exit("Set CELEBPLANES_API_KEY in the environment first (never as an argument), "
                     "or use --cache-only.")
        key, notes, bad = clean_key(raw)
        for note in notes:
            print(f"note: {note}")
        if bad or not key:
            sys.exit("The key contains characters that cannot be sent safely: "
                     + ", ".join(repr(c) for c in bad) + f"  (length {len(key)}).")
        api = Api(key)

    try:
        records, report = run(api, args.kinds, CACHE_DIR, args)
    except ApiError as e:
        sys.exit(explain_api_error(e))
    if records is None:
        return
    print_report(report, records)
    if not records:
        sys.exit("\nNothing to write.")

    if args.dump:
        for addr, name in records:
            print(f"{addr:06x}  {name}")
        return

    OUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    blob = encode_table(records)
    OUT_PATH.write_bytes(blob)
    print(f"\nWritten {OUT_PATH}  ({len(records)} aircraft, {len(blob)} bytes, "
          f"{len(blob) / 1024:.1f} KB in LittleFS)")
    if api:
        print(f"Credits spent this run: {api.credits_spent}"
              + (f"; quota remaining {api.quota_remaining}" if api.quota_remaining is not None else ""))
    print("\nOwner data (c) celebplanes.com.  Do not commit or redistribute owners.bin or the "
          "cache; both are gitignored.\nNext: pio run --target uploadfs")


if __name__ == "__main__":
    main()
