/*
Purpose: One place that describes this wall's state as JSON.

Served locally as GET /api/status today.  The same object is what the wall will
send to the status server in phase 5 of docs/OTA-PLAN.md, so it is built here
once and kept free of anything private: no WiFi SSID or password, no API keys,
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
