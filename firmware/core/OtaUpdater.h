/*
Purpose: Over-the-air updates from a signed release manifest: the firmware (phase 2 of
docs/OTA-PLAN.md) and, since phase 3, the lookup tables and logos (core/OtaDataJob.h).
Started by hand from the config page ("Check now", "Install", "Update data files"), and,
since phase 4, by a timer: the wall checks by itself every N hours (utils/OtaSchedule.h) and,
if the settings allow it, installs what it finds, firmware only when the wall is quiet.

The chain of trust, in the order it is checked:
  1. manifest.json and manifest.sig are fetched over HTTPS (TLS is not what is trusted:
     it runs with setInsecure(), like every other fetcher here).
  2. The signature, ECDSA P-256 over SHA-256 of the manifest's exact bytes, must verify
     under a key compiled in (config/OtaSigningKey.h).  Nothing is parsed before that.
  3. utils/OtaManifest.h decides: right format, a seq no older than the highest ever
     accepted (anti-replay), an image for THIS board, newer than the running build,
     fits a slot, not a build that was already installed and rolled back.
  4. The image is streamed into the other app slot while its SHA-256 is computed; the
     hash must equal the signed manifest's before the slot is made bootable.
  5. The new image boots on probation (core/FirmwareUpdater.h, utils/ProvingWindow.h):
     unless it gets online and fetches flights it reverts to this one, and this build
     is remembered as bad so it is not offered again.

Everything runs on the Arduino loop task (service()), never in the web server's task, so
a slow download cannot stall the config page: the page asks, loop() does, the page polls.

Pattern from chaim354/TheFlightWall_OSS (core/FirmwareUpdater.*).
*/
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include "core/OtaDataJob.h"

class HttpJson;

namespace OtaUpdater
{
    /** Called with a short message when an install starts, so the panel can say so. */
    typedef void (*NotifyFn)(const char *message);

    /**
     * Load settings from NVS, work out what happened to the last install attempt
     * ("installed" / "rolled_back"), and run the signature self-test.  Call once from
     * setup(), after the proving state is known.  `http` is the shared HTTPS client.
     * `reload` is called after a lookup table's file has been replaced, so its store can
     * re-read the header.
     */
    void begin(HttpJson &http, NotifyFn notify, OtaDataJob::ReloadFn reload);

    /** A yes/no question about the wall, answered on the loop task. */
    typedef bool (*ProbeFn)();

    /** Tell the updater how to tell whether anybody is looking at the wall, for the install
     *  window: `nightActive` = the night window is on; `flightsOnShow` = a flight is being
     *  drawn.  Both are called from the loop task only. */
    void setViewerProbes(ProbeFn nightActive, ProbeFn flightsOnShow);

    /** True once this boot has fetched a manifest whose signature verified: the wall's network
     *  path works end to end.  main.cpp takes this as the proof an installed image owes the
     *  bootloader, because the flight fetch cannot give it while the screen is off at night. */
    bool channelProved();

    /** Save the automatic-update settings: mode 0 off / 1 check only / 2 + data files / 3 +
     *  firmware; interval in hours (1-168); when 0 any time / 1 when quiet.  False, and nothing
     *  saved, if a value is out of range. */
    bool setSettings(int autoMode, int intervalHours, int when);

    /** The manifest URL, or "" if none is set. */
    String manifestUrl();

    /** Save the manifest URL ("" clears it).  False, and nothing saved, unless it is https://. */
    bool setManifestUrl(const String &url);

    /** Ask for a check / an install.  False if something is already running, or (install)
     *  if the last check did not find an update.  Both are carried out by service(). */
    bool requestCheck();
    bool requestInstall();

    /** Ask for the tables and logos the last check found out of date.  False if busy, if
     *  there is nothing to install, or while a firmware update is on offer or the running
     *  image is still on probation (the firmware goes first, and data follows). */
    bool requestInstallData();

    /** Do any requested work.  Blocks while it runs.  Call from loop(). */
    void service();

    /** True while a check or install is in progress. */
    bool busy();

    /** Everything the config page needs, for GET /api/ota. */
    void fillStatus(JsonObject out);

    /** A compact subset (no URL) for /api/status. */
    void fillSummary(JsonObject out);
}
