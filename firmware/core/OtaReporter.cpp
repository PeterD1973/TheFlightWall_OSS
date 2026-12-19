#include "core/OtaReporter.h"

#include <LittleFS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_system.h>
#include <mbedtls/md.h>
#include <mutex>

#include "core/FirmwareUpdater.h"
#include "core/OtaDataJob.h"
#include "utils/HttpJson.h"
#include "utils/OtaReport.h"
#include "utils/TelnetLogger.h"

extern TaskHandle_t loopTaskHandle;   // the Arduino loop task, for its stack high-water mark

namespace
{
    constexpr size_t   kBodyBuf = 1536;          // a real body is 300-700 bytes; taken before the TLS session
    constexpr uint32_t kMinHeapForTls = 45000;   // as for the checks: the session needs two 16.8 KB blocks
    constexpr uint32_t kNoMemoryRetryMs = 30000;

    std::mutex           g_mu;
    OtaReport::Outbox    g_box;
    char                 g_key[65] = "";
    char                 g_id[33] = "";
    bool                 g_blocked = false;       // the server refused the key: stop until a new one is saved
    char                 g_status[96] = "";
    uint32_t             g_lastOkMs = 0;
    bool                 g_everOk = false;

    void discardSink(void *, const uint8_t *, size_t) {}

    void setStatus(const char *s)
    {
        snprintf(g_status, sizeof g_status, "%s", s);
    }

    void persistLifecycle(const char *event, const char *detail)
    {
        Preferences p;
        if (p.begin("ota", false))
        {
            p.putString("pev", event);
            p.putString("pdet", detail ? detail : "");
            p.end();
        }
    }

    void clearLifecycle(const char *event)
    {
        Preferences p;
        if (p.begin("ota", false))
        {
            if (p.getString("pev", "") == event)
            {
                p.remove("pev");
                p.remove("pdet");
            }
            p.end();
        }
    }

    /** HMAC-SHA256 of `body` under `key`, as 64 lowercase hex characters. */
    bool signBody(const char *key, const uint8_t *body, size_t n, char *hexOut)
    {
        uint8_t mac[32];
        const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        if (!info || mbedtls_md_hmac(info, (const uint8_t *)key, strlen(key), body, n, mac) != 0)
            return false;
        OtaReport::hexOf(mac, sizeof mac, hexOut);
        return true;
    }

    /** One attempt at the front event.  `force`: ignore the pacing (used before an install). */
    void sendFront(HttpJson &http, const char *ua, const std::string &baseUrl, const OtaReporter::OtaInfo &ota, bool force)
    {
        OtaReport::Entry e;
        char key[65], id[33];
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (g_key[0] == '\0' || g_blocked || baseUrl.empty() || g_id[0] == '\0')
                return;
            const OtaReport::Entry *f = g_box.front();
            if (!f || (!force && !g_box.due(millis())))
                return;
            e = *f;
            snprintf(key, sizeof key, "%s", g_key);
            snprintf(id, sizeof id, "%s", g_id);
        }
        const uint32_t now = millis();
        if (WiFi.status() != WL_CONNECTED || ESP.getMaxAllocHeap() < kMinHeapForTls)
        {
            std::lock_guard<std::mutex> lock(g_mu);
            g_box.deferred(now, kNoMemoryRetryMs);
            return;
        }

        // Everything the body needs is read first and the JSON document freed before the connection
        // opens: the TLS session wants the big free blocks (see OtaBuf.h).
        char *body = (char *)malloc(kBodyBuf);
        if (!body)
        {
            std::lock_guard<std::mutex> lock(g_mu);
            g_box.deferred(now, kNoMemoryRetryMs);
            return;
        }
        size_t n = 0;
        {
            std::vector<OtaDataJob::Version> vers;
            bool haveLogos = false;
            uint32_t logosVer = 0;
            OtaDataJob::versions(vers, haveLogos, logosVer);
            std::vector<OtaReport::Asset> assets;
            for (const auto &v : vers)
                assets.push_back({v.name.c_str(), v.ver});

            OtaReport::Input in;
            in.id = id;
            in.event = e.name;
            in.detail = e.detail;
            in.build = FirmwareUpdater::runningBuild();
            in.version = FirmwareUpdater::runningVersion();
            in.dirty = FirmwareUpdater::runningDirty();
            in.target = FirmwareUpdater::buildTarget();
            in.partition = FirmwareUpdater::runningPartition();
            in.imageState = FirmwareUpdater::imageState();
            in.resetReason = FirmwareUpdater::resetReason();
            in.uptimeS = (uint32_t)(millis() / 1000UL);
            in.heapFree = (uint32_t)ESP.getFreeHeap();
            in.heapMin = (uint32_t)ESP.getMinFreeHeap();
            in.stackLeft = loopTaskHandle ? (uint32_t)uxTaskGetStackHighWaterMark(loopTaskHandle) : 0;
            in.haveRssi = true;
            in.rssi = WiFi.RSSI();
            const size_t total = LittleFS.totalBytes();
            if (total > 0)
            {
                in.haveFs = true;
                in.fsFree = (uint32_t)(total - LittleFS.usedBytes());
            }
            in.assets = assets.empty() ? nullptr : assets.data();
            in.assetCount = assets.size();
            in.haveLogos = haveLogos;
            in.logosVer = logosVer;
            in.otaSeq = ota.seq;
            in.otaResult = ota.result;
            in.otaError = ota.error;
            n = OtaReport::build(in, body, kBodyBuf);
        }
        char sig[65];
        if (n == 0 || !signBody(key, (const uint8_t *)body, n, sig))
        {
            free(body);
            std::lock_guard<std::mutex> lock(g_mu);
            g_box.failed(now, true);   // cannot be built: drop it rather than retry forever
            setStatus("could not build a report");
            return;
        }

        HttpJsonOptions o;
        o.timeoutMs = 8000;
        o.connectTimeoutMs = 5000;
        o.userAgent = ua;
        o.postBody = (const uint8_t *)body;
        o.postLen = n;
        const HttpHeader hdr{"X-Sig", sig};
        o.extraHeaders = &hdr;
        o.extraHeaderCount = 1;
        const String url = String((baseUrl + "report.php").c_str());
        const HttpJsonResult r = http.getStreamed(url, discardSink, nullptr, nullptr, o);
        const int status = http.lastStatus();
        http.close();
        free(body);

        std::lock_guard<std::mutex> lock(g_mu);
        const uint32_t done = millis();
        if (r == HttpJsonResult::Ok)
        {
            g_box.sent(done);
            g_lastOkMs = done;
            g_everOk = true;
            setStatus("ok");
            Log.printf("[ota] status report sent: %s\n", e.name);
            if (OtaReport::isLifecycle(e.name))
                clearLifecycle(e.name);
            return;
        }
        char msg[96];
        bool permanent = false;
        if (status == 401)
        {
            g_blocked = true;
            permanent = true;
            snprintf(msg, sizeof msg, "the server refused the key (HTTP 401): check it matches the server's");
        }
        else if (status == 403)
            snprintf(msg, sizeof msg, "the server has blocked this wall (HTTP 403)");
        else if (status == 400 || status == 413)
        {
            permanent = true;
            snprintf(msg, sizeof msg, "the server refused a report (HTTP %d)", status);
        }
        else if (status > 0)
            snprintf(msg, sizeof msg, "the server answered HTTP %d; will retry", status);
        else
            snprintf(msg, sizeof msg, "could not reach the server; will retry");
        g_box.failed(done, permanent);
        setStatus(msg);
        Log.printf("[ota] status report (%s) not sent: %s\n", e.name, msg);
    }
}

namespace OtaReporter
{
    void begin(const char *resetReason)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        Preferences p;
        if (p.begin("ota", false))
        {
            snprintf(g_key, sizeof g_key, "%s", p.getString("rkey", "").c_str());
            if (!OtaReport::validKey(g_key))
                g_key[0] = '\0';
            snprintf(g_id, sizeof g_id, "%s", p.getString("devid", "").c_str());
            if (!OtaReport::validDeviceId(g_id))
            {
                // First boot: a random id of its own, not the MAC, so the server's page cannot be used
                // to find a wall by its network address.
                const uint32_t r[4] = {esp_random(), esp_random(), esp_random(), esp_random()};
                OtaReport::deviceIdFromRandom(r, g_id);
                p.putString("devid", g_id);
            }
            const String ev = p.getString("pev", "");
            if (g_key[0] && ev.length() && OtaReport::validEvent(ev.c_str()))
                g_box.push(ev.c_str(), p.getString("pdet", "").c_str());
            p.end();
        }
        if (g_key[0])
            g_box.push("boot", resetReason);
        setStatus(g_key[0] ? "waiting for the first report" : "off (no report key set)");
        Log.printf("[ota] status reports: %s; device id %s\n", g_key[0] ? "on" : "off", g_id);
    }

    void push(const char *event, const char *detail)
    {
        if (!OtaReport::validEvent(event))
            return;
        if (OtaReport::isLifecycle(event))
            persistLifecycle(event, detail);        // survives a restart even with no key yet
        std::lock_guard<std::mutex> lock(g_mu);
        if (g_key[0] == '\0')
            return;
        g_box.push(event, detail);
    }

    bool setKey(const String &key)
    {
        String k = key;
        k.trim();
        if (!k.isEmpty() && !OtaReport::validKey(k.c_str()))
            return false;
        Preferences p;
        if (!p.begin("ota", false))
            return false;
        if (k.isEmpty())
            p.remove("rkey");
        else
            p.putString("rkey", k);
        p.end();
        std::lock_guard<std::mutex> lock(g_mu);
        snprintf(g_key, sizeof g_key, "%s", k.c_str());
        g_blocked = false;
        if (k.isEmpty())
        {
            while (!g_box.empty())
                g_box.failed(millis(), true);       // nothing is sent without a key
            setStatus("off (no report key set)");
        }
        else
        {
            // A lifecycle event that was kept while there was no key goes first.
            Preferences q;
            if (q.begin("ota", true))
            {
                const String ev = q.getString("pev", "");
                if (ev.length() && OtaReport::validEvent(ev.c_str()))
                    g_box.push(ev.c_str(), q.getString("pdet", "").c_str());
                q.end();
            }
            g_box.push("boot", "report key set");
            setStatus("waiting for the first report");
        }
        return true;
    }

    bool enabled()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return g_key[0] != '\0';
    }

    String deviceId()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return String(g_id);
    }

    void service(HttpJson &http, const char *ua, const std::string &baseUrl, const OtaInfo &ota)
    {
        sendFront(http, ua, baseUrl, ota, false);
    }

    void flush(HttpJson &http, const char *ua, const std::string &baseUrl, const OtaInfo &ota)
    {
        {
            std::lock_guard<std::mutex> lock(g_mu);
            g_box.dropPolls();
        }
        for (int i = 0; i < 3; ++i)
        {
            size_t before;
            {
                std::lock_guard<std::mutex> lock(g_mu);
                before = g_box.size();
            }
            if (before == 0)
                return;
            sendFront(http, ua, baseUrl, ota, true);
            std::lock_guard<std::mutex> lock(g_mu);
            if (g_box.size() >= before)
                return;                             // it did not go: do not hold up the install
        }
    }

    void fillStatus(JsonObject o)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        o["enabled"] = g_key[0] != '\0';
        o["device_id"] = g_id;
        o["status"] = g_status;
        o["queued"] = (uint32_t)g_box.size();
        if (g_everOk)
            o["last_ok_ago_s"] = (uint32_t)((millis() - g_lastOkMs) / 1000UL);
    }
}
