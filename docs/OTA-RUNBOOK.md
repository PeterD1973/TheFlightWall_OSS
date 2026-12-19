# OTA runbook: the first release, and every release after it

This is the practical companion to [OTA-PLAN.md](OTA-PLAN.md) (the design) and [server/README.md](../server/README.md)
(the PHP host). It is written so each step can be done in order, with a check after it.

**Status (2026-12-19).** Phases 0 to 5 are hardware-tested against a local copy of the real PHP server. Nothing has yet been
run against the real host or with the real signing key. Section 8 lists what has been proven and what has not.

## 0. The pieces, and who holds what

| Thing | Lives | Notes |
|---|---|---|
| **Private signing key** | `~/.flightwall/ota-signing-key.pem` on your Mac, plus an offline backup | Never copied to the host, the repo, a chat or a build machine. Lose it and every wall needs a cable. |
| Public signing key | compiled into the firmware (`firmware/config/OtaSigningKey.h`) and `server/src/public_key.php` | Safe to publish. `php server/tests/run.php` checks the two agree. |
| Release files (manifest, firmware, tables, logos) | `https://www.daleynet.co.uk/flightwall/` | Anyone with a URL can fetch them. `owners.bin` is the sensitive one (open question 10 in the plan). |
| Admin password hash, report key | `flightwall-app/config.php` on the host, outside the web root | The report key is also typed into each wall. |
| Wall's settings | the wall's NVS (`ota` namespace): manifest address, report key, device id, mode, interval, and the anti-replay `seq` floor | Survive a cable flash, die with an NVS erase. |

The host only ever **verifies**. The release zip is built and signed on the Mac.

## 1. One-time: put the server on the host

Follow [server/README.md](../server/README.md), "Installing on the host". In short: upload `server/src/` to
`flightwall-app/src/`, upload `report.php`, `admin/index.php` and `setup.php` into `public_html/flightwall/` (keep the
existing `.htaccess`, it holds the PHP 8.x handler), run `setup.php?key=...` once, **write down the report key it shows**,
then delete `setup.php`, `diag.php` and `v.php`.

Check: `https://www.daleynet.co.uk/flightwall/admin/` shows a sign-in page and the password works. The Devices page is empty.

## 2. One-time: the bootstrap flash (a cable is needed once)

A wall can only update itself if it already runs an OTA-capable image, so the first one goes in over USB. The wall on the
bench (build 117 at the last count) is already OTA-capable, so for that wall this section is only about **which build you
leave on it** and **clearing leftovers from testing**.

1. Make sure the public key in `firmware/config/OtaSigningKey.h` is the real one:
   ```bash
   python3 tools/ota_publish.py pubkey          # prints the public half of ~/.flightwall/ota-signing-key.pem
   ```
   It must match the key in the header. (Tests that used a throwaway key swap this file; `git diff firmware/config/` must be empty.)
2. Commit everything that should be in the release. A working tree with uncommitted changes builds as `...-dirty`, and
   the release tool refuses to sign a dirty build. The build number is the commit count, so every commit raises it.
3. Build and flash, from `firmware/`:
   ```bash
   ~/.platformio/penv/bin/pio run -e esp32dev -t upload
   ~/.platformio/penv/bin/pio run -e esp32dev -t uploadfs      # only if the data files changed
   ```
   Expect the **WiFi setup portal** after reflashing (three short boots wipe the credentials; leave at least 60 s between
   boots, and remember that opening the serial monitor resets the board).
4. If the wall had been running an OTA-installed image it may keep booting the other slot, because a cable upload writes
   only the first one. Erase the boot-choice record first:
   ```bash
   ~/.platformio/penv/bin/python ~/.platformio/packages/tool-esptoolpy/esptool.py --chip esp32 \
     --port /dev/cu.usbserial-20140 --baud 460800 erase_region 0xe000 0x2000
   ```
5. **A wall that ever accepted a release signed with a throwaway key has a raised `seq` floor** in NVS, and it will then
   refuse every real release with a lower `seq` ("replayed manifest"). Throwaway test releases are numbered from 1, so
   this matters only if that floor is above your first real `seq`. Check `GET /api/ota` on the wall (the `seq` field is
   the floor). If it is above zero and it was not a real release, clear it by erasing the
   NVS region, which also forgets WiFi and every other setting:
   ```bash
   ~/.platformio/penv/bin/python ~/.platformio/packages/tool-esptoolpy/esptool.py --chip esp32 \
     --port /dev/cu.usbserial-20140 --baud 460800 erase_region 0x9000 0x5000
   ```
   then reflash and set the wall up again through the portal. (The wall used for the phase 2 to 4 tests was already
   cleared this way and is at `seq 0` with no address.)
6. Join the wall to WiFi and open its config page (the wall's address, port 80).

## 3. One-time: tell each wall where to look

On the wall's config page, **Firmware updates** card:

1. **Manifest address:** `https://www.daleynet.co.uk/flightwall/manifest.json`, then Save. (It must be `https://`.)
2. **Report key:** the 48-character key from `setup.php`, then **Save key**. Until a key is saved the wall sends no reports at
   all; updates work without one. The page shows the wall's random **device id** (not its MAC), the last report status and how many are queued.
3. Mode, interval and install window. The defaults are conservative: **check only** (never installs by itself), every
   12 hours with a little jitter, installing "when quiet" (night window, or no flight on show). Change them when you
   trust the pipeline: *data files only*, or *firmware and data*.

The same settings are available as JSON: `POST /api/ota` with `{"url":"..."}`, `{"report_key":"..."}` (empty removes it)
or `{"settings":{"auto":0..3,"interval_h":1..168,"when":0|1}}`, and `{"action":"check"|"install"|"install_data"}`.

## 4. Making a release

Every release is the same four steps. Nothing goes live until the last one.

```bash
# 1. commit, so the build is clean and the build number is the commit count
git status                                     # must be clean (tracked files)

# 2. build the image and stamp fw_version.json
cd firmware && ~/.platformio/penv/bin/pio run -e esp32dev && cd ..

# 3. build, sign and self-verify the release (asks for nothing; reads ~/.flightwall/ota-signing-key.pem)
python3 tools/ota_publish.py release --prev https://www.daleynet.co.uk/flightwall/manifest.json

# 4. upload, read the server's own check, publish
python3 tools/ota_publish.py upload dist/ota/releases/flightwall-release-NNNN.zip \
    --server https://www.daleynet.co.uk/flightwall/admin/
```

- Steps 3 and 4 can be one command: `release --upload https://www.daleynet.co.uk/flightwall/admin/` (add `--yes` to skip the question).
- `--prev <manifest url>` is what lets versions and `seq` carry on from what is live, even from a machine with no history.
  Without it the tool uses the newest release in `dist/ota/releases/`. For the **first** release use `--prev none`.
- `upload` signs in with `$FLIGHTWALL_ADMIN_PASSWORD` or asks for the password. The password goes to `curl` on its
  standard input, never on a command line. It refuses plain `http://` (except `localhost`). The admin site also accepts the
  zip by hand (Upload page), or dropped into `flightwall-app/var/incoming/` and checked from the Upload page.
- The command shows what the server verified (sequence, firmware build, each table's version, logo count) and asks
  `Publish it now? [y/N]`. Answer `n` and the release stays staged on the server, not live.
- Anything the server refuses is refused for a stated reason, and nothing changes: a signature that does not verify, a
  `seq` that is not above the live one, a file that differs from the manifest, an unsafe name, a live file name reused with new bytes.

**Check it landed:** `curl -sI https://www.daleynet.co.uk/flightwall/manifest.json` answers 200 with an `ETag`; the admin
Releases page lists it; within a poll interval the Devices page shows each wall with its build and `seq`.

### The very first release

The wall already runs the build you flashed in section 2. Make the first release **from that same build** (do not rebuild
or commit in between). The wall then reports "up to date" and nothing is installed, which proves signing, upload, the
manifest URL, TLS and (if a key is saved) reporting without any risk to the wall. The **second** release, from the next
commit, is the first real update.

```bash
python3 tools/ota_publish.py release --prev none --out dist/ota/releases
python3 tools/ota_publish.py upload dist/ota/releases/flightwall-release-0001.zip --server https://www.daleynet.co.uk/flightwall/admin/
```

### Rehearsal with a throwaway key (no host, no real key)

Run this to see the commands work before the real one. It writes only under the scratch folder and never reads the real key.

```bash
S=/tmp/fw-rehearsal
python3 tools/ota_publish.py --key $S/key/throwaway.pem keygen
python3 tools/ota_publish.py --key $S/key/throwaway.pem release --out $S/releases --prev none --allow-dirty
python3 tools/ota_publish.py --key $S/key/throwaway.pem verify $S/releases/flightwall-release-0001.zip
```

(`--allow-dirty` is for rehearsal only. A wall will not accept a release signed by this key, because its public key
is not compiled in. The rehearsal on 2026-12-18 built 172 logos, five tables and a 1.3 MB firmware into a 1.07 MB zip.)

## 5. What a wall does with a release

Polls the manifest at its interval (a 304 costs almost nothing), then, in this order, refuses anything that is not signed
by the compiled-in key, not in format 1, below its remembered `seq`, not for its board, not newer than its build, or a
build it once rolled back. If it is allowed to install, firmware goes first and data tables and logos follow after the new
image has proved itself. A new image must prove itself within 15 minutes by successfully reading the manifest (or a flight
fetch); if it cannot, the bootloader rolls back to the previous slot, and the wall reports `rolled_back` and never offers
that build again. An automatic install is tried once per `seq`.

## 6. Reading the admin site

- **Devices:** one row per wall that has reported: build, last contact, and "quiet" (no report for twice the poll interval),
  "behind" (not on the live build) or "up to date". Click a wall for its event trail (`poll`, `boot`, `update_started`,
  `installed`, `asset_installed`, `failed`, `rolled_back`), heap, RSSI and tables. You can label a wall, hide it, block its
  reports or forget it.
- **Releases:** everything published, newest first.
- A wall with no report key sends nothing, so it will not appear. That is by design, not a fault.

## 7. When something goes wrong

| Symptom | What it means | What to do |
|---|---|---|
| Upload says "did NOT accept" | the server checked it and nothing changed | read the listed reason; most often the `seq` is not above the live one (rebuild with `--prev <manifest url>`) or the key differs |
| Wall page: "REFUSED: signature" | the manifest was not signed by the compiled-in key | you signed with the wrong key, or something tampered with it; the wall keeps what it has and backs off |
| Wall refuses with "replayed" | the release `seq` is below the wall's remembered floor | raise `seq` (a new release), or clear the NVS if the floor came from a throwaway test (section 2, step 5) |
| New image rolled back | it could not read the manifest within 15 minutes | the wall now runs the previous image and will never be offered that build again. Fix forward: a new commit, a new release |
| A bad release is live | no way to retract by design (a replayed old release does nothing) | publish a new, fixed release with a higher `seq`. Walls still on probation roll back by themselves |
| Wall's report line says "the server refused the key (HTTP 401)" | the wall's report key does not match `config.php` | re-enter the key from `config.php`; the wall stops sending until a new key is saved |
| Wall unreachable after a flash | the three-short-boots WiFi rescue hatch wiped credentials | join the setup portal and reconfigure |
| Signing key lost or leaked | | a backup key can be added through a signed release (see `OtaSigningKey.h`, "ROTATION"). Without a backup, every wall needs a cable |

## 8. What has been proven, and what has not

**Wall tests, 2026-12-19** (throwaway signing key, the real PHP server and admin pages on the Mac behind a TLS
front, the wall on its normal config; releases published with `ota_publish.py upload`). Passed:

- [x] **A report reaches the server and its HMAC verifies.** The wall's `boot`, `poll`, `update_started`, `installed`, `rolled_back` all came back `200`, and the admin Devices page listed the wall ("behind", build 118 to 2000) with build, heap, RSSI, tables and logos.
- [x] **A wrong key** gave one `401`, the status line "the server refused the key (HTTP 401)", and no further attempts while blocked (a check queued its poll but sent nothing). Saving the right key resumed sending and delivered what was queued.
- [x] **An outage** (server answering 503): attempts at +62 s then +120 s, as designed; checks and flight fetches carried on. The third attempt fell on a moment with no TLS memory and was counted as "could not reach the server".
- [x] **`update_started`** arrived about 40 s before the reboot, then `boot`, then `installed` from the new build; the next poll said "up to date".
- [x] **`rolled_back` survives a reboot.** A build that restarts before proving itself was installed and rolled back; with the endpoint blocked the event stayed queued, a hard reset rebuilt it from flash (queue 2 after the reset), and it was delivered when the endpoint came back. (A pending `installed` also persisted through about thirty reboots of a boot-looping image.)
- [x] **Loop-stack headroom:** 4,956 bytes left throughout, the same as before reporting existed.
- [x] **The report-key controls on the config page**, clicked in a browser: a short key is refused with the device's message, Remove stops reports and clears the queue (the device id is kept), Save turns them back on.
- [x] **`ota_publish.py upload`** published three releases through the real PHP admin code, with the password never on a command line.
- [x] The real host's admin page answers (HTTP 200); no manifest is published there yet (404), which is right before a first release.

**Not yet proven:**

- [ ] The same report flow against the **real host** (HTTPS certificate, cPanel PHP, the real report key). Do section 3 on a wall with the real key, press **Check now**, and look for the wall on the real Devices page.
- [ ] `ota_publish.py upload` against the **real host** over HTTPS with the real admin password.
- [ ] The **first real release** and a real wall updating from it (section 4). Needs your signing key.
- [ ] The Apache `ETag`/`Last-Modified` 304 path on the real host (tested against a Python host only).

**Found while testing, not fixed:** the wall's TLS memory ran out once (about 16:04, five aircraft on screen, before any report was due) and every HTTPS fetch, flight feeds included, failed for about six minutes until a reset (`TlsHealth`: largest block 32 KB, a session needs two 16.8 KB blocks). It did not recur in 15 minutes from a fresh boot that included an automatic check and its report, and I have not run the previous firmware for the same length of time, so I cannot say whether reporting makes it more likely. A report attempt that finds no room backs off like any other failure. If it shows up on the real wall, the first thing to try is a reboot, and the second is a longer A/B run.

## 9. Known limits

- There is one channel (`stable`) and one board (`esp32dev`); the manifest has fields for more.
- Old release files stay on the host; there is no pruning yet.
- `owners.bin` is published if the file exists on the signing machine, and is fetchable by anyone with the URL.
- The report key is shared by all walls (no per-wall keys), so one leaked key lets someone post junk status, and nothing else.
- A full check takes about 30 seconds because it hashes every logo, during which the display does not update.
- Free heap is the limit for TLS (the largest free block is about 45 KB): a new feature that keeps big buffers across an HTTPS request will break updates. Test with a real check after any such change.
