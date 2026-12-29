#include "core/OtaDataJob.h"
#include "core/OtaBuf.h"

#include <LittleFS.h>
#include <WiFi.h>
#include <mbedtls/sha256.h>
#include <cerrno>
#include <memory>
#include <mutex>
#include <vector>

#include "models/FlightInfo.h"
#include "utils/HttpJson.h"
#include "utils/OtaData.h"
#include "utils/TlsHealth.h"
#include "utils/TelnetLogger.h"

namespace
{
    constexpr const char *kTmp = "/ota_tmp";
    constexpr const char *kFdGuard = "/ota_fd0";
    constexpr uint32_t kLogoBytes = (uint32_t)AirlineLogo::WIDTH * AirlineLogo::HEIGHT * 2;

    OtaDataJob::ReloadFn g_reload = nullptr;

    struct PendingAsset
    {
        PendingAsset(const Ota::Asset &asset, const char *why) : a(asset), reason(why) {}
        Ota::Asset  a;
        const char *reason;      // "missing" or "different"
        bool        done = false;
    };
    struct PendingLogo
    {
        PendingLogo(const Ota::LogoRef &r, bool isNew) : ref(r), fresh(isNew) {}
        Ota::LogoRef ref;
        bool         fresh;      // no local copy at all
        bool         done = false;
    };

    // The web server's task reads these (GET /api/ota) while the loop task changes them, so every
    // change and every read of more than a flag goes through this lock.
    std::mutex                g_mu;
    std::vector<PendingAsset> g_assets;
    std::vector<PendingLogo>  g_logos;
    std::vector<std::string>  g_notes;
    std::vector<OtaDataJob::Version> g_offered;     // every table the last check could judge, with the signed version
    uint32_t                  g_logosTotal = 0;     // in the index
    Ota::LogoSet              g_logoSet;
    bool                      g_haveLogoSet = false;

    // The running install
    bool         g_active = false;
    size_t       g_ai = 0, g_li = 0;
    uint32_t     g_itemsDone = 0;
    uint32_t     g_okTables = 0, g_okLogos = 0, g_failed = 0;
    bool         g_abort = false;
    bool         g_full = false;                    // the filesystem has no room for another logo
    String       g_firstError;
    String       g_result;
    bool         g_resultFailed = false;

    // ── small helpers ────────────────────────────────────────────────────────
    uint32_t freeBytes()
    {
        const size_t t = LittleFS.totalBytes(), u = LittleFS.usedBytes();
        return t > u ? (uint32_t)(t - u) : 0;
    }

    /** SHA-256 of a local file; false if it cannot be opened. */
    bool sha256File(const char *path, uint8_t out[32], uint32_t &size)
    {
        File f = LittleFS.open(path, "r");
        if (!f || f.isDirectory())
            return false;
        mbedtls_sha256_context c;
        mbedtls_sha256_init(&c);
        mbedtls_sha256_starts_ret(&c, 0);
        uint8_t buf[512];
        size = 0;
        for (;;)
        {
            const int n = f.read(buf, sizeof buf);
            if (n <= 0)
                break;
            mbedtls_sha256_update_ret(&c, buf, (size_t)n);
            size += (uint32_t)n;
        }
        f.close();
        mbedtls_sha256_finish_ret(&c, out);
        mbedtls_sha256_free(&c);
        return true;
    }

    /** Reads a file back and checks it is exactly the signed bytes.  A write can be accepted by the
     *  filesystem and still not land (a full or fragmented block, a lost flush), so what was written is
     *  never trusted until it has been read back. */
    bool readsBackAs(const char *path, uint32_t size, const uint8_t *sha, size_t shaLen)
    {
        uint8_t d[32];
        uint32_t got = 0;
        if (!sha256File(path, d, got))
        {
            Log.printf("[ota] data: read-back: cannot open %s\n", path);
            return false;
        }
        if (got != size || memcmp(d, sha, shaLen) != 0)
        {
            Log.printf("[ota] data: read-back: %s is %u bytes, expected %u%s\n", path, (unsigned)got,
                       (unsigned)size, got == size ? " (content differs)" : "");
            return false;
        }
        return true;
    }

    /** Files this job writes go through stdio, not Arduino's File: File::close() throws away
     *  fclose()'s result, and a final flush that fails (the filesystem refusing the last
     *  block) would then lose the tail of the file without a word. */
    FILE *openOut(const char *path)
    {
        return fopen((std::string("/littlefs") + path).c_str(), "wb");
    }

    /** Flushes and closes; false if any of the bytes did not reach the filesystem. */
    bool closeOut(FILE *f)
    {
        errno = 0;
        const bool flushed = fflush(f) == 0;
        const int  e1 = errno;
        errno = 0;
        const bool closed = fclose(f) == 0;
        if (!flushed || !closed)
            Log.printf("[ota] data: flush %s (errno %d), close %s (errno %d)\n", flushed ? "ok" : "FAILED", e1,
                       closed ? "ok" : "FAILED", errno);
        return flushed && closed;
    }

    void noteError(const String &what)
    {
        ++g_failed;
        if (g_firstError.isEmpty())
            g_firstError = what;
        Log.printf("[ota] data: %s\n", what.c_str());
    }

    // ── fetching ─────────────────────────────────────────────────────────────
    using OtaBuf::Buf;
    using OtaBuf::bufSink;

    HttpJsonOptions opts(const char *ua, uint32_t timeoutMs)
    {
        HttpJsonOptions o;
        o.timeoutMs = timeoutMs;
        o.userAgent = ua;
        return o;
    }

    enum class Got : uint8_t { Ok, NotFound, Transport, Content };

    /** A small file into memory.  On anything but Ok, `err` says why; Transport means the
     *  connection itself is in doubt (worth giving up on), Content means this one file is wrong. */
    Got fetchSmall(HttpJson &http, const char *ua, const String &url, size_t cap, Buf &out, String &err)
    {
        if (!out.alloc(cap))
        {
            err = "not enough memory";
            return Got::Content;
        }
        HttpJsonResult r = http.getStreamed(url, bufSink, &out, nullptr, opts(ua, 15000));
        if (r == HttpJsonResult::Failed)
        {
            // A TLS session needs two 16 KB blocks at once and the heap is shared with the display and
            // the flight fetchers, so a connect can fail for want of memory at an unlucky moment (seen
            // on the wall, always the 2nd or 3rd connection of a check).  Drop the session, give the
            // allocator a moment, and try once more before calling it a transport failure.
            const bool mem = http.lastFailureWasTlsAlloc();
            http.close();
            if (!TlsHealth::settleBeforeRetry(mem))
            {
                err = "download failed";
                return Got::Transport;
            }
            out.n = 0;
            out.over = false;
            r = http.getStreamed(url, bufSink, &out, nullptr, opts(ua, 15000));
        }
        if (r == HttpJsonResult::NotFound)
        {
            err = "not found on the server (HTTP 404)";
            return Got::NotFound;
        }
        if (r != HttpJsonResult::Ok)
        {
            err = "download failed";
            return Got::Transport;
        }
        if (out.over)
        {
            err = "larger than expected";
            return Got::Content;
        }
        return Got::Ok;
    }

    /** The logo index, read as it arrives: hashed and parsed on the fly, so the 6 KB file is never
     *  held and the only thing kept is the compact entry list.  `refs` may be used only when this
     *  returns Ok and `digestOk` is true: the entries are provisional until the whole file has
     *  matched the signed manifest. */
    struct IndexDl
    {
        IndexDl(std::vector<Ota::LogoRef> *out, size_t cap, size_t count)
            : limit(cap), reader(onEntry, out, count)
        {
            mbedtls_sha256_init(&sha);
            mbedtls_sha256_starts_ret(&sha, 0);
        }
        ~IndexDl() { mbedtls_sha256_free(&sha); }
        static void onEntry(void *ctx, const Ota::LogoRef &r) { ((std::vector<Ota::LogoRef> *)ctx)->push_back(r); }
        static void sink(void *ctx, const uint8_t *data, size_t len)
        {
            IndexDl *d = (IndexDl *)ctx;
            if (d->got + len > d->limit)
            {
                d->over = true;
                return;
            }
            mbedtls_sha256_update_ret(&d->sha, data, len);
            d->reader.feed((const char *)data, len);
            d->got += len;
        }

        size_t                 limit;
        size_t                 got = 0;
        bool                   over = false;
        mbedtls_sha256_context sha;
        Ota::LogoIndexReader   reader;
    };

    Got fetchIndex(HttpJson &http, const char *ua, const String &url, const Ota::LogoSet &set,
                   std::vector<Ota::LogoRef> &refs, bool &digestOk, String &err)
    {
        digestOk = false;
        refs.clear();
        refs.reserve(set.count);       // exact: no doubling, so no old-and-new copies at once
        // A fresh reader per attempt: a retry starts the file again from byte 0.
        std::unique_ptr<IndexDl> d(new IndexDl(&refs, set.indexSize, set.count));
        HttpJsonResult r = http.getStreamed(url, IndexDl::sink, d.get(), nullptr, opts(ua, 15000));
        if (r == HttpJsonResult::Failed)
        {
            const bool mem = http.lastFailureWasTlsAlloc();
            http.close();
            if (!TlsHealth::settleBeforeRetry(mem))
            {
                err = "download failed";
                return Got::Transport;
            }
            refs.clear();
            d.reset(new IndexDl(&refs, set.indexSize, set.count));
            r = http.getStreamed(url, IndexDl::sink, d.get(), nullptr, opts(ua, 15000));
        }
        if (r == HttpJsonResult::NotFound)
        {
            err = "not found on the server (HTTP 404)";
            return Got::NotFound;
        }
        if (r != HttpJsonResult::Ok)
        {
            err = "download failed";
            return Got::Transport;
        }
        if (d->over)
        {
            err = "larger than expected";
            return Got::Content;
        }
        uint8_t digest[32];
        mbedtls_sha256_finish_ret(&d->sha, digest);
        digestOk = d->got == set.indexSize && memcmp(digest, set.indexSha, 32) == 0
                && d->reader.finish() && refs.size() == set.count;
        return Got::Ok;
    }

    /** One table download: hashed as it arrives, optionally written to `file`. */
    struct TableDl
    {
        const Ota::Asset *a = nullptr;
        const char       *outPath = nullptr;     // null: hash only
        FILE             *file = nullptr;        // opened on the first byte, so after the connection exists
        uint32_t          got = 0;
        uint8_t           hdr[8];
        uint8_t           hdrLen = 0;
        bool              hdrChecked = false;
        bool              failed = false;
        char              error[64] = "";
        mbedtls_sha256_context sha;
    };

    void tdFail(TableDl &d, const char *why)
    {
        if (!d.failed)
        {
            d.failed = true;
            snprintf(d.error, sizeof d.error, "%s", why);
        }
    }

    void tableSink(void *ctx, const uint8_t *p, size_t n)
    {
        TableDl &d = *(TableDl *)ctx;
        if (d.failed || n == 0)
            return;
        if ((uint64_t)d.got + n > d.a->size)
            return tdFail(d, "longer than the manifest says");
        if (d.hdrLen < sizeof d.hdr)
        {
            const size_t take = min((size_t)(sizeof d.hdr - d.hdrLen), n);
            memcpy(d.hdr + d.hdrLen, p, take);
            d.hdrLen += take;
        }
        if (!d.hdrChecked && d.hdrLen >= 5)
        {
            d.hdrChecked = true;
            if (!Ota::tableHeaderOk(*d.a->spec, d.hdr, d.hdrLen, d.a->fmt))
                return tdFail(d, "not the expected table (header)");
        }
        mbedtls_sha256_update_ret(&d.sha, p, n);
        if (d.outPath && !d.file)
        {
            d.file = openOut(d.outPath);
            if (!d.file)
                return tdFail(d, "cannot create the file");
        }
        if (d.file && fwrite(p, 1, n, d.file) != n)
            return tdFail(d, "filesystem write failed (full?)");
        d.got += n;
    }

    /** Runs one download of `a`; true only when every byte arrived and the hash is the signed one. */
    bool downloadTable(HttpJson &http, const char *ua, const std::string &baseUrl, const Ota::Asset &a, const char *outPath,
                       String &err, HttpJsonResult &res)
    {
        TableDl d;
        d.a = &a;
        d.outPath = outPath;
        mbedtls_sha256_init(&d.sha);
        mbedtls_sha256_starts_ret(&d.sha, 0);
        // File descriptor 0 must not be ours while the connection ends.  Found on the wall: once
        // something has closed stdin, the filesystem hands fd 0 to the next file opened, and the
        // end of an HTTPS request then closes fd 0 again (a stray close(0) somewhere in the
        // WiFiClientSecure/HTTPClient teardown), so the file is dead before our own fclose() and
        // its last block is never committed.  An empty placeholder opened first takes fd 0 (if it
        // is free) and the real file gets another number.  The placeholder costs no data block.
        FILE *fdGuard = outPath ? openOut(kFdGuard) : nullptr;
        res = http.getStreamed(String((baseUrl + a.file).c_str()), tableSink, &d, nullptr, opts(ua, 30000));
        if (fdGuard)
        {
            fclose(fdGuard);           // may already be closed by the teardown: that is the point
            LittleFS.remove(kFdGuard);
        }
        uint8_t digest[32];
        mbedtls_sha256_finish_ret(&d.sha, digest);
        mbedtls_sha256_free(&d.sha);
        bool stored = true;
        if (d.file)
            stored = closeOut(d.file);
        if (d.failed)
            err = d.error;
        else if (res == HttpJsonResult::NotFound)
            err = "not found on the server (HTTP 404)";
        else if (res != HttpJsonResult::Ok)
            err = "download failed";
        else if (d.got != a.size)
            err = "short download";
        else if (!stored)
            err = "the filesystem could not store the file (full?)";
        else if (memcmp(digest, a.sha256, 32) != 0)
            err = "SHA-256 does not match the signed manifest";
        else
            return true;
        return false;
    }

    void installTable(HttpJson &http, const char *ua, const std::string &baseUrl, PendingAsset &p)
    {
        const Ota::Asset &a = p.a;
        const String name = a.spec->name;
        const String path = "/" + name;
        uint32_t oldSize = 0;
        if (LittleFS.exists(path))
        {
            File o = LittleFS.open(path, "r");
            oldSize = o ? (uint32_t)o.size() : 0;
        }
        const Ota::Fit fit = Ota::planReplace(a.size, oldSize, freeBytes());
        Log.printf("[ota] data: %s v%u (%u bytes), %s\n", name.c_str(), (unsigned)a.ver, (unsigned)a.size,
                   fit == Ota::Fit::Temp ? "temp file + rename" : fit == Ota::Fit::VerifyFirst ? "verify first, then replace" : "does not fit");
        if (fit == Ota::Fit::TooBig)
            return noteError(name + ": does not fit in the filesystem; nothing was changed");

        String err;
        HttpJsonResult res = HttpJsonResult::Ok;

        if (fit == Ota::Fit::Temp)
        {
            bool ok = downloadTable(http, ua, baseUrl, a, kTmp, err, res);
            if (ok && !readsBackAs(kTmp, a.size, a.sha256, 32))
            {
                ok = false;
                err = "what was written does not read back correctly (filesystem full?)";
            }
            if (!ok)
            {
                LittleFS.remove(kTmp);
                if (res == HttpJsonResult::Failed && err == "download failed")
                    g_abort = true;
                return noteError(name + ": " + err + "; the old file was kept");
            }
            if (!LittleFS.rename(kTmp, path))
            {
                LittleFS.remove(kTmp);
                return noteError(name + ": could not put the new file in place; the old file was kept");
            }
        }
        else
        {
            // Pass 1: hash only.  A bad download costs nothing but time.
            if (!downloadTable(http, ua, baseUrl, a, nullptr, err, res))
            {
                if (res == HttpJsonResult::Failed && err == "download failed")
                    g_abort = true;
                return noteError(name + ": " + err + "; the old file was kept");
            }
            // Pass 2: delete, then write the same bytes again.
            LittleFS.remove(path);
            bool ok = downloadTable(http, ua, baseUrl, a, path.c_str(), err, res);
            if (ok && !readsBackAs(path.c_str(), a.size, a.sha256, 32))
            {
                ok = false;
                err = "what was written does not read back correctly (filesystem full?)";
            }
            if (!ok)
            {
                LittleFS.remove(path);
                g_abort = true;
                noteError(name + ": " + err + " while replacing it; the table is now missing and will be restored by the next update");
                if (g_reload)
                    g_reload(a.spec->name);
                return;
            }
        }
        if (g_reload)
            g_reload(a.spec->name);
        p.done = true;
        ++g_okTables;
        Log.printf("[ota] data: %s installed\n", name.c_str());
    }

    void installLogo(HttpJson &http, const char *ua, const std::string &baseUrl, PendingLogo &p)
    {
        const String icao = p.ref.icao;
        const String path = "/logos/" + icao + ".bin";
        const uint32_t oldSize = LittleFS.exists(path) ? kLogoBytes : 0;
        if (Ota::planReplace(kLogoBytes, oldSize, freeBytes()) != Ota::Fit::Temp)
        {
            g_full = true;
            return;
        }
        const std::string rel = Ota::logoRemotePath(g_logoSet.path, p.ref.icao, p.ref.hash);
        if (rel.empty())
            return noteError(icao + ": bad logo address");
        Buf body;
        String err;
        const Got r = fetchSmall(http, ua, String((baseUrl + rel).c_str()), kLogoBytes + 1, body, err);
        if (r != Got::Ok)
        {
            if (r == Got::Transport)
                g_abort = true;
            return noteError(icao + ": " + err);
        }
        uint8_t digest[32];
        mbedtls_sha256_ret(body.p, body.n, digest, 0);
        if (body.n != kLogoBytes || memcmp(digest, p.ref.hash, 16) != 0)
            return noteError(icao + ": logo does not match the signed index");
        if (!LittleFS.exists("/logos"))
            LittleFS.mkdir("/logos");
        File f = LittleFS.open(kTmp, "w");
        if (!f)
            return noteError(icao + ": cannot create a temporary file");
        bool wrote = f.write(body.p, body.n) == body.n;
        f.close();
        wrote = wrote && readsBackAs(kTmp, kLogoBytes, digest, 16);
        if (!wrote || !LittleFS.rename(kTmp, path))
        {
            LittleFS.remove(kTmp);
            return noteError(icao + ": could not be written");
        }
        p.done = true;
        ++g_okLogos;
    }

    void finish()
    {
        g_active = false;
        {
            // Keep only what is still out of date, so the next press retries exactly that.
            std::lock_guard<std::mutex> lock(g_mu);
            for (size_t i = g_assets.size(); i-- > 0;)
                if (g_assets[i].done)
                    g_assets.erase(g_assets.begin() + i);
            for (size_t i = g_logos.size(); i-- > 0;)
                if (g_logos[i].done)
                    g_logos.erase(g_logos.begin() + i);
        }
        if (LittleFS.exists(kTmp))
            LittleFS.remove(kTmp);
        if (LittleFS.exists(kFdGuard))
            LittleFS.remove(kFdGuard);

        String s;
        if (g_okTables)
            s += String(g_okTables) + (g_okTables == 1 ? " data file" : " data files");
        if (g_okLogos)
            s += (s.isEmpty() ? "" : " and ") + String(g_okLogos) + (g_okLogos == 1 ? " logo" : " logos");
        s = s.isEmpty() ? String("nothing installed") : "installed " + s;
        if (g_full)
            s += "; the filesystem is full, so some logos were not added";
        if (g_failed)
            s += "; " + String(g_failed) + " failed (" + g_firstError + ")";
        g_result = s;
        g_resultFailed = g_failed > 0 || g_full || g_abort;
        Log.printf("[ota] data: %s\n", g_result.c_str());
    }
}

namespace OtaDataJob
{
    void begin(ReloadFn reload)
    {
        g_reload = reload;      // LittleFS is not mounted yet when this runs: touch no files here
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_assets.clear();
        g_logos.clear();
        g_notes.clear();
        g_offered.clear();
        g_logosTotal = 0;
        g_haveLogoSet = false;
    }

    void check(HttpJson &http, const char *ua, const std::string &baseUrl, const char *manifest, size_t len,
               uint32_t runningBuild)
    {
        clear();
        TlsHealth::logStage("check start");
        // Results are built privately and swapped in at the end, so a reader never sees half of them.
        const Ota::DataOffer offer = Ota::parseData(manifest, len, runningBuild, kLogoBytes);
        TlsHealth::logStage("manifest data parse");
        std::vector<PendingAsset> assets;
        std::vector<PendingLogo>  logos;
        std::vector<std::string>  notes = offer.notes;
        std::vector<OtaDataJob::Version> offered;
        Ota::LogoSet              logoSet;
        uint32_t                  logosTotal = 0;

        for (const Ota::Asset &a : offer.assets)
        {
            offered.push_back({a.spec->name, a.ver});
            const String path = String("/") + a.spec->name;
            uint8_t have[32];
            uint32_t size = 0;
            const bool exists = sha256File(path.c_str(), have, size);
            if (exists && memcmp(have, a.sha256, 32) == 0)
                continue;                       // already the signed file
            assets.push_back(PendingAsset(a, exists ? "different" : "missing"));
        }

        if (offer.hasLogos)
        {
            String err;
            bool digestOk = false;
            std::vector<Ota::LogoRef> refs;
            const Got r = fetchIndex(http, ua, String((baseUrl + offer.logos.indexFile).c_str()), offer.logos,
                                     refs, digestOk, err);
            // Nothing further is fetched, so give back the session before the 172 file hashes below.
            // doCheck closes it again; that is harmless.
            http.close();
            TlsHealth::logStage("logo index download, session closed");
            if (r != Got::Ok)
                notes.push_back("logos: index " + std::string(err.c_str()));
            else if (!digestOk)
                notes.push_back("logos: index does not match the signed manifest, ignored");
            else
            {
                logoSet = offer.logos;
                logosTotal = refs.size();
                for (const Ota::LogoRef &ref : refs)
                {
                    // One tick between files, so the web server's task and the watchdog get the CPU
                    // during what is otherwise ~14 s of flash reads.
                    vTaskDelay(1);
                    const String path = String("/logos/") + ref.icao + ".bin";
                    uint8_t have[32];
                    uint32_t size = 0;
                    const bool exists = sha256File(path.c_str(), have, size);
                    if (exists && size == kLogoBytes && memcmp(have, ref.hash, 16) == 0)
                        continue;
                    logos.push_back(PendingLogo(ref, !exists));
                }
            }
        }
        TlsHealth::logStage("logo hashing");
        Log.printf("[ota] data check: %u tables and %u of %u logos out of date\n", (unsigned)assets.size(),
                   (unsigned)logos.size(), (unsigned)logosTotal);

        std::lock_guard<std::mutex> lock(g_mu);
        g_assets.swap(assets);
        g_logos.swap(logos);
        g_notes.swap(notes);
        g_offered.swap(offered);
        g_logoSet = logoSet;
        g_haveLogoSet = logosTotal > 0;
        g_logosTotal = logosTotal;
    }

    String summary()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (g_assets.empty() && g_logos.empty())
            return "";
        String s;
        if (!g_assets.empty())
            s += String((unsigned)g_assets.size()) + (g_assets.size() == 1 ? " data file" : " data files");
        if (!g_logos.empty())
            s += (s.isEmpty() ? "" : " and ") + String((unsigned)g_logos.size()) + (g_logos.size() == 1 ? " logo" : " logos");
        return s + " out of date";
    }

    void versions(std::vector<Version> &out, bool &haveLogos, uint32_t &logosVer)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        out.clear();
        for (const Version &v : g_offered)
        {
            bool behind = false;
            for (const PendingAsset &p : g_assets)
                if (v.name == p.a.spec->name && !p.done)
                    behind = true;
            out.push_back({v.name, behind ? 0u : v.ver});
        }
        haveLogos = g_haveLogoSet;
        logosVer = 0;
        if (g_haveLogoSet)
        {
            bool behind = false;
            for (const PendingLogo &l : g_logos)
                if (!l.done)
                    behind = true;
            logosVer = behind ? 0 : g_logoSet.ver;
        }
    }

    bool hasWork()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return !g_assets.empty() || !g_logos.empty();
    }
    size_t noteCount()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return g_notes.size();
    }
    bool active() { return g_active; }

    bool start()
    {
        if (g_active || !hasWork())
            return false;
        // A temp file left by a power cut mid-download is only wasted blocks, and they would
        // skew the choice of how to replace a big table.
        if (LittleFS.exists(kTmp))
            LittleFS.remove(kTmp);
        if (LittleFS.exists(kFdGuard))
            LittleFS.remove(kFdGuard);
        g_active = true;
        g_ai = g_li = 0;
        g_itemsDone = 0;
        g_okTables = g_okLogos = g_failed = 0;
        g_abort = g_full = false;
        g_firstError = "";
        g_result = "";
        g_resultFailed = false;
        return true;
    }

    bool step(HttpJson &http, const char *ua, const std::string &baseUrl, uint32_t budgetMs)
    {
        if (!g_active)
            return false;
        const uint32_t t0 = millis();
        while (!g_abort && !g_full && millis() - t0 < budgetMs)
        {
            if (WiFi.status() != WL_CONNECTED)
            {
                noteError("WiFi was lost");
                g_abort = true;
                break;
            }
            if (g_ai < g_assets.size())
                installTable(http, ua, baseUrl, g_assets[g_ai++]);
            else if (g_li < g_logos.size())
                installLogo(http, ua, baseUrl, g_logos[g_li++]);
            else
                break;
            ++g_itemsDone;
            if (g_ai >= g_assets.size() && g_li >= g_logos.size())
                break;
        }
        if (g_abort || g_full || (g_ai >= g_assets.size() && g_li >= g_logos.size()))
        {
            http.close();
            finish();
            return false;
        }
        return true;
    }

    uint32_t itemsDone() { return g_itemsDone; }
    uint32_t itemsTotal()
    {
        std::lock_guard<std::mutex> lock(g_mu);
        return (uint32_t)(g_assets.size() + g_logos.size());
    }
    String   resultText() { return g_result; }
    bool     resultFailed() { return g_resultFailed; }

    void fillStatus(JsonObject o)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        JsonArray a = o["tables"].to<JsonArray>();
        for (const PendingAsset &p : g_assets)
        {
            JsonObject e = a.add<JsonObject>();
            e["name"] = p.a.spec->name;
            e["ver"] = p.a.ver;
            e["why"] = p.reason;
        }
        uint32_t fresh = 0;
        for (const PendingLogo &l : g_logos)
            if (l.fresh)
                ++fresh;
        o["logos_new"] = fresh;
        o["logos_changed"] = (uint32_t)g_logos.size() - fresh;
        o["logos_total"] = g_logosTotal;
        o["fs_free"] = freeBytes();
        if (!g_notes.empty())
        {
            JsonArray n = o["notes"].to<JsonArray>();
            for (const std::string &s : g_notes)
                n.add(s.c_str());
        }
    }
}
