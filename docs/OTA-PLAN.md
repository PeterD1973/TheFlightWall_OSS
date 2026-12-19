# OTA update strategy — outline plan

Status: **draft for discussion, nothing built.** Written 2026-12-17.

Goal: the wall updates its own firmware and its LittleFS data files (lookup
tables, airline logos) from files on a plain HTTP(S) web host, polling on an
interval, trusting only an ECDSA signature — not the network, not the host.
Clients report what happened.

## 1. What we already have

| Item | State | Consequence |
|---|---|---|
| Partition table | Already dual-slot: `app0`/`app1` 1.5 MB each, `otadata` present | No repartition for firmware OTA |
| Firmware size | 1,249,136 B in a 1,507,328 B slot | ~258 KB headroom; watch it |
| Rollback | `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` in our arduino-esp32 2.0.17 sdkconfig; weak `verifyRollbackLater()` hook present | The reference repo's rollback approach works unchanged |
| LittleFS | 1 MB, **61,440 B (60 KB) free**, measured via `/api/status` on 2026-12-17 (TODO #10) | Biggest constraint on data-file updates, see §5 |
| Versioning | None. No `FW_VERSION`, no build stamp, no status endpoint | Must be built first |
| TLS | Every fetcher already uses `setInsecure()` | Consistent with "signature is the trust, transport is a courier" |
| `owners.bin` | Generated per user from celebplanes.com; its terms forbid redistribution, so it is gitignored | **Now an optional asset (decided 2026-12-17)**: published only from a machine that has it. It is then fetchable by anyone who has the URL, which is the user's call to make; see open question 10 |

Changing `partitions.csv` can never be done over the air.

## 2. The reference repo (chaim354/TheFlightWall_OSS)

Evaluated: `FirmwareUpdater`, `AssetUpdater`, `ControlClient`, `ProvingWindow.h`,
`CheckInCadence.h`, `sign_firmware.sh`, `server/src/{assets,control}.ts`, and the
two design specs.

**Port (the on-device pattern is good and was proven on their hardware):**

- ECDSA P-256 over SHA-256, public key compiled in, `mbedtls_pk_verify`; private
  key kept off the repo. Signed by `openssl dgst -sha256 -sign`.
- Stream into the inactive OTA slot, verify, and only then `Update.end()`.
  Nothing becomes bootable before it verifies.
- `http.writeToStream()` into a hashing `Stream` sink. A hand-rolled read of a
  chunked response ingests the chunk framing (their "Wrong Magic Byte" bug). Do
  not read `getStreamPtr()` by hand.
- Rollback with probation: override `verifyRollbackLater()` to return true;
  mark valid only after real proof (WiFi up **and** a fetch or report
  succeeded); restart on a deadline if unproven, because the bootloader only
  reverts on a reboot (`ProvingWindow.h`: 2 min in setup mode, 15 min online).
- Temp file + hash + rename for LittleFS files, so a truncated download cannot
  replace a working file.
- Build-target gate in the manifest, failing closed.
- Version stamped by the build, read from a file beside the binary, never
  re-derived at signing time (they looped forever on that once).
- Status fields worth reporting: `fwVersion`, `resetReason`, `otaError`.

**Do not port:**

- The server. It is a Node/Docker/Kamal app behind Cloudflare on a VPS, with
  tiered passwords, a command queue and flight proxying. We have a static file
  host. Nothing about OTA needs that; only *status reporting* needs any server
  code, and a few lines will do (§6).
- Remote command queue (`restart`, `updatefw`, remote settings). Polling for
  updates replaces `updatefw`. Skip it; revisit if wanted.
- Their signing scope. They sign only the firmware; the UI/asset hash comes
  from an unsigned manifest, which proves integrity but not authenticity. Ours
  signs the manifest so every asset is covered (§3).

**Gaps in the reference that we should close:**

1. No downgrade/replay protection. An attacker (or a stale cache) can replay an
   old validly-signed image. Add a monotonic `seq` in the signed manifest, with
   the highest accepted value kept in NVS.
2. Single signing key, so rotation needs a cable. Compile in a primary and a
   backup public key; keep the backup private key offline.
3. Version is a git hash compared for inequality, so it cannot say "newer".
   Use an integer build number.
4. No asset/firmware compatibility rule (§4).

## 3. Trust model and file layout on the web host

One trust root: **a signed manifest**. Everything else is checked by SHA-256
from that manifest.

```
https://<site>/flightwall/
  manifest.json       signed payload (small: ~8 entries)
  manifest.sig        base64 DER ECDSA over the exact bytes of manifest.json
  fw/esp32dev-<build>.bin
  data/aircraft-<ver>.bin  airlines-<ver>.bin  airports-<ver>.bin  iata-<ver>.bin
  data/logos-<ver>.idx           one line per logo: "<ICAO> <first 32 hex of its SHA-256>"
  data/logos/<ICAO>.<hash12>.bin  immutable name = first 12 hex of the logo's SHA-256
```

Versioned file names make files immutable, so caches and half-uploaded files
cannot be confused (upload the files first, the manifest last: the manifest is
the commit).

Sketch of `manifest.json`:

```json
{
  "format": 1, "seq": 42, "issued": "2026-12-17T10:00:00Z", "channel": "stable",
  "firmware": { "esp32dev": { "build": 118, "version": "4c278a6",
                  "min_prev_build": 100, "file": "fw/esp32dev-118.bin",
                  "size": 1252624, "sha256": "…" } },
  "assets": {
    "airports.bin": { "ver": 3, "fmt": 2, "min_fw": 110, "file": "data/airports-3.bin", "size": 112316, "sha256": "…" },
    "iata.bin":     { "ver": 2, "fmt": 2, "min_fw": 105, "file": "data/iata-2.bin",     "size": 71911,  "sha256": "…" }
  },
  "logos": { "ver": 17, "count": 172, "bytes": 2048,
             "path": "data/logos/{icao}.{h12}.bin",
             "index": { "file": "data/logos-17.idx", "size": 6383, "sha256": "…" } }
}
```

(As built, 2026-12-17: `fmt` is read from each table's own header version byte,
so it cannot be mistyped; the tool also checks each table's 4-byte magic, so a
wrong file cannot go out as `airports.bin`. The logo index costs ~37 bytes per
logo, 6.4 KB for 172.)

Device order of checks: verify signature over the raw bytes **before parsing**,
then `seq >= stored seq`, then `target`, then per-item rules.

Transport: HTTPS with `setInsecure()` like every other fetcher (shared hosts
usually force HTTPS and redirect from HTTP; the signature makes the transport
irrelevant to safety). Plain HTTP would also be safe and saves ~40 KB of TLS
heap; keep it as a config option.

Signing tool: **built 2026-12-17**, `tools/ota_publish.py` (Python 3 + the
`openssl` command, no pip packages; config in `tools/ota_assets.json`; 25 tests in
`tools/test_ota_publish.py`).

```
ota_publish.py keygen                  once: key at ~/.flightwall/ota-signing-key.pem, mode 600
ota_publish.py pubkey                  the public half, for the firmware (phase 2)
ota_publish.py release [--prev URL]    build, sign, self-verify, zip -> dist/ota/releases/
ota_publish.py verify <folder|zip> --pubkey FILE
```

It versions against the previous manifest (the newest in `dist/ota/releases/`, or
`--prev <site url>`, which it fetches and verifies against your key): unchanged
bytes keep their version, changed ones go up by one, `seq` always goes up. It
refuses: a dirty build, a `fw_version.json` that does not describe the binary
beside it (the build now stamps the image's SHA-256 into it), a firmware build
number not newer than the published one, an image over the slot size or without
the ESP32 magic byte, a table with the wrong magic, a logo of the wrong size, a
group-readable key, and a release where nothing changed (`--force` overrides).
`owners.bin` is in the config as `"optional": true` (magic `FWOW`): it ships when
the file exists on the signing machine, and is left out (with a note, and not
counted as a change) when it does not, so devices keep their current copy. The
zip is always the full
set of files (about 1 MB), with the manifest last; the server skips files it
already holds. It then re-verifies what it wrote, from disk, with the public key.

The private key lives in an offline file with mode 600 or the macOS Keychain (the
reference keeps theirs in 1Password; use whatever you already trust), never in the
repo, and with an offline backup, since losing it means a cable for every device.
**Run `keygen` yourself**: the real key should be created by you, on the machine
you will sign from, not by a coding session.

## 4. Versioning

- **Firmware:** integer `build` (proposal: `git rev-list --count HEAD`) plus a
  human `version` string and git hash, stamped by a `pre:` PlatformIO script
  into a generated `FwVersion.h` (`FW_BUILD`/`FW_VERSION`/`FW_DIRTY`/`FW_TARGET`)
  and written to `fw_version.json` beside the binary (built 2026-12-17:
  `tools/inject_version.py`). Update when manifest `build` > running build **and** `min_prev_build`
  <= running build (lets us force a stepping-stone release when a jump is unsafe).
- **Data files:** each has `ver` (integer, bumped by the publisher), `sha256`,
  and `fmt` (binary format version). The device records the installed
  `ver`+`sha256` per file in NVS. Update when `ver` is higher, **or** the local
  file is missing/size-wrong/hash-wrong (self-repair, which also covers a
  half-written file after a power cut).
- **Compatibility:** table formats already differ between firmware generations
  (`airports.bin` v2, `iata.bin` v2). The firmware declares the `fmt` it can
  read; an asset is installed only if `fmt` matches and running build >=
  `min_fw`. If firmware and data both change, firmware goes first, reboots,
  and data follows on the next poll.
- **Channels:** `stable` only at first; `beta` is a different manifest URL, not
  new logic.

## 5. On-device update flow

New module `core/OtaUpdater` (+ pure helpers in `utils/` for the version/
schedule decisions so `pio test -e native` covers them).

Polling:

- First check ~10 min after boot **and only after the image is proven**, then
  every N hours (config: default 12 h, range 1–168 h) with ±10 % jitter.
- `GET manifest.json` with `If-None-Match`/`If-Modified-Since`; a 304 costs a
  few hundred bytes.
- Config page: auto-update on/off, manifest URL, interval, install window
  (default: apply firmware only at night / when no flights are showing), a
  "Check now" button, and last-check/last-result display.
- Failure backoff using the existing `SourceBackoff`/`CircuitBreaker` helpers.

Firmware install: reference flow, plus `seq` persisted only after a successful
verify. Probation windows kept from the reference.

Data install, and **the space problem**:

| File | Size | Temp-file + rename fits in 45 KB? |
|---|---|---|
| aircraft.bin | 27 KB | yes |
| airlines.bin | 4 KB | yes |
| airports.bin | 112 KB | **no** |
| iata.bin | 72 KB | **no** |
| each logo | 2 KB | yes (but costs a 4 KB block) |

Options for the two big tables, in order of preference:
(a) land TODO #10 (pack logos) first, freeing ~340 KB, then temp+rename works
for everything; (b) fall back to *verify-pass, then replace*: download once to
hash only, then delete and rewrite, re-hash after. A power cut leaves the table
missing, which the stores already treat as "disabled", and the next poll repairs
it. Do not stage in the other OTA slot: it holds the rollback image.

Logos: keep individual files so single logos can be swapped. The logo index
(`ICAO` + 128-bit hash prefix, ~37 B per logo) is hashed by the manifest; the device diffs
it against local files and fetches only changed ones by name. This keeps the
manifest tiny and conflicts with TODO #10's packing, see open question 3.

Every install path ends the same way: write temp, verify SHA-256 against the
signed manifest, validate structure (header/size checks like the stores'
`initialize()`), atomically rename, record in NVS, reload the store without a
reboot where the store supports it (else flag a restart for the install window).

## 6. Status reporting

What the reference does: the device POSTs a status JSON with a bearer token to
its own Node server on every fetch (plus a quiet timer), and the same response
carries queued commands. The server stores one status blob per device and a web
page shows it with its age. The idea is right; the server is far more than we
need, and a static host cannot run it.

What to report (small, no secrets, no WiFi SSID, no location, no API keys):
random device ID (generated on first boot, not the MAC), firmware build +
version, installed asset versions, `resetReason`, last OTA outcome + error,
free heap / `stackLeft`, RSSI, uptime. Events: `update_started`, `installed`
(sent by the **new** image once proven), `failed(reason)`, `rolled_back` (sent
by the **old** image after revert, detected via NVS "attempted build" vs
running build).

Server-side options, depending on what the website can run:

| Option | Needs | Auth | Notes |
|---|---|---|---|
| A. Query-string beacon on the manifest GET (`manifest.json?d=…&fw=118&…`) | Static host + access to the access logs | None (spoofable) | Zero server code and zero extra requests, status rides the poll. Only suits "did it update?" checks, parsed from logs. |
| B. Small PHP/CGI script appending a JSON line (or SQLite) + a read-only status page | PHP/CGI on the host | HMAC of the body with a per-device secret | Best fit if available. ~60 lines. Dead-device detection = stale `last_seen`. |
| C. Third-party sink (Healthchecks.io, ntfy.sh, a webhook) | Account there | URL is the secret | Healthchecks gives "alert when it stops checking in" for free. Data leaves your site. |
| D. Cloudflare Worker + KV | Site on Cloudflare | HMAC | Free tier; more moving parts than B. |

**Decided (2026-12-17): the host runs PHP, so option B**, as a small admin app
that also takes the uploads (§6a). The device treats reporting as best-effort
(short timeout, never blocks or fails an update).

## 6a. The PHP server app (`server/`)

One small app, three jobs: serve the update files, accept signed releases,
show device status. It never needs to be trusted with code execution on the
walls, because devices verify everything themselves.

**The one rule that shapes it: the signing key never touches the server.**
If the upload page signed manifests, the web host would hold the key to every
wall, and a hacked site would mean hostile firmware. So signing stays local:

```
 your Mac                                   web host (PHP)
 ────────                                   ──────────────
 pio run  →  tools/ota_publish.py           admin page: "Upload release"
   builds manifest, hashes files,   ──zip─▶   1. verify signature (public key)
   signs with the private key,                2. check seq, hashes, sizes, names
   self-verifies, writes release.zip          3. stage files, then rename the
                                                 manifest into place LAST
```

The upload page is therefore a *validating drop box*, not a signer. It refuses
anything whose signature does not verify against the public key (the same key
as in the firmware), anything with a `seq` not above the live one, and any file
whose hash or size differs from the manifest. Consequence worth stating: a
broken release is fixed forward with a new build, not by "undoing" — devices
refuse a lower `seq` and a lower `build` by design.

**Layout** (docroot = `server/public/`, data outside it):

```
server/
  public/                 served as-is
    manifest.json, manifest.sig, fw/…, data/…   written by the upload step
    report.php            device status endpoint (POST, HMAC)
    admin/index.php       login, devices, releases, upload
  src/                    Manifest.php, Verify.php, Store.php (SQLite), Auth.php
  var/                    NOT web-served: flightwall.sqlite, staging/, config.php
  tests/                  plain PHP test script (runs under `php -S` locally)
```

**Admin pages** (one password, bcrypt/argon2 via `password_hash`, session
cookie `Secure; HttpOnly; SameSite=Strict`, CSRF token on every POST, login
throttling; HTTPS only; optionally Apache basic auth in front as a second lock):

- *Devices* (**multiple walls**, decided 2026-12-17; no email alerts, the page
  is the alert): sortable list, with stale and out-of-date walls floated to the
  top and summary counts (N current, N behind, N quiet) above it. Per device:
  id, editable label and notes, hide/forget button, last seen and its age (flagged stale after
  2 × the poll interval), firmware build, each asset's version against the live
  manifest (green current / amber behind), reset reason, last OTA result and
  error, RSSI, free heap, uptime. Click through for the event history
  (`installed`, `failed(reason)`, `rolled_back`) and a recent check-in trail.
- *Releases:* the live manifest, the previous releases, upload form, and which
  devices have picked up the current one.
- *Upload:* takes `release.zip` through the browser, **or** publishes whatever
  is waiting in `var/incoming/` (dropped there by SFTP/FTP or the cPanel File
  Manager, which sidesteps PHP's upload limits entirely, see §6b). Shows the verification
  result line by line before publishing, then one "Publish" button.

**Device endpoint `report.php`:** POST JSON, body capped (~2 KB), fields
type-checked and length-limited, header `X-Sig: HMAC-SHA256(body, report_key)`.
One shared report key (entered in the wall's config page) and a self-generated
device id; new ids appear automatically, and the admin can block an id that
should not be there. If one wall's key ever needs revoking on its own, the
upgrade is per-device keys issued from the Devices page; not needed to start.
The manifest's `firmware` becomes a map keyed by `target`, so walls built on
different boards share one release. This channel is advisory only: a leaked
key lets someone post junk status, never change what a wall runs. All device
data is HTML-escaped on output, rows per device are trimmed (keep ~500
check-ins), and requests are rate-limited per id.

**Storage:** SQLite via PDO (`devices`, `checkins`, `events`, `releases`);
fall back to JSON files if `pdo_sqlite` is missing.

**WARNING (2026-12-17): the web server is running PHP 5.x for this site, not
8.5.** The host's `error_log` for `diag.php` said `Unsupported declare
'strict_types'` and a parse error on a nullable type (`?string`); those messages
only come from PHP older than 7.0. The 8.5 setting seen in the hosting
dashboard does not apply to the `daleynet.co.uk` addon domain's `/flightwall/`
folder. Fix before building: cPanel → Software → **MultiPHP Manager**, tick
`daleynet.co.uk`, choose PHP 8.x; and look for a stale `AddHandler
application/x-httpd-php5…` line in `.htaccess` in `public_html/` or `flightwall/`.
Then confirm with a one-line `hello.php`.

**Root cause found (same day):** the site's `.htaccess` begins with
`AddHandler application/x-httpd-alt-php56___lsphp .php`, a CloudLinux "alt-php"
handler pinning the domain to PHP 5.6, which overrides what the dashboard shows.
The rest of that file (an `ANSIBLE MANAGED BLOCK` and a `DirectoryIndex`) is
host-managed and must be left alone. Safest fix, because the main site may rely
on 5.6: leave the parent `.htaccess` as is and put a one-line override in
`flightwall/.htaccess` only (`AddHandler application/x-httpd-alt-php85___lsphp
.php`, trying 84/83 if 85 is not a valid handler name on this host). That file is
host-specific, so it stays out of the repo.

**Host (as reported, not yet verified at the web server):** PHP 8.5 with `pdo_sqlite` and `zip`; a
directory outside the web root is available for `var/`; the app is served at
`https://www.daleynet.co.uk/flightwall/` (that is the manifest base URL the
firmware and `ota_publish.py` will use). PHP 8.5 is current, so the code can use
modern syntax freely, but it should still be run against the host's own PHP
(check `phpinfo()` or `php -v` there) since a local PHP may differ.

**Still to confirm on the host:** `openssl` extension (needed to verify
signatures; almost certainly present, check with `extension_loaded('openssl')`),
`upload_max_filesize`/`post_max_size` of at least 4 MB (firmware ~1.3 MB,
zipped), that the web root really is `/flightwall/` with `var/` beside it rather
than inside it, and that the host does not rewrite or cache `manifest.json` aggressively (ETags on
static files are fine).

## 6b. Host notes: 123 Reg Deluxe (researched 2026-12-17)

**Confirmed on 123 Reg's plan page:** Deluxe is cPanel hosting with 50 GB NVMe,
25 × 1 GB MySQL databases, 1 CPU and 1 GB RAM (shared), 25 FTP users, up to 10
sites, free SSL, daily automated backups, unmetered bandwidth subject to the
Acceptable Use Policy, and cPanel "resource controls" on CPU, memory and I/O.
No root-level apps.

**Not confirmed (the help pages would not load for us):** SSH/SFTP, cron,
how PHP limits are changed, `.htaccess` behaviour, the WAF rules, and what the
backups cover. 123 Reg's blog says its shared Linux hosting offers SSH, cron,
`php.ini` customisation and `.htaccess`, but not for which tier. Check in
cPanel (Advanced → Terminal / Cron Jobs; Software → MultiPHP INI Editor), and
let `diag.php` report the PHP values.

**Learned from the host's Apache error log (2026-12-17):** the site is an
*addon domain*, so its web root is `<home>/additional_domains/daleynet.co.uk/public_html/`
and `/flightwall/` sits inside it; `var/` can go beside `public_html` (inside
`additional_domains/daleynet.co.uk/`) or in the home directory, both outside
the web root. The server is Apache (the `autoindex` module, per-thread log
format), so `.htaccess` is honoured, and directory listing is already off
(`Options -Indexes`), so `/flightwall/` returns an error until it has an
`index.php`. PHP errors may go to an `error_log` file in the script's own folder
rather than into this Apache log.

**`diag.php` results (2026-12-17, after the PHP fix): everything passes.**

| Item | Result |
|---|---|
| PHP | 8.5.13 under **LiteSpeed** (`Apache`-compatible, so `.htaccess` works); `.user.ini` is honoured |
| Extensions | `pdo_sqlite`, `zip`, `openssl`, `hash`, `json` plus `sqlite3`, `mbstring`, `curl`, `fileinfo`, `pdo_mysql` |
| Signature check | PHP's `openssl_verify` accepts an `openssl`-CLI ECDSA P-256 signature and rejects a tampered message. OpenSSL is 1.1.1w (past its own end of life, but irrelevant to P-256 verification) |
| Limits | `upload_max_filesize` 30 MB, `post_max_size` 32 MB, `memory_limit` 128 MB, `max_execution_time` 30 s, no `disable_functions`, no `open_basedir` |
| SQLite | 3.55.0; create/insert/select fine; a competing writer is refused correctly; default `delete` journal (WAL also works, not needed) |
| Filesystem | `flock` and `rename` work everywhere probed |
| `var/` location | `/home/…/additional_domains/daleynet.co.uk/flightwall-var`, beside `public_html`, outside the web root, writable |

Consequences: **browser upload of a release zip is comfortably within limits**,
so the `var/incoming/` + SFTP route (item 1 below) becomes an optional
convenience, not a necessity; `var/` is settled; no change to the SQLite
design. The Mac `curl` tests also **passed**: a JSON POST with a
`FlightWall/118` User-Agent got through the host firewall intact over HTTP/2, a
4 MB multipart upload was received whole, and a TLS-1.2-only connection returned
200. Still untested: a real ESP32 (a different TLS fingerprint from curl, so
the firewall could in principle treat it differently; check in phase 2/5).
There is no PHP on the dev Mac, so server code can only be exercised on the
host (or after installing PHP locally).
The PHP handler override lives in `flightwall/.htaccess` (host-specific, not in
the repo); `diag.php` and `v.php` must be deleted from the host afterwards.

What this changes in the plan:

1. **Do not depend on PHP's upload limits.** Shared hosts commonly default to
   2 MB, and a release (~1.3 MB firmware plus tables) can exceed that. Hence the
   `var/incoming/` path above. Better still, `ota_publish.py --upload` pushes
   the release over SFTP/FTPS to `incoming/` using a **dedicated cPanel FTP
   account whose home is only that folder** (least privilege; credentials in
   the Keychain). Then "Publish" in the admin page verifies and goes live.
2. **Do not depend on cron.** Pruning old check-ins and events happens
   opportunistically inside `report.php` (a cheap `DELETE` every Nth report).
   Staleness is computed when the page loads. This also fits "no email alerts".
3. **Keep every request cheap.** One shared CPU and I/O limits mean `report.php`
   does one small SQLite write and returns; manifest and firmware are static
   files (served by the web server with `ETag`, never through PHP). Walls poll
   with jitter. The traffic for a handful of walls is trivial, but a throttled
   PHP process would show up as failed reports, so reports stay best-effort.
4. **SQLite caveat and MySQL option.** Use `PRAGMA busy_timeout`, keep the
   default rollback journal (WAL can misbehave on network-backed storage), and
   keep `var/` outside the web root. All data access goes through one `Store`
   class on PDO, so switching to the plan's MySQL databases is a contained
   change if locking or backups ever bite.
5. **WAF / ModSecurity can reject odd clients.** ESP32 requests should send a
   real `User-Agent` (`FlightWall/<build>`), `Content-Type: application/json`
   and a small, plain body. Test `report.php` and the manifest fetch from a real
   wall early (phase 2/5), not just from curl; a 403 from the host's firewall is
   indistinguishable from our own 403 unless the log says which.
6. **Free SSL (AutoSSL) certificates rotate**, which confirms the
   signature-not-pinning decision: a pinned certificate would break the walls
   every renewal. Fetch `https://` directly (no redirect-following needed) and
   check the host does not insist on TLS 1.3 only (mbedtls on the ESP32 speaks 1.2).
7. **Backups:** daily backups likely cover the home directory, so `var/` (database,
   releases) should be included, but confirm that cPanel's backup covers files
   outside `public_html`. The signing key's backup is separate and stays off the
   host. Releases are reproducible from the Mac, so losing the host's copy costs
   an upload, not data.
8. **Admin lock:** cPanel **Directory Privacy** gives HTTP basic auth on
   `/flightwall/admin/` in two clicks. Use it as the outer lock in front of the
   app's own login.
9. **Every entry script starts with a PHP-5-safe guard.** The 2026-12-17 mix-up
   showed that a too-old PHP fails as a bare HTTP 500 with no explanation,
   because modern syntax is a parse error for the whole file. So `index.php`,
   `report.php` and the admin entry points are tiny files using only old syntax:
   check `PHP_VERSION_ID >= 80100`, print a clear message if not, and only then
   `require` the real code. (`report.php` returning a readable error also shows
   up in the wall's status log.)
   **PHP version is a dashboard setting** (hosting dashboard → Server → PHP
   version). The app states its minimum (8.1) and `diag.php` shows the running
   version, so an upgrade or downgrade by the host does not silently break it.
10. **AUP:** serving our own firmware and data files to our own walls is well
    within normal use; no change needed, but avoid exposing the files as a
    public download service (manifest and files unlisted, directory listing off).

Local first: add `GET /api/status` on the config server with the same fields
(we have none today); it is needed for hardware testing regardless.

## 7. Phases

0. **Prereqs:** `server/public/diag.php` (written 2026-12-17, untested: no PHP on
   the dev Mac) run once on the host (PHP limits, `disable_functions`,
   SQLite version, writable `var/`, SSH/cron presence) and a dummy
   manifest/POST smoke test from curl with a firmware-style User-Agent; version stamping script; `/api/status`; override
   `verifyRollbackLater()` + proving window (this alone makes cable updates
   safer to test); decide TODO #10.
1. **Signing + publishing tool:** keypair, manifest builder/signer, self-verify,
   host-side tests; unit tests for the manifest/version rules in native env.
2. **Firmware OTA** from a manifest (the signing public key is already recorded in
   `firmware/config/OtaSigningKey.h`, checked against the private key on
   2026-12-17; phase 2 includes it, and adds a second offline backup key slot): signature check, `seq`, target gate, slot
   install, rollback. Hardware tests: genuine update; tampered image refused for
   the *right* reason (the reference's first tamper test passed for the wrong
   one); wrong-target; replayed older `seq`; power pulled mid-download; new image
   that cannot reach WiFi rolls back.
   **Built 2026-12-17, hardware-tested 2026-12-18 (233 native tests pass):**
   `core/OtaUpdater.{h,cpp}` + `utils/OtaManifest.h`. Manual only: the config page's
   "Firmware updates" card has the manifest address, **Check now** and **Install**
   (`GET/POST /api/ota`); polling is phase 4 (below). Checks, in order: signature (mbedtls, primary
   key then the backup slot in `OtaSigningKey.h`, which is empty until you make a second
   key) -> format -> `seq` not below the NVS floor (a verified manifest raises it) -> this
   board's entry (`NoTarget` if absent) -> `fw/` file name safe, hash/size well-formed,
   fits the slot -> build newer (never downgrades) -> not a build already rolled back ->
   `min_prev_build`. Install: image header must be 0xE9 + chip id 0 before the slot is
   opened; streamed into the other slot while SHA-256 is computed; hash must equal the
   signed one before `Update.end()` makes it bootable; refused while the running image is
   still on probation (its predecessor is the rollback target). Remembers the attempted
   build in NVS; at the next boot it records `installed`, or `rolled_back` (and then never
   offers that build again; the attempt stays on record as `proving` until the new image has
   proved itself, so a revert can be recognised by the old image). A boot-time self-test verifies a built-in known-good signature
   and rejects a flipped bit and the real key, and disables updates if the mbedtls path is
   broken (vector made by `tools/gen_ota_selftest.py`, checked independently with openssl).
   Both results show in `/api/ota`, `/api/status` (`ota` summary) and the log.
   Open: plain-HTTP manifests are not supported (the shared client is HTTPS-only);
   no status reports yet (phase 5 device side); the data files and logos are phase 3.
   **Wall test 2026-12-18** (throwaway key compiled in, local HTTPS host on the Mac,
   builds 1000-1004 via a temporary build-number override; the wall was then cable-flashed
   back to a normal build and its OTA state cleared). All passed: bad signature refused;
   release with no image for this board refused; older build and same build refused;
   replayed lower `seq` refused; tampered image (valid signature) downloaded in full and
   refused on the SHA-256 mismatch with the old image untouched and no reboot; genuine update
   installed, rebooted into the other slot and proved itself; new image reset before
   proving was rolled back by the bootloader and recorded `rolled_back` with `bad_build`, then
   not offered again; download interrupted by a board reset left the old image running and
   a later genuine update installed cleanly. Found and fixed by the test: the new image used
   to record `installed` at its first boot, so after a revert the old image had no record of
   the attempt. Not tested: a physical power cut (a reset stood in for it), the first-boot
   panic path, and a manifest host that is down for long. The test rig (key swap, build
   override, HTTPS host, case builder) was throwaway and is not in the repo. NOTE for any
   wall used in such a test: the anti-replay floor is stored in NVS and never goes down, so
   clear it (or keep release `seq` above it) before pointing the wall at the real host.
3. **Data files:** per-file update with temp/rename, format and `min_fw` rules,
   self-repair; then logos via `logos.idx`.
   **Built 2026-12-18; 252 native tests pass; hardware-tested the same day (results at the end of this item):**
   `utils/OtaData.h` (rules, native-tested), `core/OtaDataJob.{h,cpp}` (the work), a separate
   **Update data files** button and `POST /api/ota {"action":"install_data"}`. Decisions made
   while building it:
   - *Out of date = the local file's SHA-256 differs from the signed one* (or the file is missing
     or short). So `ver` is not stored in NVS: hashing the file also repairs a half-written
     file after a power cut, and costs one read of ~230 KB per check. A release is the
     authority: a different local file is replaced, including one put there by `uploadfs`.
   - Only the five known tables (`aircraft`, `airlines`, `airports`, `iata`, `owners`) are taken,
     and the local path is always `/<name>`: the manifest never chooses it. An unknown name is
     ignored; a format this firmware cannot read, or `min_fw` above the running build, is left
     alone with a note on the page.
   - *Firmware goes first:* the data button is off while a firmware update is on offer or the
     running image is still on probation (a rollback to older firmware must not meet newer
     tables).
   - *Replace by rename* when the filesystem has room for both copies (whole 4 KB blocks plus
     8 KB spare); otherwise **verify first**: download once only to hash it, then delete the old
     file and write the second download. The two big tables take this path today (60 KB free).
     A power cut in that window leaves the table missing, which its store treats as disabled,
     and the next update restores it. A table that could not fit even alone is refused untouched.
   - *Logos* stay individual files. The signed index (6 KB, hash in the manifest) is diffed
     against the hashes of the local `/logos/*.bin`; only differing ones are fetched, each
     checked against its 128-bit prefix, written to a temp file and renamed. A new logo needs a
     free block, so a full filesystem stops the job with a message and leaves the rest pending.
     **Logos missing from the index are not deleted** (non-destructive; revisit if space matters).
   - Work runs on the loop task a few seconds at a time (the display keeps being served); the
     web task only reads a lock-protected snapshot. Installed tables are reloaded without a
     reboot through each store's `initialize()`. The display may keep a logo it already
     decoded until it is next evicted.
   - **Wall test, 2026-12-18** (throwaway key, local HTTPS host, build 1100): identical data →
     "up to date"; a changed table, a changed logo and a new logo installed and the stores
     reloaded without a reboot (small table by temp+rename, `airports.bin`/`iata.bin` by verify
     first, including with exactly the 8 KB spare left); a tampered table, a table shorter than
     signed, a tampered logo and a 404 logo were each refused with the old file kept; a table with a
     wrong magic or a header version different from the signed `fmt` refused after download; an
     unsupported `fmt` and a `min_fw` above the running build left alone with a note; an
     oversized table refused untouched; a full filesystem stopped the logo job cleanly (12–13
     logos added, the rest pending); a firmware update on offer disables the data button; a reset
     after the old table was deleted left it missing, and the next check showed "missing" and
     restored it. **Three defects found only on hardware, all fixed:**
     1. *fd 0.* Something in the HTTPS teardown calls `close(0)`; on this device stdin is
        already closed, so LittleFS hands fd 0 to the next file opened, and the stray close
        killed the file before our own `fclose`: the last block was never committed, the file
        was truncated, and Arduino's `File::close()` hides the error. Fix: an empty placeholder
        file opened first takes fd 0; tables are written with stdio so the `fflush`/`fclose`
        results are checked; every written file is read back and hashed before it is trusted.
        Any other code that holds a LittleFS file open across an HTTPS request has the same hazard.
     2. *No C++ exceptions in this build:* a `std::string` that had to grow while a TLS session
        held the heap threw `bad_alloc`, which aborts the device. Small downloads now go into a
        buffer taken with `malloc` before the connection opens.
     3. *TLS needs two 16 KB blocks at once;* the 2nd/3rd connection of a check sometimes failed
        for want of memory. The logo index/logo fetch now drops the session and retries once.
        The manifest and signature fetches in `OtaUpdater` do not retry yet (a failed check
        is repeated by pressing Check again).
     Not exercised: an interrupted *logo* write, the display showing a replaced logo, a real
     (non-rig) host with HTTP/1.1 keep-alive over a long run.
4. **Polling + config UI:** interval, jitter, 304 handling, install window.
   **Built 2026-12-18; 274 native tests pass; hardware-tested the same day (results at the end of this item):** `utils/OtaSchedule.h`
   (the rules, 22 native tests), polling and auto-install in `core/OtaUpdater.cpp`, conditional
   GET in `utils/HttpJson`, a settings block in the "Firmware updates" card
   (`POST /api/ota {"settings":{auto,interval_h,when}}`, stored in the `ota` NVS namespace).
   Decisions made while building it (the two open questions were settled as *defaults*, both
   changeable on the page):
   - *Poll interval:* 12 h, range 1-168 h, +-10 % jitter. First check 10 min after boot plus up to 2 min
     of spread, so walls that lost power together do not arrive together.
   - *Auto-install:* a four-step setting, **default "check, and tell me"** (installs nothing):
     off / check only / + data files and logos / + firmware. Nothing installs by itself until the
     user picks 2 or 3 on the page.
   - *Install window* (applies to automatic installs only; the buttons always work): default
     "when the wall is quiet" = the night window is on, or no flight is on show; the other choice is
     "as soon as it is found". The night window is the existing night-mode setting; if night mode is
     off, quiet means "no flight on show".
   - *Once per release:* an automatic install is tried once per manifest `seq`; if it fails it waits
     for a new release or a button press (no loop of failing downloads). Firmware goes first, data
     follows at the next poll after the new image has proved itself. Never while on probation.
   - *Failures back off* 15, 30, 60, then 120 min (the existing `SourceBackoff`), never beyond the
     interval; not being on WiFi retries in a minute and is not a failure. An image on probation
     retries every 2 min instead, because its life depends on it.
   - *Proof by manifest check:* a signature-verified manifest fetch counts as the proof a new image
     owes the bootloader (`OtaUpdater::channelProved()`, used in `main.cpp`), because the flight
     fetch is suppressed with the screen off at night and a night install would otherwise be rolled
     back at the 15 min deadline for nothing. An image on probation therefore checks about 90 s after
     boot rather than 10 min. This is a weaker proof than a flight fetch (it shows the network, TLS,
     DNS and the signature path work, not the flight sources), and it is also given by a replayed old
     manifest; rollback guards against broken images, not against a hostile network.
   - *304:* an automatic poll sends `If-None-Match` / `If-Modified-Since` from the last manifest that
     verified **this boot** (kept in RAM only, never in NVS) and on 304 skips the signature, the
     data check and the install decision: the old offers stand. "Check now" always reads
     everything, and is the way to re-hash the local data files after a cable `uploadfs`. The host's
     own ETag/Last-Modified is used (Apache sends them for static files; the `no-cache` header in
     `htaccess.sample` still allows revalidation).
   - *Manifest and signature fetches now use the malloc'd buffer and retry once* (`core/OtaBuf.h`,
     shared with the data job), closing the gap noted under item 3.
   - **Wall test, 2026-12-18** (throwaway key, local HTTPS host, builds 1200-1204 via the build
     override, timers temporarily shortened so that 1 "hour" = 1 minute, first check 30 s after boot).
     Passed: first automatic check after the address was set; later polls sent `If-None-Match` and
     `If-Modified-Since` and got 304 (and "Check now" always did a full read); a host with no validators
     was polled in full each time; host down: failures counted and the wait grew 20 s, 40 s, then held at
     the interval cap, and the next good poll cleared it (a 304 with the saved validators); a bad signature
     was REFUSED with the same back-off and no validators kept, and a good release afterwards was
     accepted; mode "off" made no request at all in 150 s; mode "check only" saw build 1201 on offer over
     several polls and never installed it; a closed install window ("will install when the wall is
     quiet", flights on show) held the install across polls, and opening the night window started the
     install within a minute; **automatic firmware install** of 1201, 1202 and 1203 end to end
     (download, hash, reboot into the other slot, proving, `installed`); **proof by the manifest check**
     with the flight-fetch proof disabled in the test image (`marked valid` 110 s after boot, then the
     waiting data table installed); automatic data install (a table and two logos) once per release; a
     tampered table was tried once, refused with the old file kept, and **not retried** on the following
     polls while the logo in the same release was installed; "data files only" mode installed a table
     while a firmware offer was pending and did not install the firmware.
   - **Defects found only on hardware, all fixed:** (1) *the 8 KB manifest buffer I took before the
     connection left no room for a TLS session* (largest free block is ~45 KB and a session needs
     two 16.8 KB pieces): connects failed with "SSL - Memory allocation failed" and an old image could
     not even check, and the failed polls then also kept offering an install. Now 4 KB, the signature
     buffer is taken after the session is up, unused tail is given back before the next request, and
     the connection is kept for the signature and the logo index instead of reconnecting (one
     handshake per check). (2) After a failed poll a later 304 left the old failure message on the
     page; it now restores the message of the last verified check, and that message is updated by a
     data install, which also says when a firmware offer is still standing. (3) "Data files only" mode
     was blocked by a pending firmware offer it was not going to install (the page's button keeps
     firmware first). Also seen, not changed: the first check after every boot reads everything
     (the validators are RAM-only), and a full check takes ~30 s because it hashes every logo, during
     which the loop task, and so the display, does not update.
   - Not exercised: a probation image whose check fails (the 2-minute retries are native-tested only),
     the check-interval jitter over a long run, a physical power cut during an automatic install, and a
     real host (Apache ETag/Last-Modified) rather than the Python one. The config page's settings
     controls were used through `POST /api/ota` only, not clicked.
     The wall was then returned to a normal build (117) with the original data files, OTA state cleared
     (seq 0, no address) and the night-mode settings restored.
5. **PHP server app** (§6a), buildable in parallel with 2–4 since it only needs
   the manifest format: release verifier + upload, `report.php`, device and
   release pages, PHP tests including a bad-signature and a replayed-`seq`
   upload. Then the device side: status report + event reports, and `tools/
   ota_publish.py --upload` (the zip itself is already emitted).
   **Server side built 2026-12-17** (`server/`, see `server/README.md`; 164 PHP
   assertions pass under PHP 8.5.8 locally, including two releases signed by the
   real Python tool). Not yet run on the host. What it does and does not do:
   - Built: verifier (port of `verify_dir`), safe unzip, stage/preview/publish with
     the manifest last, refusal to overwrite a live file with different bytes,
     `report.php` (HMAC, typed/clamped fields, per-wall rate limit, device cap,
     opportunistic pruning), admin login with throttling and CSRF, walls list
     (quiet / behind / up to date), wall detail (label, notes, hide, block, forget,
     event trail), releases page, upload and `var/incoming/`, `setup.php`.
   - The `events` table in the sketch became one `checkins` table with an `event`
     column; a wall's current state lives on its `devices` row.
   - Not built: pruning of old release files from the host; per-wall report keys;
     any push to the walls (they poll).
   - Report wire format is fixed in `server/src/Report.php`; the firmware reporter
     (phase 2/4) must match it: `id` 16–32 hex, `X-Sig` hex HMAC-SHA256, 4 KB cap,
     events `poll|boot|update_started|installed|asset_installed|failed|rolled_back`.
   **Device side and `--upload` built 2026-12-18, hardware-tested 2026-12-19 against a local copy of the real
   PHP server** (301 native tests pass, the ESP32 image builds at 87.4% of a slot; results in `OTA-RUNBOOK.md` section 8):
   - `utils/OtaReport.h` (pure, 27 native tests): the JSON body and the outbox. The body is
     `{id, event, detail?, fw, image, boot, heap, wifi, fs, assets, logos, ota}` with integers only
     and never more than 4096 bytes (assets are dropped first when it is tight). Privacy: it holds no
     WiFi name, address, location, flight data or key. `id` is 32 random hex characters made once
     and kept in NVS, not the MAC.
   - The outbox holds six reports, sends one per 6 s at most, coalesces polls, and retries a failure
     after 60 s doubling to 15 min. A routine event is dropped after six failures; `installed` and
     `rolled_back` are never dropped and are also stored in NVS (`pev`/`pdet`) until the server has
     them, so a reboot cannot lose them.
   - `core/OtaReporter.{h,cpp}`: the report key (8-64 characters) and device id in NVS namespace `ota`
     (`rkey`, `devid`); HMAC-SHA256 with mbedtls into the `X-Sig` header; POST to `report.php` in the
     manifest's folder through `HttpJson` (now with a `postBody` option), 5 s connect and 8 s total
     timeout. **Off until a key is saved**: no key, no events queued, no requests. A 401 stops
     sending until a new key is saved; 403 backs off; 400/413 drop that report; 429, 5xx and
     transport errors back off; low heap (< 45 KB largest block) or no WiFi waits 30 s. A report
     never delays an update, and `update_started` is flushed once just before the reboot.
   - Events sent: `boot` (once, after a key is set), `poll` after each verified manifest check
     (detail "update available" / "data files behind" / "up to date"), `update_started`, `installed`,
     `asset_installed`, `rolled_back`, and `failed` (an install or data failure, or a manifest whose
     signature did not verify). `OtaDataJob::versions()` gives the signed version of each table
     that matches the local file, 0 for one that is behind, and the logo-set version.
   - The body was cross-checked against the real PHP `Report::clean` (a full 474-byte `failed` event
     and a bare `boot`; every field accepted, none dropped). The HMAC itself was not (the device
     uses mbedtls).
   - Config page: key field with Save and Remove, the device id, status and queue length;
     `POST /api/ota {"report_key": "..."}` (empty removes it). `/api/ota` shows a `report` object.
   - `tools/ota_publish.py upload ZIP --server URL` (and `release --upload URL`): signs in to the
     admin site, uploads, reads the server's own verification, publishes on a yes (or `--yes`). It
     drives `curl` with the options on stdin, so the password (`$FLIGHTWALL_ADMIN_PASSWORD` or a
     prompt) never appears on a command line; plain http is refused except for localhost. Tested
     against the real PHP admin on PHP's built-in server (11 tests: publish, decline, wrong password,
     wrong-key release rejected, same `seq` twice, a second release, `release --upload`, no password in argv).
   - **Wall test, 2026-12-19** (throwaway key; PHP built-in server with the real `report.php` and admin
     code behind a Python TLS front; builds 2000 and 2003 via the build override; releases published
     with `ota_publish.py upload`). Passed: reports accepted with the device's HMAC and shown on the Devices
     page; a wrong key gave one 401, a clear message and silence until a new key; a 503 outage retried at
     +62 s and +120 s with the rest of the wall unaffected; `poll` / `update_started` (40 s before the reboot) /
     `boot` / `installed` / `poll` for a real install; `rolled_back` for an image that restarts before proving
     itself, kept through a hard reset while the server was unreachable and delivered afterwards;
     stack headroom unchanged (4,956 B); the config page's key controls clicked in a browser.
   - **Rig mistakes (not firmware faults):** the cable upload rebuilt without the build override (wall on
     118, which made release 1 a genuine update); a crash hook set to fire at 20 s never rolled back
     because the flight-fetch proof marks an image valid within ~9 s, leaving a valid image in a restart
     loop (recovered by writing the 2000 image into app0 over the cable); the hook now fires on the first loop pass.
   - **Seen, not fixed:** one stretch of ~6 minutes in which no TLS session could be opened (flight feeds
     too; largest block 32 KB, a session needs two 16.8 KB blocks), before any report was due. Not
     reproduced in 15 minutes from a fresh boot. Not A/B-tested against the pre-reporting firmware.
   - Still to prove: the real host, the real key and the first real release (runbook section 8).
6. **Docs + first real release**, then bootstrap: a one-off cable flash is
   required to get the first OTA-capable image onto the wall (and per
   `reflashing-trips-the-wifi-rescue-hatch`, expect the setup portal after it).
   **Written 2026-12-18: [`OTA-RUNBOOK.md`](OTA-RUNBOOK.md)** (host setup, bootstrap flash, wall settings,
   the release routine, recovery table, the checklist of what is not yet proven). **The first real
   release is not made**: it needs the real signing key, which stays with you. A rehearsal with a
   throwaway key (`keygen`, `release --allow-dirty`, `verify`; 172 logos, five tables and a 1.3 MB
   firmware made a 1.07 MB zip) ran clean, and the runbook's commands are the ones that were run.

## 8. Open questions

1. ~~Host capabilities~~ **Settled** by `diag.php` (§6b): PHP 8.5.13, SQLite,
   zip, openssl, 30 MB uploads, `var/` location, and the Mac `curl` tests
   (firewall, 4 MB upload, TLS 1.2). Only a real-ESP32 test remains.
2. Is a 6–24 h poll fine, or should critical firmware fixes arrive faster?
3. Logos: keep individual files (single-logo updates, wastes ~340 KB) or pack
   them (TODO #10) and update the pack whole, or per-record in place?
4. ~~One board or several~~ Manifest carries firmware per `target` (map), so
   mixed boards are possible; the build/publish tool starts with `esp32dev` only.
   Do any of the walls use a different board?
5. Auto-install by default, or notify-only until the user presses a button?
6. Is a rolled-back or failed update worth surfacing on the panel itself?
7. ~~Where to sign~~ **Decided:** signed on the Mac, uploaded as `release.zip`;
   the host never holds the key.
8. ~~How many walls~~ **Decided:** several. Devices page designed for it (§6a).
   Open follow-on: should a wall be able to follow a different channel
   (`stable`/`beta`) from the others? Deferred; the manifest field exists.
9. ~~Stale-device alerts~~ **Decided:** no email; the admin page is the alert.
10. `owners.bin` is celebplanes.com data whose terms forbid redistribution, and a
    file on the web host is fetchable by anyone who has its URL (the folder has
    no listing, but a URL is not a secret). Options: accept that (small personal
    use, unlisted URL); or gate `data/owners-*` behind a download key the wall
    sends (the same HMAC key as status reports, checked by a small PHP script
    in front of that one folder); or leave it out of OTA. Decided for now:
    published as an optional asset; revisit before anyone else knows the URL.
