/*
Purpose: The wall's best-effort status report to the update server (phase 5 of docs/OTA-PLAN.md).
What goes in a report and the queue that paces it are in utils/OtaReport.h (pure, tested on the
host); this file is the part that touches the device: the stored report key and device id, the
HMAC, the POST, and the page's status line.

Off until a report key is saved on the config page.  Reports go to <manifest folder>/report.php,
signed with HMAC-SHA256 over the exact body under that key.  They are advisory both ways: a leaked
key lets someone post junk status and nothing else, and a report that cannot be sent never delays
or fails an update (one short attempt before an install, then they are queued and retried).

Runs on the Arduino loop task, like the rest of OtaUpdater; the web server's task only saves the
key and reads the status line, under a lock.
*/
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <string>

class HttpJson;

namespace OtaReporter
{
    /** What OtaUpdater tells the report about the update machinery. */
    struct OtaInfo
    {
        uint32_t    seq = 0;
        const char *result = "";
        const char *error = "";
    };

    /** Load the key and device id (making an id on first boot), and bring back a lifecycle event
     *  ("installed" / "rolled_back") that was queued but not yet sent before the last restart.
     *  Queues a "boot" event.  Call once from OtaUpdater::begin(). */
    void begin(const char *resetReason);

    /** Queue an event.  `event` must be one of the server's seven (utils/OtaReport.h); anything
     *  else is ignored.  Costs nothing when reporting is off. */
    void push(const char *event, const char *detail);

    /** Save the report key ("" removes it).  False, and nothing changed, if it is not 8-64
     *  printable characters without spaces.  Web task. */
    bool setKey(const String &key);

    /** True when a key is saved. */
    bool enabled();

    /** The wall's own id (32 hex characters; not the MAC), for naming it on the server's page. */
    String deviceId();

    /** Send what is due, one report per call at most.  `baseUrl` is the manifest's folder. */
    void service(HttpJson &http, const char *userAgent, const std::string &baseUrl, const OtaInfo &ota);

    /** Try to get the queued events (except routine polls) to the server now, a few at most:
     *  used right before an install, so "update_started" is heard even if the restart follows. */
    void flush(HttpJson &http, const char *userAgent, const std::string &baseUrl, const OtaInfo &ota);

    /** For GET /api/ota: {enabled, device_id, status, queued, last_ok_ago_s}.  Never the key. */
    void fillStatus(JsonObject out);
}
