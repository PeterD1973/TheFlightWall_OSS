/*
Purpose: One place that describes this wall's state as JSON.

Served locally as GET /api/status today.  The status report to the update server
(utils/OtaReport.h, sent by core/OtaReporter.cpp) is built from the same getters, so keep this
free of anything private: no WiFi SSID or password, no API keys,
no location, no IP address.  If a field would not be safe to post to the status
server, it does not belong in this function.
*/
#pragma once

#include <ArduinoJson.h>

namespace DeviceStatus
{
    /** Fill `out` (an object) with the current status. */
    void build(JsonObject out);
}
