#include "utils/TlsHealth.h"
#include "core/DeviceStatus.h"
#include "core/FirmwareUpdater.h"
#include "core/OtaUpdater.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>

// The Arduino core's loop task handle (cores/esp32/main.cpp), used to report how
// close the loop task has come to overflowing its stack.
extern TaskHandle_t loopTaskHandle;

namespace
{
    // The data files the OTA plan will manage (docs/OTA-PLAN.md section 4).
    // owners.bin is per-user data: an optional asset in a release (tools/ota_assets.json).
    const char *const kDataFiles[] = {
        "/aircraft.bin", "/airlines.bin", "/airports.bin", "/iata.bin", "/owners.bin"};
}

namespace DeviceStatus
{
    void build(JsonObject out)
    {
        JsonObject fw = out["fw"].to<JsonObject>();
        fw["build"]    = FirmwareUpdater::runningBuild();
        fw["version"]  = FirmwareUpdater::runningVersion();
        fw["dirty"]    = FirmwareUpdater::runningDirty();
        fw["target"]   = FirmwareUpdater::buildTarget();
        fw["compiled"] = __DATE__ " " __TIME__; // of this file; close enough to the link time

        JsonObject image = out["image"].to<JsonObject>();
        image["partition"] = FirmwareUpdater::runningPartition();
        image["state"]     = FirmwareUpdater::imageState();
        image["awaiting_validation"] = FirmwareUpdater::awaitingValidation();

        OtaUpdater::fillSummary(out["ota"].to<JsonObject>());

        JsonObject boot = out["boot"].to<JsonObject>();
        boot["reset_reason"] = FirmwareUpdater::resetReason();
        boot["uptime_s"]     = (uint32_t)(millis() / 1000UL);

        JsonObject heap = out["heap"].to<JsonObject>();
        heap["free"]      = (uint32_t)ESP.getFreeHeap();
        heap["max_alloc"] = (uint32_t)ESP.getMaxAllocHeap();
        heap["min_free"]  = (uint32_t)ESP.getMinFreeHeap();
        // What a TLS session can actually use; the three figures above also count memory it cannot.
        const TlsHealth::Heap8 h8 = TlsHealth::heap8();
        heap["free_8bit"]     = h8.free;
        heap["largest_8bit"]  = h8.largest;
        heap["blocks_8bit"]   = h8.blocks;
        heap["min_free_8bit"] = h8.lowWater;
        heap["tls_alloc_failures"] = TlsHealth::allocFailures();
        if (loopTaskHandle)
            heap["loop_stack_left"] = (uint32_t)uxTaskGetStackHighWaterMark(loopTaskHandle);

        JsonObject wifi = out["wifi"].to<JsonObject>();
        const bool up = WiFi.status() == WL_CONNECTED;
        wifi["connected"] = up;
        if (up)
            wifi["rssi"] = WiFi.RSSI();

        // Filesystem space is the constraint that decides how data files can be
        // updated (temp file + rename needs room for a second copy).
        JsonObject fs = out["fs"].to<JsonObject>();
        const size_t total = LittleFS.totalBytes();
        if (total > 0)
        {
            const size_t used = LittleFS.usedBytes();
            fs["total"] = (uint32_t)total;
            fs["used"]  = (uint32_t)used;
            fs["free"]  = (uint32_t)(total - used);
            JsonObject files = fs["files"].to<JsonObject>();
            for (const char *name : kDataFiles)
            {
                File f = LittleFS.open(name, "r");
                if (f)
                {
                    files[name + 1] = (uint32_t)f.size(); // drop the leading '/'
                    f.close();
                }
            }
        }
        else
        {
            fs["mounted"] = false;
        }
    }
}
