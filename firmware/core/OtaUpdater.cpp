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
#include "core/OtaBuf.h"
#include "core/OtaDataJob.h"
#include "core/OtaReporter.h"
#include "core/OtaSelfTestVector.h"
#include "utils/HttpJson.h"
#include "utils/OtaManifest.h"
#include "utils/OtaSchedule.h"
#include "utils/TlsHealth.h"
#include "utils/TelnetLogger.h"

namespace
{
    // ── limits ───────────────────────────────────────────────────────────────
    // A real manifest is ~1.7 KB.  The buffer is taken BEFORE the TLS session (see OtaBuf.h), out of the
    // one big free block the session needs two 16.8 KB pieces of: on this heap (largest block ~45 KB) an
    // 8 KB buffer made every connect fail with "no room for a TLS session" (wall test, 2026-12-18).
    constexpr size_t   kMaxManifestBytes = 4 * 1024;
    constexpr size_t   kMaxSigBytes      = 256;      // base64 of a 72-byte DER signature is 96
    constexpr size_t   kMaxDerBytes      = 128;      // an ECDSA P-256 signature is 70-72
    // A TLS session needs two 16.8 KB blocks of 8-bit memory.  Asked of the real allocator
    // (TlsHealth::sessionsFit), not ESP.getMaxAllocHeap(): that also counts word-only memory,
    // sat at a constant 45,044 while connects were failing, and so never refused anything.
    constexpr uint8_t  kSessionsNeeded   = 2;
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

    // Settings (NVS, namespace "ota") and the automatic schedule (utils/OtaSchedule.h)
    uint8_t  g_auto      = OtaSchedule::kDefaultAuto;
    uint16_t g_intervalH = OtaSchedule::kDefaultIntervalHours;
    uint8_t  g_when      = OtaSchedule::kDefaultWhen;
    bool     g_haveUrl   = false;                   // cached: service() runs every 10 ms, NVS is slow
    std::string g_reportBase;                       // the manifest's folder, where report.php lives
    OtaSchedule::Timer g_timer;
    OtaUpdater::ProbeFn g_nightFn   = nullptr;      // is the night window on?
    OtaUpdater::ProbeFn g_flightsFn = nullptr;      // is a flight on show?
    std::atomic<bool> g_windowOpen{true};           // refreshed on the loop task about once a second
    uint32_t g_windowAtMs = 0;
    bool     g_pollRun = false;                     // the check now running was started by the timer
    bool     g_channelProved = false;               // a signature-verified manifest was fetched this boot
    HttpValidators g_val;                           // ETag / Last-Modified of the last VERIFIED manifest
    bool     g_haveVal = false;
    uint32_t g_curSeq = 0;                          // seq of the manifest the offers below came from
    uint32_t g_autoFwSeq = 0;                       // an automatic firmware install was started for this seq
    uint32_t g_autoDataSeq = 0;                     // ... and a data install
    bool     g_checkWasPoll = false;                // the last finished check was an automatic one
    bool     g_checkUnchanged = false;              // ... and the host answered 304

    // How a check ended, for the schedule.
    enum class Outcome : uint8_t
    {
        Verified,      // a genuine, signature-verified manifest was read (or the host said unchanged)
        Failed,        // could not get one: network, memory, host down, a signature that does not verify
        Unavailable,   // could not even try (no WiFi): not a failure
    };
    Outcome g_outcome = Outcome::Unavailable;
    char    g_goodMsg[200] = "";      // the message of the last check that read a genuine manifest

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

    OtaReporter::OtaInfo reportInfo()
    {
        OtaReporter::OtaInfo i;
        i.seq = g_storedSeq;
        i.result = g_lastResult;
        i.error = g_lastDetail;
        return i;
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
    enum class Fetch : uint8_t { Ok, NotModified, Failed };

    /** Fetch a small file into `out`, which the caller has already allocated (see OtaBuf.h).
     *  `hdr` are extra request headers (a conditional GET); `val` receives the reply's
     *  ETag / Last-Modified.  On Failed, `err` says why. */
    Fetch fetchSmall(const String &url, OtaBuf::Buf &out, String &err, const HttpHeader *hdr = nullptr,
                     uint8_t nHdr = 0, HttpValidators *val = nullptr)
    {
        HttpJsonOptions o;
        o.timeoutMs = 15000;
        o.userAgent = g_userAgent;
        o.extraHeaders = hdr;
        o.extraHeaderCount = nHdr;
        o.validatorsOut = val;
        out.reset();
        HttpJsonResult r = g_http->getStreamed(url, OtaBuf::bufSink, &out, nullptr, o);
        if (r == HttpJsonResult::Failed)
        {
            // A TLS session needs two 16 KB blocks at once and the heap is shared with the display
            // and the flight fetchers, so a connect can fail for want of memory at an unlucky moment
            // (seen on the wall, always the 2nd or 3rd connection of a check).  Drop the session,
            // give the allocator a moment, and try once more.
            // Waits for room rather than for a fixed time: the buffer the caller took first has already
            // eaten into the one big block, and a failed connect (even a network one) changes nothing.
            const bool mem = g_http->lastFailureWasTlsAlloc();
            g_http->close();
            if (!TlsHealth::settleBeforeRetry(mem))
            {
                err = "not enough free memory for a secure connection right now";
                return Fetch::Failed;
            }
            out.reset();
            r = g_http->getStreamed(url, OtaBuf::bufSink, &out, nullptr, o);
        }
        if (r == HttpJsonResult::NotModified)
            return Fetch::NotModified;
        if (r == HttpJsonResult::NotFound)
        {
            err = "not found (HTTP 404)";
            return Fetch::Failed;
        }
        if (r != HttpJsonResult::Ok)
        {
            err = String("download failed (") + (g_http->lastStatus() > 0 ? "HTTP " + String(g_http->lastStatus())
                                                                           : String("connection error ") + g_http->lastStatus()) + ")";
            return Fetch::Failed;
        }
        if (out.over)
        {
            err = "file is larger than expected";
            return Fetch::Failed;
        }
        return Fetch::Ok;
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
    void finishCheck(const char *message, Outcome outcome)
    {
        setText(g_checkMsg, sizeof g_checkMsg, message);
        g_checkedAtMs = millis();
        g_checked = true;
        g_outcome = outcome;
        g_checkWasPoll = g_pollRun;
        g_checkUnchanged = false;
        if (outcome == Outcome::Verified)
            setText(g_goodMsg, sizeof g_goodMsg, message);
        g_state = Idle;
    }

    /** `conditional`: an automatic poll, which asks the host "changed since the one I verified?"
     *  and skips everything when the answer is 304.  A check pressed by hand always reads it all. */
    void doCheck(bool conditional)
    {
        g_state = Checking;
        if (!conditional)
            g_haveUpdate = false;
        const String url = OtaUpdater::manifestUrl();
        if (url.isEmpty())
            return finishCheck("no manifest URL is set", Outcome::Unavailable);
        if (!g_selfTestOk)
            return finishCheck("signature self-test failed: updates are disabled", Outcome::Failed);
        if (WiFi.status() != WL_CONNECTED)
            return finishCheck("not connected to WiFi", Outcome::Unavailable);
        // Taken before any connection exists; see OtaBuf.h.  The signature buffer is small enough to
        // be taken once the session is up.
        OtaBuf::Buf manifest, sigText;
        if (!manifest.alloc(kMaxManifestBytes))
            return finishCheck("not enough free memory for a secure connection right now", Outcome::Failed);
        // Asked AFTER the buffer is taken: it comes out of the one big block a session needs two
        // pieces of, so a gate run before it said "room" when the buffer had already used it up
        // (wall log, 2026-12-29: largest block 42,996 B before, 32,756 B after, 33.6 KB needed).
        if (!TlsHealth::waitForSessions(kSessionsNeeded, 3000))
            return finishCheck("not enough free memory for a secure connection right now", Outcome::Failed);

        String err;
        HttpHeader cond[2];
        uint8_t nCond = 0;
        if (conditional && g_haveVal)
        {
            if (g_val.etag[0])
                cond[nCond++] = {"If-None-Match", g_val.etag};
            if (g_val.lastModified[0])
                cond[nCond++] = {"If-Modified-Since", g_val.lastModified};
        }
        HttpValidators fresh;
        TlsHealth::logStage("check buffers taken");
        const Fetch fm = fetchSmall(url, manifest, err, cond, nCond, &fresh);
        TlsHealth::logStage("manifest download");
        if (fm == Fetch::Failed)
            return finishCheck((String("manifest: ") + err).c_str(), Outcome::Failed);
        if (fm == Fetch::NotModified)
        {
            // The same manifest this wall already verified this boot: its offers still stand, and
            // nothing else needs fetching.  (Local files are not re-hashed; "Check now" does that.)
            g_http->close();
            // After a failed poll the page would still say so: restore what the verified check said.
            setText(g_checkMsg, sizeof g_checkMsg, g_goodMsg);
            g_checkedAtMs = millis();
            g_checkWasPoll = g_pollRun;
            g_checkUnchanged = true;
            g_outcome = Outcome::Verified;
            g_state = Idle;
            Log.println("[ota] check: manifest unchanged (HTTP 304)");
            return;
        }
        g_haveVal = false;        // only a signature-verified manifest earns validators
        g_haveUpdate = false;
        // The connection is kept for the next request (the signature, then the logo index): a second
        // TLS handshake needs two 16 KB blocks and is the thing that fails on a fragmented heap.
        if (!sigText.alloc(kMaxSigBytes))
            return finishCheck("not enough free memory for a secure connection right now", Outcome::Failed);
        if (fetchSmall(sigUrlFor(url), sigText, err) == Fetch::Failed)
            return finishCheck((String("signature file: ") + err).c_str(), Outcome::Failed);

        uint8_t der[kMaxDerBytes];
        const size_t derLen = Ota::base64Decode((const char *)sigText.p, sigText.n, der, sizeof der);
        sigText.release();
        TlsHealth::logStage("signature download");
        manifest.shrinkToFit();      // the unused part of the 4 KB taken up front
        if (derLen == 0 || !verifyManifest(manifest.p, manifest.n, der, derLen))
        {
            Log.println("[ota] manifest signature did NOT verify; ignoring this release");
            return finishCheck("REFUSED: the manifest's signature does not verify", Outcome::Failed);
        }
        TlsHealth::logStage("signature verify");
        // A genuine manifest was fetched over this image's own network path: that is the proof of
        // life a new image owes the bootloader even while the flight fetch is suppressed at night.
        g_channelProved = true;
        g_val = fresh;
        g_haveVal = fresh.any();

        const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);
        Ota::Context ctx{FirmwareUpdater::buildTarget(), FirmwareUpdater::runningBuild(), g_storedSeq,
                         next ? (uint32_t)next->size : kDefaultSlotBytes, g_badBuild};
        const Ota::Result r = Ota::evaluate((const char *)manifest.p, manifest.n, ctx);
        TlsHealth::logStage("manifest evaluate");
        if (r.seq != 0)
            g_curSeq = r.seq;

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
            OtaDataJob::check(*g_http, g_userAgent, g_baseUrl, (const char *)manifest.p, manifest.n,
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
        Log.printf("[ota] check%s: %s\n", g_pollRun ? " (automatic)" : "", msg);
        finishCheck(msg, Outcome::Verified);
    }

    void failInstall(const char *why)
    {
        Log.printf("[ota] install failed: %s\n", why);
        saveResult("failed", why);
        OtaReporter::push("failed", why);
        g_haveUpdate = false;   // check again before trying again
        g_state = Idle;
    }

    /** A data install that could not even start: say why, and leave the firmware offer alone. */
    void failData(const char *why)
    {
        Log.printf("[ota] data install not started: %s\n", why);
        saveResult("failed", why);
        OtaReporter::push("failed", why);
        g_state = Idle;
    }

    /** `autoRun`: started by the timer's own rules.  The page's button keeps "firmware first"; an
     *  automatic data install in "data files only" mode must not wait for a firmware update the
     *  user has chosen not to take automatically (a table that needs newer firmware carries
     *  `min_fw` and is skipped on its own). */
    void doInstallData(bool autoRun = false)
    {
        if (!OtaDataJob::hasWork())
            return failData("nothing to install: check first");
        if (g_haveUpdate && !autoRun)
            return failData("a firmware update is on offer; install that first, then the data files");
        if (FirmwareUpdater::awaitingValidation())
            return failData("the running image is still on probation; wait until it has proved itself");
        if (!g_selfTestOk)
            return failData("signature self-test failed");
        if (WiFi.status() != WL_CONNECTED)
            return failData("not connected to WiFi");
        if (TlsHealth::sessionsFit() < kSessionsNeeded)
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
        OtaReporter::push(OtaDataJob::resultFailed() ? "failed" : "asset_installed", OtaDataJob::resultText().c_str());
        const String left = OtaDataJob::summary();
        char msg[200];
        if (left.isEmpty())
            snprintf(msg, sizeof msg, "data files are up to date");
        else
            snprintf(msg, sizeof msg, "%s still to do; press Update data files to try again", left.c_str());
        if (g_haveUpdate)     // the firmware offer is still standing (data-only mode, or a closed window)
        {
            char with[200];
            snprintf(with, sizeof with, "build %u is available; %s", (unsigned)g_fw.build, msg);
            setText(msg, sizeof msg, with);
        }
        setText(g_checkMsg, sizeof g_checkMsg, msg);
        setText(g_goodMsg, sizeof g_goodMsg, msg);   // what a later 304 will restore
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
        if (TlsHealth::sessionsFit() < kSessionsNeeded)
            return failInstall("not enough free memory for a secure connection right now");

        g_state = Downloading;
        g_dlGot = 0;
        g_dlTotal = g_fw.size;
        {
            // Best effort and short: tell the server before the restart that follows a good install.
            char what[40];
            snprintf(what, sizeof what, "build %u", (unsigned)g_fw.build);
            OtaReporter::push("update_started", what);
            OtaReporter::flush(*g_http, g_userAgent, g_reportBase, reportInfo());
        }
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

    // ── the automatic part ───────────────────────────────────────────────────
    /** A check, by hand or from the timer; then the timer is told how it went. */
    void runCheck(bool poll)
    {
        g_pollRun = poll;
        doCheck(poll);
        g_pollRun = false;
        const uint32_t now = millis();
        const uint32_t rnd = esp_random();
        switch (g_outcome)
        {
        case Outcome::Verified:    g_timer.verified(now, g_intervalH, rnd); break;
        case Outcome::Failed:      if (poll) g_timer.failed(now, g_intervalH, rnd); break;
        case Outcome::Unavailable: if (poll) g_timer.deferred(now); break;
        }
        if (g_outcome == Outcome::Verified)
            OtaReporter::push("poll", g_haveUpdate ? "update available" : OtaDataJob::hasWork() ? "data files behind" : "up to date");
        else if (g_outcome == Outcome::Failed && strncmp(g_checkMsg, "REFUSED", 7) == 0)
            OtaReporter::push("failed", "manifest signature does not verify");
        if (poll && g_outcome == Outcome::Failed)
            Log.printf("[ota] automatic check failed (%u in a row); next try in %u min\n", (unsigned)g_timer.failures(),
                       (unsigned)(g_timer.untilDue(now) / OtaSchedule::kMinute));
    }

    /** Once a second: may an install start now?  Asks main.cpp's probes on THIS task only, because
     *  they read the flight list, which the web server's task must not touch. */
    bool windowOpenNow()
    {
        const uint32_t now = millis();
        if (g_windowAtMs == 0 || now - g_windowAtMs >= 1000)
        {
            g_windowAtMs = now ? now : 1;
            const bool night = g_nightFn ? g_nightFn() : false;
            const bool flights = g_flightsFn ? g_flightsFn() : false;
            g_windowOpen = OtaSchedule::installWindowOpen(g_when, night, flights);
        }
        return g_windowOpen;
    }

    /** Called when nothing was asked for: the timer's check, and the installs the settings allow. */
    void autoStep()
    {
        if (g_state != Idle || g_auto == OtaSchedule::AutoOff || !g_haveUrl || !g_selfTestOk)
            return;
        const uint32_t now = millis();
        if (g_timer.due(now))
        {
            if (WiFi.status() != WL_CONNECTED)
                g_timer.deferred(now);
            else
                runCheck(true);
            return;
        }
        // Installs.  Never while the running image is still on probation (its predecessor is the
        // rollback target), once per manifest (a failure waits for a new release or a button), and
        // only inside the install window.
        if (FirmwareUpdater::awaitingValidation() || WiFi.status() != WL_CONNECTED)
            return;
        if (g_haveUpdate && OtaSchedule::mayInstallFirmware(g_auto))
        {
            // Firmware first: the data files wait until it is in (or has failed once).
            if (g_autoFwSeq != g_curSeq && windowOpenNow())
            {
                g_autoFwSeq = g_curSeq;
                Log.printf("[ota] automatic install of build %u\n", (unsigned)g_fw.build);
                doInstall();
            }
        }
        else if (OtaDataJob::hasWork() && OtaSchedule::mayInstallData(g_auto))
        {
            if (g_autoDataSeq != g_curSeq && windowOpenNow())
            {
                g_autoDataSeq = g_curSeq;
                Log.println("[ota] automatic install of data files");
                doInstallData(true);
            }
        }
    }

    /** One line for the page about what the automatic part is waiting for, or "". */
    void autoNote(char *out, size_t cap)
    {
        out[0] = '\0';
        if (g_auto == OtaSchedule::AutoOff || !g_haveUrl || g_state != Idle)
            return;
        if (g_haveUpdate && OtaSchedule::mayInstallFirmware(g_auto))
        {
            if (FirmwareUpdater::awaitingValidation())
                snprintf(out, cap, "build %u will install once the running image has proved itself", (unsigned)g_fw.build);
            else if (g_autoFwSeq == g_curSeq && g_curSeq != 0)
                snprintf(out, cap, "the automatic install of build %u did not finish; press Install to try again", (unsigned)g_fw.build);
            else if (!g_windowOpen)
                snprintf(out, cap, "build %u will install when the wall is quiet", (unsigned)g_fw.build);
        }
        else if (!(g_haveUpdate && OtaSchedule::mayInstallFirmware(g_auto)) && OtaDataJob::hasWork()
                 && OtaSchedule::mayInstallData(g_auto))
        {
            if (FirmwareUpdater::awaitingValidation())
                snprintf(out, cap, "data files will install once the running image has proved itself");
            else if (g_autoDataSeq == g_curSeq && g_curSeq != 0)
                snprintf(out, cap, "the automatic data install did not finish; press Update data files to try again");
            else if (!g_windowOpen)
                snprintf(out, cap, "data files will install when the wall is quiet");
        }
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
            OtaReporter::push("installed", detail);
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
            OtaReporter::push("rolled_back", detail);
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
        OtaReporter::begin(FirmwareUpdater::resetReason());   // before classifyBoot, which queues lifecycle events
        snprintf(g_userAgent, sizeof g_userAgent, "FlightWall/%u", FirmwareUpdater::runningBuild());

        Preferences p;
        if (p.begin("ota", false))
        {
            g_storedSeq = p.getUInt("seq", 0);
            g_badBuild = p.getUInt("bad_build", 0);
            g_auto = OtaSchedule::clampAuto(p.getUChar("auto", OtaSchedule::kDefaultAuto));
            g_intervalH = OtaSchedule::clampInterval(p.getUShort("int_h", OtaSchedule::kDefaultIntervalHours));
            g_when = OtaSchedule::clampWhen(p.getUChar("when", OtaSchedule::kDefaultWhen));
            {
                const String u = p.getString("url", "");
                g_haveUrl = u.length() > 0;
                g_reportBase = Ota::manifestBaseUrl(u.c_str());
            }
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
        // An image still on probation looks sooner: a verified manifest is what proves it (see main.cpp).
        g_timer.start(millis(), FirmwareUpdater::awaitingValidation(), esp_random());
        Log.printf("[ota] automatic updates: %s, every %u h, install %s; first check in %u s\n",
                   g_auto == OtaSchedule::AutoOff ? "off" : g_auto == OtaSchedule::AutoCheck ? "check only"
                   : g_auto == OtaSchedule::AutoData ? "data files" : "firmware and data files",
                   (unsigned)g_intervalH, g_when == OtaSchedule::WhenAny ? "any time" : "when quiet",
                   (unsigned)(g_timer.untilDue(millis()) / 1000));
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
        g_haveUrl = !u.isEmpty();
        g_reportBase = Ota::manifestBaseUrl(u.c_str());
        g_haveVal = false;
        g_haveUpdate = false;
        OtaDataJob::clear();
        g_checked = false;
        setText(g_checkMsg, sizeof g_checkMsg, "never checked");
        return true;
    }

    void setViewerProbes(ProbeFn nightActive, ProbeFn flightsOnShow)
    {
        g_nightFn = nightActive;
        g_flightsFn = flightsOnShow;
    }

    bool channelProved()
    {
        return g_channelProved;
    }

    bool setSettings(int autoMode, int intervalHours, int when)
    {
        if (autoMode < 0 || autoMode > OtaSchedule::kAutoMax || when < 0 || when > OtaSchedule::kWhenMax
            || intervalHours < OtaSchedule::kMinIntervalHours || intervalHours > OtaSchedule::kMaxIntervalHours)
            return false;
        Preferences p;
        if (!p.begin("ota", false))
            return false;
        p.putUChar("auto", (uint8_t)autoMode);
        p.putUShort("int_h", (uint16_t)intervalHours);
        p.putUChar("when", (uint8_t)when);
        p.end();
        const bool wasOff = g_auto == OtaSchedule::AutoOff;
        g_auto = (uint8_t)autoMode;
        g_intervalH = (uint16_t)intervalHours;
        g_when = (uint8_t)when;
        // Turned on just now: look soon, but not before the reply to the page has gone out.
        if (wasOff && g_auto != OtaSchedule::AutoOff)
            g_timer.deferred(millis(), 20 * OtaSchedule::kSecond);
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
            OtaReporter::push("installed", detail);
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
            runCheck(false);
        else if (req == ReqInstall)
            doInstall();
        else if (req == ReqInstallData)
            doInstallData();
        else
            autoStep();
        // Status reports go last and only when nothing else is running.
        if (g_state == Idle && g_request == ReqNone)
            OtaReporter::service(*g_http, g_userAgent, g_reportBase, reportInfo());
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
        OtaReporter::fillStatus(o["report"].to<JsonObject>());
        o["auto"] = g_auto;
        o["interval_h"] = g_intervalH;
        o["when"] = g_when;
        o["channel_proved"] = g_channelProved;
        if (g_auto != OtaSchedule::AutoOff && g_haveUrl && g_selfTestOk)
        {
            o["next_check_s"] = g_timer.untilDue(millis()) / 1000;
            if (g_timer.failures())
                o["check_failures"] = g_timer.failures();
        }
        if (g_checked)
        {
            o["check_auto"] = g_checkWasPoll;
            o["check_unchanged"] = g_checkUnchanged;
        }
        char note[120];
        autoNote(note, sizeof note);
        if (note[0])
            o["auto_note"] = note;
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
