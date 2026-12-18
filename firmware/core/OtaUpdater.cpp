#include "core/OtaUpdater.h"

#include <atomic>
#include <string>
#include <Preferences.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>

#include "config/OtaSigningKey.h"
#include "core/FirmwareUpdater.h"
#include "core/OtaDataJob.h"
#include "core/OtaSelfTestVector.h"
#include "utils/HttpJson.h"
#include "utils/OtaManifest.h"
#include "utils/TelnetLogger.h"

namespace
{
    // ── limits ───────────────────────────────────────────────────────────────
    constexpr size_t   kMaxManifestBytes = 16 * 1024;
    constexpr size_t   kMaxSigBytes      = 512;
    constexpr size_t   kMaxDerBytes      = 128;      // an ECDSA P-256 signature is 70-72
    constexpr uint32_t kMinHeapForTls    = 45000;    // largest free block a TLS session needs
    constexpr uint32_t kDefaultSlotBytes = 0x170000; // partitions.csv

    enum State : uint8_t { Idle, Checking, Downloading, Restarting };
    enum Request : uint8_t { ReqNone, ReqCheck, ReqInstall, ReqInstallData };

    HttpJson                    *g_http   = nullptr;
    OtaUpdater::NotifyFn         g_notify = nullptr;
    std::atomic<uint8_t>         g_state{Idle};
    std::atomic<uint8_t>         g_request{ReqNone};
    bool                         g_selfTestOk = false;
    bool                         g_dataJob = false;   // a data install is running, a few seconds per service() call
    char                         g_userAgent[24] = "FlightWall";

    // Stored (NVS, namespace "ota")
    uint32_t g_storedSeq = 0;   // highest manifest seq accepted: the anti-replay floor
    bool g_provisional = false; // booted a new image that has not proven itself yet
    uint32_t g_badBuild  = 0;   // a build that was installed and rolled back
    char     g_lastResult[16] = "";   // "installed", "rolled_back", "failed", or ""
    char     g_lastDetail[112] = "";

    // Last check
    char          g_checkMsg[200] = "never checked";
    uint32_t      g_checkedAtMs   = 0;
    bool          g_checked       = false;
    bool          g_haveUpdate    = false;
    Ota::Firmware g_fw;
    uint32_t      g_fwSeq = 0;
    std::string   g_baseUrl;

    // Install progress
    volatile uint32_t g_dlGot   = 0;
    volatile uint32_t g_dlTotal = 0;

    // ── helpers ──────────────────────────────────────────────────────────────
    void setText(char *dst, size_t cap, const char *src)
    {
        snprintf(dst, cap, "%s", src ? src : "");
    }

    uint32_t slotBytes()
    {
        const esp_partition_t *p = esp_ota_get_next_update_partition(nullptr);
        return p ? p->size : kDefaultSlotBytes;
    }

    void saveResult(const char *result, const char *detail)
    {
        setText(g_lastResult, sizeof g_lastResult, result);
        setText(g_lastDetail, sizeof g_lastDetail, detail);
        Preferences p;
        if (p.begin("ota", false))
        {
            p.putString("res", g_lastResult);
            p.putString("det", g_lastDetail);
            p.end();
        }
    }

    void saveU32(const char *key, uint32_t v)
    {
        Preferences p;
        if (p.begin("ota", false))
        {
            p.putUInt(key, v);
            p.end();
        }
    }

    // ── signature ────────────────────────────────────────────────────────────
    /** True when `sig` (DER) is a valid ECDSA-P256-SHA256 signature of data under `pem`. */
    bool verifyWithKey(const char *pem, const uint8_t *data, size_t len, const uint8_t *sig, size_t sigLen)
    {
        if (pem == nullptr || pem[0] == '\0')
            return false;
        uint8_t hash[32];
        if (mbedtls_sha256_ret(data, len, hash, 0) != 0)
            return false;
        mbedtls_pk_context pk;
        mbedtls_pk_init(&pk);
        bool ok = false;
        // mbedtls wants the terminating NUL counted for a PEM.
        if (mbedtls_pk_parse_public_key(&pk, (const unsigned char *)pem, strlen(pem) + 1) == 0)
            ok = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, sizeof hash, sig, sigLen) == 0;
        mbedtls_pk_free(&pk);
        return ok;
    }

    /** Verifies under the primary key, then the offline backup key if there is one. */
    bool verifyManifest(const uint8_t *data, size_t len, const uint8_t *sig, size_t sigLen)
    {
        return verifyWithKey(kOtaSigningPublicKeyPem, data, len, sig, sigLen)
            || verifyWithKey(kOtaSigningBackupPublicKeyPem, data, len, sig, sigLen);
    }

    /** Proves the verify path works on THIS build: a known-good signature must pass, and the
     *  same message with one bit flipped must not.  A build that cannot tell the two apart
     *  must never be trusted to install anything. */
    bool selfTest()
    {
        uint8_t der[kMaxDerBytes];
        const size_t derLen = Ota::base64Decode(kOtaSelfTestSignatureB64, strlen(kOtaSelfTestSignatureB64), der, sizeof der);
        if (derLen == 0)
            return false;
        uint8_t msg[sizeof kOtaSelfTestMessage];
        memcpy(msg, kOtaSelfTestMessage, sizeof msg);
        const bool good = verifyWithKey(kOtaSelfTestPublicKeyPem, msg, sizeof msg, der, derLen);
        msg[5] ^= 0x01;
        const bool bad = verifyWithKey(kOtaSelfTestPublicKeyPem, msg, sizeof msg, der, derLen);
        // And the real key must not accept the throwaway key's signature.
        msg[5] ^= 0x01;
        const bool wrongKey = verifyManifest(msg, sizeof msg, der, derLen);
        return good && !bad && !wrongKey;
    }

    // ── downloads ────────────────────────────────────────────────────────────
    struct BufCtx
    {
        std::string *out;
        size_t       cap;
        bool         over;
    };

    void bufSink(void *c, const uint8_t *d, size_t n)
    {
        BufCtx &b = *(BufCtx *)c;
        if (b.over)
            return;
        if (b.out->size() + n > b.cap)
        {
            b.over = true;
            return;
        }
        b.out->append((const char *)d, n);
    }

    /** Fetch a small file into `out`.  On failure `err` says why. */
    bool fetchSmall(const String &url, size_t cap, std::string &out, String &err)
    {
        out.clear();
        BufCtx ctx{&out, cap, false};
        HttpJsonOptions o;
        o.timeoutMs = 15000;
        o.userAgent = g_userAgent;
        const HttpJsonResult r = g_http->getStreamed(url, bufSink, &ctx, nullptr, o);
        if (r == HttpJsonResult::NotFound)
        {
            err = "not found (HTTP 404)";
            return false;
        }
        if (r != HttpJsonResult::Ok)
        {
            err = String("download failed (") + (g_http->lastStatus() > 0 ? "HTTP " + String(g_http->lastStatus())
                                                                           : String("connection error ") + g_http->lastStatus()) + ")";
            return false;
        }
        if (ctx.over)
        {
            err = "file is larger than expected";
            return false;
        }
        return true;
    }

    String sigUrlFor(const String &manifestUrl)
    {
        if (manifestUrl.endsWith(".json"))
            return manifestUrl.substring(0, manifestUrl.length() - 4) + "sig";
        return manifestUrl + ".sig";
    }

    // The firmware download: header check -> Update.begin -> hash and write as it arrives.
    struct Download
    {
        uint32_t         total = 0;
        uint32_t         got = 0;
        uint8_t          hdr[16];
        uint8_t          hdrLen = 0;
        bool             begun = false;
        bool             failed = false;
        char             error[80] = "";
        mbedtls_sha256_context sha;
    };

    void dlFail(Download &d, const char *why)
    {
        if (d.failed)
            return;
        d.failed = true;
        setText(d.error, sizeof d.error, why);
    }

    void dlWrite(Download &d, const uint8_t *p, size_t n)
    {
        if (d.failed || n == 0)
            return;
        if ((uint64_t)d.got + n > d.total)
        {
            dlFail(d, "image is longer than the manifest says");
            return;
        }
        mbedtls_sha256_update_ret(&d.sha, p, n);
        if (Update.write(const_cast<uint8_t *>(p), n) != n)
        {
            dlFail(d, Update.errorString());
            return;
        }
        d.got += n;
        g_dlGot = d.got;
    }

    void firmwareSink(void *ctx, const uint8_t *data, size_t n)
    {
        Download &d = *(Download *)ctx;
        size_t off = 0;
        while (off < n && !d.failed)
        {
            if (d.begun)
            {
                dlWrite(d, data + off, n - off);
                return;
            }
            const size_t take = min((size_t)(sizeof d.hdr - d.hdrLen), n - off);
            memcpy(d.hdr + d.hdrLen, data + off, take);
            d.hdrLen += take;
            off += take;
            if (d.hdrLen < sizeof d.hdr)
                continue;
            // First 16 bytes in: judge them before the partition is touched.
            if (!Ota::imageHeaderOk(d.hdr, sizeof d.hdr))
            {
                dlFail(d, "not an ESP32 application image");
                return;
            }
            if (!Update.begin(d.total, U_FLASH))
            {
                dlFail(d, Update.errorString());
                return;
            }
            d.begun = true;
            dlWrite(d, d.hdr, sizeof d.hdr);
        }
    }

    // ── the two jobs ─────────────────────────────────────────────────────────
    void finishCheck(const char *message)
    {
        setText(g_checkMsg, sizeof g_checkMsg, message);
        g_checkedAtMs = millis();
        g_checked = true;
        g_state = Idle;
    }

    void doCheck()
    {
        g_state = Checking;
        g_haveUpdate = false;
        const String url = OtaUpdater::manifestUrl();
        if (url.isEmpty())
            return finishCheck("no manifest URL is set");
        if (!g_selfTestOk)
            return finishCheck("signature self-test failed: updates are disabled");
        if (WiFi.status() != WL_CONNECTED)
            return finishCheck("not connected to WiFi");
        if (ESP.getMaxAllocHeap() < kMinHeapForTls)
            return finishCheck("not enough free memory for a secure connection right now");

        std::string manifest, sigText;
        String err;
        if (!fetchSmall(url, kMaxManifestBytes, manifest, err))
            return finishCheck((String("manifest: ") + err).c_str());
        if (!fetchSmall(sigUrlFor(url), kMaxSigBytes, sigText, err))
            return finishCheck((String("signature file: ") + err).c_str());
        g_http->close();

        uint8_t der[kMaxDerBytes];
        const size_t derLen = Ota::base64Decode(sigText.data(), sigText.size(), der, sizeof der);
        if (derLen == 0 || !verifyManifest((const uint8_t *)manifest.data(), manifest.size(), der, derLen))
        {
            Log.println("[ota] manifest signature did NOT verify; ignoring this release");
            return finishCheck("REFUSED: the manifest's signature does not verify");
        }

        const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);
        Ota::Context ctx{FirmwareUpdater::buildTarget(), FirmwareUpdater::runningBuild(), g_storedSeq,
                         next ? (uint32_t)next->size : kDefaultSlotBytes, g_badBuild};
        const Ota::Result r = Ota::evaluate(manifest.data(), manifest.size(), ctx);

        // A genuine manifest raises the anti-replay floor, whatever it then says to do.
        const bool genuine = r.verdict != Ota::Verdict::BadJson && r.verdict != Ota::Verdict::BadFormat
                          && r.verdict != Ota::Verdict::Replay;
        if (genuine && r.seq > g_storedSeq)
        {
            g_storedSeq = r.seq;
            saveU32("seq", g_storedSeq);
        }

        // The tables and logos are judged on their own: whatever the firmware verdict, as long as
        // this is a genuine release that has an image entry for this board (or had one).
        const bool dataOk = r.verdict == Ota::Verdict::Update || r.verdict == Ota::Verdict::UpToDate
                         || r.verdict == Ota::Verdict::NotNewer || r.verdict == Ota::Verdict::TriedAndFailed
                         || r.verdict == Ota::Verdict::NeedsStepping;
        g_baseUrl = Ota::manifestBaseUrl(url.c_str());
        if (dataOk && !g_baseUrl.empty())
            OtaDataJob::check(*g_http, g_userAgent, g_baseUrl, manifest.data(), manifest.size(),
                              FirmwareUpdater::runningBuild());
        else
            OtaDataJob::clear();
        g_http->close();

        char msg[200];
        if (r.verdict == Ota::Verdict::Update)
        {
            g_fw = r.fw;
            g_fwSeq = r.seq;
            g_haveUpdate = !g_baseUrl.empty();
            snprintf(msg, sizeof msg, "build %u is available (this is build %u)", (unsigned)r.fw.build,
                     (unsigned)FirmwareUpdater::runningBuild());
        }
        else if (r.verdict == Ota::Verdict::UpToDate)
            snprintf(msg, sizeof msg, "firmware is up to date (build %u)", (unsigned)FirmwareUpdater::runningBuild());
        else if (r.verdict == Ota::Verdict::TriedAndFailed)
            snprintf(msg, sizeof msg, "build %u was installed before and rolled back; waiting for a newer one", (unsigned)r.fw.build);
        else
            snprintf(msg, sizeof msg, "%s", Ota::verdictText(r.verdict));
        if (dataOk)
        {
            const String d = OtaDataJob::summary();
            const size_t used = strlen(msg);
            if (!d.isEmpty())
                snprintf(msg + used, sizeof msg - used, "; %s%s", d.c_str(),
                         g_haveUpdate ? " (after the firmware update)" : "");
            else if (OtaDataJob::noteCount() == 0)
                snprintf(msg + used, sizeof msg - used, "; data files are up to date");
            else
                snprintf(msg + used, sizeof msg - used, "; some data files could not be judged (see below)");
        }
        Log.printf("[ota] check: %s\n", msg);
        finishCheck(msg);
    }

    void failInstall(const char *why)
    {
        Log.printf("[ota] install failed: %s\n", why);
        saveResult("failed", why);
        g_haveUpdate = false;   // check again before trying again
        g_state = Idle;
    }

    /** A data install that could not even start: say why, and leave the firmware offer alone. */
    void failData(const char *why)
    {
        Log.printf("[ota] data install not started: %s\n", why);
        saveResult("failed", why);
        g_state = Idle;
    }

    void doInstallData()
    {
        if (!OtaDataJob::hasWork())
            return failData("nothing to install: check first");
        if (g_haveUpdate)
            return failData("a firmware update is on offer; install that first, then the data files");
        if (FirmwareUpdater::awaitingValidation())
            return failData("the running image is still on probation; wait until it has proved itself");
        if (!g_selfTestOk)
            return failData("signature self-test failed");
        if (WiFi.status() != WL_CONNECTED)
            return failData("not connected to WiFi");
        if (ESP.getMaxAllocHeap() < kMinHeapForTls)
            return failData("not enough free memory for a secure connection right now");
        if (!OtaDataJob::start())
            return failData("nothing to install");
        g_dataJob = true;
        g_state = Downloading;
        Log.println("[ota] data install started");
        if (g_notify)
            g_notify("Updating data");
    }

    void endDataJob()
    {
        g_dataJob = false;
        saveResult(OtaDataJob::resultFailed() ? "failed" : "data", OtaDataJob::resultText().c_str());
        const String left = OtaDataJob::summary();
        char msg[200];
        if (left.isEmpty())
            snprintf(msg, sizeof msg, "data files are up to date");
        else
            snprintf(msg, sizeof msg, "%s still to do; press Update data files to try again", left.c_str());
        setText(g_checkMsg, sizeof g_checkMsg, msg);
        g_checkedAtMs = millis();
        g_state = Idle;
    }

    void doInstall()
    {
        if (!g_haveUpdate)
            return failInstall("nothing to install: check first");
        if (FirmwareUpdater::awaitingValidation())
            return failInstall("the running image is still on probation; wait until it has proved itself");
        if (!g_selfTestOk)
            return failInstall("signature self-test failed");
        if (WiFi.status() != WL_CONNECTED)
            return failInstall("not connected to WiFi");
        if (ESP.getMaxAllocHeap() < kMinHeapForTls)
            return failInstall("not enough free memory for a secure connection right now");

        g_state = Downloading;
        g_dlGot = 0;
        g_dlTotal = g_fw.size;
        Log.printf("[ota] installing build %u (%u bytes) from %s%s\n", (unsigned)g_fw.build, (unsigned)g_fw.size,
                   g_baseUrl.c_str(), g_fw.file.c_str());
        if (g_notify)
            g_notify("Updating");

        Download d;
        d.total = g_fw.size;
        mbedtls_sha256_init(&d.sha);
        mbedtls_sha256_starts_ret(&d.sha, 0);

        HttpJsonOptions o;
        o.timeoutMs = 30000;       // inactivity, per read; the whole download takes a minute or so
        o.userAgent = g_userAgent;
        const String url = String((g_baseUrl + g_fw.file).c_str());
        const HttpJsonResult res = g_http->getStreamed(url, firmwareSink, &d, nullptr, o);
        g_http->close();

        uint8_t digest[32];
        mbedtls_sha256_finish_ret(&d.sha, digest);
        mbedtls_sha256_free(&d.sha);

        const char *why = nullptr;
        char whyBuf[96];
        if (d.failed)
            why = d.error;
        else if (res != HttpJsonResult::Ok)
        {
            snprintf(whyBuf, sizeof whyBuf, "download failed (%s)", res == HttpJsonResult::NotFound ? "HTTP 404" : "transport error");
            why = whyBuf;
        }
        else if (d.got != d.total)
        {
            snprintf(whyBuf, sizeof whyBuf, "short download: %u of %u bytes", (unsigned)d.got, (unsigned)d.total);
            why = whyBuf;
        }
        else if (memcmp(digest, g_fw.sha256, sizeof digest) != 0)
            why = "SHA-256 of the download does not match the signed manifest";
        if (why != nullptr)
        {
            if (d.begun)
                Update.abort();
            return failInstall(why);
        }
        // Only now is the slot made bootable.  end() also has the bootloader-side image checks.
        if (!Update.end(true))
        {
            Update.abort();
            return failInstall(Update.errorString());
        }

        saveU32("att_build", g_fw.build);
        saveU32("att_seq", g_fwSeq);
        saveResult("installing", "restarting into the new image");
        g_state = Restarting;
        Log.printf("[ota] build %u installed and verified; restarting\n", (unsigned)g_fw.build);
        delay(1500);   // let the log line and the HTTP reply out
        ESP.restart();
    }

    /** What happened to the last install?  Read once at boot. */
    void classifyBoot(Preferences &p)
    {
        const uint32_t attBuild = p.getUInt("att_build", 0);
        if (attBuild == 0)
            return;
        const uint32_t running = FirmwareUpdater::runningBuild();
        char detail[112];
        if (running == attBuild)
        {
            if (FirmwareUpdater::awaitingValidation())
            {
                // Not "installed" yet: this image still has to prove itself.  Keep the attempt
                // on record, so that if the bootloader reverts it the OLD image (which boots
                // next and finds att_build set) can say so.  service() finishes the job.
                g_provisional = true;
                snprintf(detail, sizeof detail, "build %u is running and proving itself", (unsigned)running);
                saveResult("proving", detail);
                return;
            }
            snprintf(detail, sizeof detail, "now running build %u", (unsigned)running);
            saveResult("installed", detail);
        }
        else if (running < attBuild)
        {
            // We asked for a newer build and are back on an older one: the bootloader
            // reverted it.  Remember it so the same build is not offered again.
            g_badBuild = attBuild;
            p.putUInt("bad_build", attBuild);
            snprintf(detail, sizeof detail, "build %u did not prove itself and was rolled back to build %u",
                     (unsigned)attBuild, (unsigned)running);
            saveResult("rolled_back", detail);
        }
        // running > attempted: someone flashed a newer image over a cable since; nothing to say.
        p.remove("att_build");
        p.remove("att_seq");
    }
}

namespace OtaUpdater
{
    void begin(HttpJson &http, NotifyFn notify, OtaDataJob::ReloadFn reload)
    {
        OtaDataJob::begin(reload);
        g_http = &http;
        g_notify = notify;
        snprintf(g_userAgent, sizeof g_userAgent, "FlightWall/%u", FirmwareUpdater::runningBuild());

        Preferences p;
        if (p.begin("ota", false))
        {
            g_storedSeq = p.getUInt("seq", 0);
            g_badBuild = p.getUInt("bad_build", 0);
            setText(g_lastResult, sizeof g_lastResult, p.getString("res", "").c_str());
            setText(g_lastDetail, sizeof g_lastDetail, p.getString("det", "").c_str());
            classifyBoot(p);
            // A newer build than the bad one was installed since: forget the bad one.
            if (g_badBuild != 0 && FirmwareUpdater::runningBuild() > g_badBuild)
            {
                g_badBuild = 0;
                p.remove("bad_build");
            }
            p.end();
        }
        g_selfTestOk = selfTest();
        Log.printf("[ota] signature self-test %s; manifest seq floor %u%s%s\n", g_selfTestOk ? "passed" : "FAILED",
                   (unsigned)g_storedSeq, g_lastResult[0] ? "; last result: " : "", g_lastResult);
        if (g_lastResult[0])
            Log.printf("[ota]   %s\n", g_lastDetail);
    }

    String manifestUrl()
    {
        Preferences p;
        String u;
        if (p.begin("ota", true))
        {
            u = p.getString("url", "");
            p.end();
        }
        return u;
    }

    bool setManifestUrl(const String &url)
    {
        String u = url;
        u.trim();
        if (!u.isEmpty() && (!Ota::isHttpsUrl(u.c_str()) || Ota::manifestBaseUrl(u.c_str()).empty()))
            return false;
        Preferences p;
        if (!p.begin("ota", false))
            return false;
        if (u.isEmpty())
            p.remove("url");
        else
            p.putString("url", u);
        p.end();
        g_haveUpdate = false;
        OtaDataJob::clear();
        g_checked = false;
        setText(g_checkMsg, sizeof g_checkMsg, "never checked");
        return true;
    }

    bool busy()
    {
        return g_state != Idle || g_request != ReqNone;
    }

    bool requestCheck()
    {
        uint8_t none = ReqNone;
        if (g_state != Idle)
            return false;
        return g_request.compare_exchange_strong(none, ReqCheck);
    }

    bool requestInstall()
    {
        uint8_t none = ReqNone;
        if (g_state != Idle || !g_haveUpdate)
            return false;
        return g_request.compare_exchange_strong(none, ReqInstall);
    }

    bool requestInstallData()
    {
        uint8_t none = ReqNone;
        if (g_state != Idle || g_haveUpdate || !OtaDataJob::hasWork() || FirmwareUpdater::awaitingValidation())
            return false;
        return g_request.compare_exchange_strong(none, ReqInstallData);
    }

    void service()
    {
        // The image installed last time has now proven itself: that is when it counts as installed.
        if (g_provisional && !FirmwareUpdater::awaitingValidation())
        {
            g_provisional = false;
            char detail[112];
            snprintf(detail, sizeof detail, "now running build %u", (unsigned)FirmwareUpdater::runningBuild());
            saveResult("installed", detail);
            Preferences p;
            if (p.begin("ota", false))
            {
                p.remove("att_build");
                p.remove("att_seq");
                p.end();
            }
        }
        if (g_dataJob)
        {
            // A few seconds at a time, so the display and the watchdog keep being served.
            if (!OtaDataJob::step(*g_http, g_userAgent, g_baseUrl, 4000))
                endDataJob();
            return;
        }
        const uint8_t req = g_request.exchange(ReqNone);
        if (req == ReqCheck)
            doCheck();
        else if (req == ReqInstall)
            doInstall();
        else if (req == ReqInstallData)
            doInstallData();
    }

    void fillSummary(JsonObject o)
    {
        o["state"] = g_state == Idle ? "idle" : g_state == Checking ? "checking" : g_state == Downloading ? "downloading" : "restarting";
        o["selftest"] = g_selfTestOk;
        o["seq"] = g_storedSeq;
        o["last_result"] = g_lastResult;
        o["last_detail"] = g_lastDetail;
        if (g_badBuild)
            o["bad_build"] = g_badBuild;
    }

    void fillStatus(JsonObject o)
    {
        fillSummary(o);
        o["url"] = manifestUrl();
        o["running_build"] = FirmwareUpdater::runningBuild();
        o["checked"] = g_checked;
        o["check_message"] = g_checkMsg;
        if (g_checked)
            o["checked_ago_s"] = (millis() - g_checkedAtMs) / 1000;
        o["can_install"] = g_haveUpdate && g_state == Idle && !FirmwareUpdater::awaitingValidation();
        if (g_haveUpdate)
        {
            JsonObject a = o["available"].to<JsonObject>();
            a["build"] = g_fw.build;
            a["version"] = g_fw.version;
            a["size"] = g_fw.size;
        }
        o["can_install_data"] = OtaDataJob::hasWork() && g_state == Idle && !g_haveUpdate
                                && !FirmwareUpdater::awaitingValidation();
        OtaDataJob::fillStatus(o["data"].to<JsonObject>());
        if (g_state == Downloading && g_dataJob)
        {
            o["progress_kind"] = "data";
            o["progress_bytes"] = OtaDataJob::itemsDone();
            o["progress_total"] = OtaDataJob::itemsTotal();
        }
        else if (g_state == Downloading)
        {
            o["progress_bytes"] = g_dlGot;
            o["progress_total"] = g_dlTotal;
        }
        if (FirmwareUpdater::awaitingValidation())
            o["note"] = "this image is still on probation; installing is blocked until it has proved itself";
    }
}
