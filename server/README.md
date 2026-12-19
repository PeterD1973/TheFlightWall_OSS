# FlightWall update server

A small PHP app for the OTA system in [`docs/OTA-PLAN.md`](../docs/OTA-PLAN.md). It does three jobs:

1. **Serves the release files** the walls download (`manifest.json`, `manifest.sig`, `fw/`, `data/`). These are plain
   static files written into the public folder; the web server serves them, not PHP.
2. **Takes releases.** You build and sign `release.zip` on your Mac with `tools/ota_publish.py`; the admin page
   verifies it (signature against the public key, sequence number, every size and SHA-256, safe file names) and,
   when you press **Publish**, puts the files live with the manifest last.
3. **Shows device status** for any number of walls: who is current, who is behind, who has gone quiet, and what
   each last reported (`report.php`).

**The signing key never goes near the server.** The server holds only the public key (`src/public_key.php`, the
same key compiled into the firmware). A hacked site can therefore publish nothing the walls will accept, and
the report channel is advisory: a leaked report key lets someone post junk status, never change what a wall runs.

Needs PHP 8.1+ with `openssl`, `pdo_sqlite` and `zip`. No Composer, no cron, no database server.

## Layout

```
server/
  public/                   -> upload into the web folder (public_html/flightwall/)
    report.php              device status endpoint (POST, HMAC-signed)
    admin/index.php         the admin site
    setup.php               one-off: writes config.php, then you delete it
    htaccess.sample         lines to MERGE into the host's .htaccess (never overwrite it)
  src/                      -> upload into <app folder>/src, OUTSIDE the web root
  config.sample.php         what config.php looks like
  tests/run.php             the test suite;  tests/make_fixture.py regenerates its Python-signed fixtures
```

On the daleynet host the app folder is `.../additional_domains/daleynet.co.uk/flightwall-app/`, beside `public_html`.
It ends up holding `src/`, `config.php` and `var/` (SQLite database, staging, `incoming/`, release history, sessions).
`var/` is created on first use. If you use another location, set `FLIGHTWALL_APP` with `SetEnv` in `.htaccess`.

## Installing on the host

1. In cPanel's File Manager, create `flightwall-app/` beside `public_html/` and upload the contents of `server/src/`
   to `flightwall-app/src/`.
2. Upload `server/public/report.php`, `admin/index.php` and `setup.php` into `public_html/flightwall/`. Keep the existing
   `flightwall/.htaccess` (it holds the PHP 8.x handler override); merge anything wanted from `htaccess.sample` by hand.
3. Before uploading `setup.php`, edit `SETUP_KEY` in it to a long random string. Open `.../flightwall/setup.php?key=THAT-STRING`,
   choose the admin password and poll interval, and press the button. It writes `flightwall-app/config.php` and shows the
   **report key once**. (It is also in `config.php`.)
4. **Delete `setup.php`** (and `diag.php`, `v.php`) from the host.
5. Sign in at `https://www.daleynet.co.uk/flightwall/admin/`. Optional second lock: cPanel -> Directory Privacy on `flightwall/admin`.

The admin pages refuse plain HTTP. Sessions last two hours idle; five wrong passwords from one address lock it out for 15 minutes.

## Publishing a release

```bash
cd firmware && ~/.platformio/penv/bin/pio run -e esp32dev      # builds the image and stamps fw_version.json
cd .. && python3 tools/ota_publish.py release                  # signs locally; writes dist/ota/releases/NNNN/ and a .zip
```

Then either let the tool do it (`python3 tools/ota_publish.py upload dist/ota/releases/flightwall-release-NNNN.zip --server
https://www.daleynet.co.uk/flightwall/admin/`, or `release --upload <url>`; it signs in, uploads, shows what the server
verified and asks before publishing), or **Upload** the zip on the admin page, or copy it into `flightwall-app/var/incoming/` (SFTP / File Manager) and
press **Check** next to it. The next screen shows what the release contains and whether it verifies. **Publish** makes it live.
Nothing changes until then, and a rejected release leaves nothing behind.

Things the server will refuse, by design:

- a signature that does not verify against the public key
- a `seq` that is not above the live one (so a replayed old release does nothing; **fix a bad release forward** with a new build)
- any file whose size or SHA-256 differs from the manifest, or an unsafe or duplicate file name in the zip
- a file name that is already live with different bytes (published files are immutable; new content gets a new name)

Old files stay on the host after a new release (walls mid-update may still want them). There is no pruning yet.

## Device reports

`POST report.php` with a JSON body of at most 4 KB and the header `X-Sig: <hex HMAC-SHA256(body, report_key)>`.
The body is documented at the top of [`src/Report.php`](src/Report.php). Notes for the firmware side:

- `id`: 16-32 lowercase hex characters, generated once on first boot (not the MAC).
- `event`: `poll` (default), `boot`, `update_started`, `installed`, `asset_installed`, `failed`, `rolled_back`.
- Send `User-Agent: FlightWall/<build>` and `Content-Type: application/json`; the host's firewall can reject odd clients.
- Treat it as best effort: short timeout, never let a failed report block or fail an update.
- Limits: a routine poll within 5 s of the last is refused (429); 120 reports an hour per wall; 200 walls in total (`max_devices`).
  Rows are pruned as reports arrive (300 polls and 1000 rows per wall), so no cron job is needed.

A wall is **quiet** after twice the configured poll interval with no report, and **behind** if its firmware build,
any reported data-file version, or its logo version is below the live manifest's.

## Tests

```bash
php server/tests/run.php
```

Self-contained: throwaway keys, temp folders, and PHP's built-in web server on a random local port for the HTTP section.
It includes two releases signed by the real `tools/ota_publish.py` (fixtures with a throwaway key), which proves the PHP
verifier accepts what the Python tool signs. After changing the manifest format, regenerate them with
`python3 -I server/tests/make_fixture.py`.
