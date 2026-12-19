/*
Purpose: The device side of updating the lookup tables and logos (phase 3 of
docs/OTA-PLAN.md).  core/OtaUpdater.cpp checks and verifies the signed manifest and calls
check() here; the rules for what to take are in utils/OtaData.h (native-tested).

check():  for each table on offer, hash the local file and compare with the manifest's
          SHA-256; fetch the signed logo index (6 KB) and compare each local logo's hash with
          its entry.  Anything missing, short, damaged or simply different is "out of date",
          which is also how a half-written file after a power cut gets repaired.
install:  start(), then step() from loop() until it returns false.  step() works for a few
          seconds at a time so the display and the watchdog keep being served.

Every file ends up the same way: downloaded while its SHA-256 is computed, compared with the
signed hash, its header checked, and only then put in place -- by rename when there is room
for two copies (atomic: after a power cut the old file or the new one is there, never half
of either), otherwise by hashing a first download, deleting the old file and writing the
second (a power cut in that window leaves the table missing, which its store treats as
"disabled", and the next update repairs it).

Runs on the Arduino loop task only, the same task that looks the tables up, so a store is
never read while its file is being replaced.
*/
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <string>
#include <vector>

class HttpJson;

namespace OtaDataJob
{
    /** Called after a table file has been replaced, with its name ("airports.bin"), so the
     *  store that reads it can re-read the header. */
    typedef void (*ReloadFn)(const char *tableName);

    void begin(ReloadFn reload);

    /** Forget what the last check found (the manifest address changed, say). */
    void clear();

    /** Work out what is out of date.  `manifest` is the exact signed text.  Never throws a
     *  failure at the caller: whatever could not be checked is left out and noted. */
    void check(HttpJson &http, const char *userAgent, const std::string &baseUrl,
               const char *manifest, size_t len, uint32_t runningBuild);

    /** One line for the check message: "2 data files and 5 logos are out of date", or "". */
    String summary();

    /** For the status report: each table the last check could judge with the version this wall is on
     *  (the signed one when its file matches, 0 when it is behind), and the logo set's version
     *  (0 when any logo is behind).  Nothing is reported for what has not been checked. */
    struct Version
    {
        std::string name;
        uint32_t    ver;
    };
    void versions(std::vector<Version> &out, bool &haveLogos, uint32_t &logosVer);

    /** True if the last check found something to install. */
    bool hasWork();

    /** How many things the last check could not judge (an index that would not download, a
     *  table in a format this firmware cannot read).  They are listed in fillStatus(). */
    size_t noteCount();

    /** Begin an install.  False if there is nothing to do or one is already running. */
    bool start();

    bool active();

    /** Work for about `budgetMs`.  True while there is more to do; false when finished (see
     *  resultText()).  Must be called with the same base URL as check(). */
    bool step(HttpJson &http, const char *userAgent, const std::string &baseUrl, uint32_t budgetMs);

    /** Progress, in items (a table or a logo each). */
    uint32_t itemsDone();
    uint32_t itemsTotal();

    /** After step() returns false: what happened, and whether any item failed. */
    String resultText();
    bool   resultFailed();

    /** For the config page (GET /api/ota). */
    void fillStatus(JsonObject out);
}
