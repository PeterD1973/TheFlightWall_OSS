#pragma once
/*
Purpose: The decisions behind updating the lookup tables and logos from a release manifest
whose signature has ALREADY verified (core/OtaUpdater.cpp checks it first).  Pure logic: no
Arduino, no filesystem, no mbedtls, so `pio test -e native` covers every rule.  The device
side that fetches and writes the files is core/OtaData.cpp.

What a manifest may ask for, and what this file refuses:

  * Only the tables this firmware knows (kAssetSpecs).  The LOCAL path is always
    "/" + the table's name from that list: a manifest never chooses where on the device a
    file is written.  Unknown names are ignored, so a newer release can add a table that an
    older firmware simply does not take.
  * A table is taken only if its header version ("fmt") is one this firmware can read and
    the running build is at least the entry's `min_fw`.  Otherwise it is left alone and the
    reason is kept, so the page can say "waiting for a newer firmware".
  * Remote file names are plain relative names under data/ (same rule as the signing tool).
  * Logos are individual files named by the first 128 bits of their SHA-256, listed in an
    index whose own hash the manifest carries: manifest -> index -> each logo.

Where the bytes go is decided by planReplace(): temp file and atomic rename when there is
room for both copies; otherwise (the 112 KB and 72 KB tables on a nearly full 1 MB
filesystem) the new copy is first downloaded just to be hashed, and only then is the old one
deleted and the new one written.  See docs/OTA-PLAN.md section 5.
*/

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <ArduinoJson.h>
#include "utils/OtaManifest.h"

namespace Ota
{
    /** The tables a release can carry.  `fmtMin..fmtMax` is what this firmware's store can read. */
    struct AssetSpec
    {
        const char *name;     // also the file name under /
        const char *magic;    // first four bytes
        uint8_t     fmtMin;
        uint8_t     fmtMax;
    };

    // Keep in step with the stores: AirportNameStore (v2), IataCodeStore (v1-2),
    // NameTableStore for airlines and aircraft (v1), OwnerStore (v1).
    static const AssetSpec kAssetSpecs[] = {
        {"aircraft.bin", "FWAC", 1, 1},
        {"airlines.bin", "FWAL", 1, 1},
        {"airports.bin", "FWAP", 2, 2},
        {"iata.bin",     "FWIA", 1, 2},
        {"owners.bin",   "FWOW", 1, 1},
    };

    inline const AssetSpec *findAssetSpec(const char *name)
    {
        for (const AssetSpec &s : kAssetSpecs)
            if (strcmp(s.name, name) == 0)
                return &s;
        return nullptr;
    }

    /** One table that is on offer AND acceptable to this firmware. */
    struct Asset
    {
        const AssetSpec *spec = nullptr;
        uint32_t         ver = 0;
        uint32_t         fmt = 0;
        uint32_t         size = 0;
        std::string      file;          // relative to the manifest's folder, under data/
        uint8_t          sha256[32] = {};
    };

    struct LogoSet
    {
        uint32_t    ver = 0;
        uint32_t    count = 0;
        std::string path;               // template with {icao} and {h12}
        std::string indexFile;
        uint32_t    indexSize = 0;
        uint8_t     indexSha[32] = {};
    };

    struct DataOffer
    {
        std::vector<Asset>       assets;
        bool                     hasLogos = false;
        LogoSet                  logos;
        std::vector<std::string> notes;   // why something on offer was left alone
    };

    constexpr size_t kMaxIndexBytes = 24 * 1024;   // ~37 bytes a logo
    constexpr size_t kMaxLogos      = 400;

    /** A name that may appear in a remote file name: a plain relative name under data/. */
    inline bool dataFileOk(const std::string &f)
    {
        return f.compare(0, 5, "data/") == 0 && safeRelativeName(f.c_str());
    }

    inline std::string logoRemotePath(const std::string &tmpl, const char *icao, const uint8_t *hash);

    inline std::string lowerHex(const uint8_t *b, size_t n)
    {
        static const char *d = "0123456789abcdef";
        std::string s;
        for (size_t i = 0; i < n; ++i)
        {
            s += d[b[i] >> 4];
            s += d[b[i] & 15];
        }
        return s;
    }

    /**
     * What the manifest offers in the way of tables and logos.  Never fails as a whole: an
     * entry that is malformed, too new for this firmware, or in a format it cannot read is
     * skipped with a note, and the rest still count.  A malformed `logos` block turns
     * logos off with a note.  `logoBytes` is the size of one logo on this firmware.
     */
    inline DataOffer parseData(const char *json, size_t len, uint32_t runningBuild, uint32_t logoBytes)
    {
        DataOffer out;
        JsonDocument doc;
        if (deserializeJson(doc, json, len) != DeserializationError::Ok || !doc.is<JsonObject>())
            return out;

        JsonObjectConst assets = doc["assets"].as<JsonObjectConst>();
        for (JsonPairConst kv : assets)
        {
            const char *name = kv.key().c_str();
            const AssetSpec *spec = findAssetSpec(name);
            if (spec == nullptr)
                continue;                                   // a table this firmware has never heard of
            JsonObjectConst e = kv.value().as<JsonObjectConst>();
            Asset a;
            a.spec = spec;
            const char *file = e["file"].is<const char *>() ? e["file"].as<const char *>() : nullptr;
            const bool ok = e["ver"].is<uint32_t>() && e["fmt"].is<uint32_t>() && e["min_fw"].is<uint32_t>()
                            && e["size"].is<uint32_t>() && file != nullptr && dataFileOk(file)
                            && e["sha256"].is<const char *>()
                            && hexToBytes(e["sha256"].as<const char *>(), a.sha256, 32);
            if (!ok || e["size"].as<uint32_t>() < 8 || e["size"].as<uint32_t>() > 400000)
            {
                out.notes.push_back(std::string(name) + ": entry is malformed, skipped");
                continue;
            }
            a.ver = e["ver"].as<uint32_t>();
            a.fmt = e["fmt"].as<uint32_t>();
            a.size = e["size"].as<uint32_t>();
            a.file = file;
            if (a.fmt < spec->fmtMin || a.fmt > spec->fmtMax)
            {
                out.notes.push_back(std::string(name) + ": format " + std::to_string(a.fmt) +
                                    " needs a newer firmware");
                continue;
            }
            if (e["min_fw"].as<uint32_t>() > runningBuild)
            {
                out.notes.push_back(std::string(name) + ": needs firmware build " +
                                    std::to_string(e["min_fw"].as<uint32_t>()) + " or newer");
                continue;
            }
            out.assets.push_back(a);
        }

        JsonVariantConst l = doc["logos"];
        if (l.is<JsonObjectConst>())
        {
            LogoSet s;
            const char *path = l["path"].is<const char *>() ? l["path"].as<const char *>() : nullptr;
            const char *idx = l["index"]["file"].is<const char *>() ? l["index"]["file"].as<const char *>() : nullptr;
            bool ok = l["ver"].is<uint32_t>() && l["count"].is<uint32_t>() && l["bytes"].is<uint32_t>()
                      && path != nullptr && idx != nullptr && dataFileOk(idx)
                      && l["index"]["size"].is<uint32_t>() && l["index"]["sha256"].is<const char *>()
                      && hexToBytes(l["index"]["sha256"].as<const char *>(), s.indexSha, 32);
            if (ok)
            {
                s.ver = l["ver"].as<uint32_t>();
                s.count = l["count"].as<uint32_t>();
                s.path = path;
                s.indexFile = idx;
                s.indexSize = l["index"]["size"].as<uint32_t>();
                // The template must name exactly one {icao} and one {h12}, and what it makes must be safe.
                const std::string probe = logoRemotePath(s.path, "ABC", (const uint8_t *)"\x01\x02\x03\x04\x05\x06");
                ok = l["bytes"].as<uint32_t>() == logoBytes && s.count >= 1 && s.count <= kMaxLogos
                     && s.indexSize >= 20 && s.indexSize <= kMaxIndexBytes && !probe.empty();
            }
            if (ok)
            {
                out.hasLogos = true;
                out.logos = s;
            }
            else
                out.notes.push_back("logos: block is malformed or for a different logo size, skipped");
        }
        return out;
    }

    // ── logos ────────────────────────────────────────────────────────────────

    struct LogoRef
    {
        char    icao[9] = {};
        uint8_t hash[16] = {};     // first 128 bits of the logo's SHA-256
    };

    /** The file name for one logo from the manifest's template, or "" if the template does not
     *  have exactly one {icao} and one {h12}, or what it produces is not a safe name under data/. */
    inline std::string logoRemotePath(const std::string &tmpl, const char *icao, const uint8_t *hash)
    {
        const size_t a = tmpl.find("{icao}"), b = tmpl.find("{h12}");
        if (a == std::string::npos || b == std::string::npos
            || tmpl.find("{icao}", a + 1) != std::string::npos || tmpl.find("{h12}", b + 1) != std::string::npos)
            return "";
        const std::string h12 = lowerHex(hash, 6);
        std::string out;
        for (size_t i = 0; i < tmpl.size();)
        {
            if (i == a) { out += icao; i += 6; }
            else if (i == b) { out += h12; i += 5; }
            else out += tmpl[i++];
        }
        return dataFileOk(out) ? out : "";
    }

    /**
     * The logo index: a first line "flightwall-logos 1", then one "ICAO <32 hex>" line per
     * logo.  Strict on purpose: any other line, a repeated code, or a missing final newline
     * rejects the whole index, so a truncated download cannot pass for a short one.
     *
     * Read as a stream, so a download need not be held whole: feed() takes the bytes in any
     * pieces, calls `visit` once per entry as its line completes, and finish() says whether
     * the whole thing was a valid index.  Entries seen before finish() are PROVISIONAL: the
     * caller must discard them unless finish() is true and the index's SHA-256 has matched
     * the signed manifest.  Memory is one line buffer plus 8 bytes per code (to catch a
     * repeated code), however long the index is.
     */
    class LogoIndexReader
    {
    public:
        typedef void (*Visit)(void *ctx, const LogoRef &ref);

        LogoIndexReader(Visit visit, void *ctx, size_t expected = 0) : _visit(visit), _ctx(ctx)
        {
            _seen.reserve(expected < kMaxLogos ? expected : kMaxLogos);
        }

        /** False once the index is known to be bad; it stays false. */
        bool feed(const char *data, size_t len)
        {
            for (size_t i = 0; i < len && !_bad; ++i)
            {
                const char c = data[i];
                if (c != '\n')
                {
                    if (_n >= sizeof _line)
                        _bad = true;           // longer than any valid line
                    else
                        _line[_n++] = c;
                    continue;
                }
                if (!_headerSeen)
                    _bad = !isHead(_line, _n);
                else
                    _bad = !entry(_line, _n);
                _headerSeen = true;
                _n = 0;
            }
            return !_bad;
        }

        /** True if every byte so far was well formed, the last line was ended, and there was
         *  at least one entry. */
        bool finish() const { return !_bad && _headerSeen && _n == 0 && _count > 0; }

        size_t count() const { return _count; }

    private:
        static bool isHead(const char *line, size_t n)
        {
            static const char head[] = "flightwall-logos 1";
            return n == sizeof head - 1 && memcmp(line, head, n) == 0;
        }

        static uint64_t fnv(const char *s, size_t n)
        {
            uint64_t h = 1469598103934665603ULL;
            for (size_t i = 0; i < n; ++i)
                h = (h ^ (uint8_t)s[i]) * 1099511628211ULL;
            return h;
        }

        bool entry(const char *line, size_t n)
        {
            const char *sp = (const char *)memchr(line, ' ', n);
            if (sp == nullptr)
                return false;
            const size_t codeLen = (size_t)(sp - line);
            if (codeLen < 2 || codeLen > 8 || n - codeLen - 1 != 32)
                return false;
            LogoRef r;
            for (size_t i = 0; i < codeLen; ++i)
            {
                const char c = line[i];
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
                    return false;
                r.icao[i] = c;
            }
            char hex[33];
            memcpy(hex, sp + 1, 32);
            hex[32] = '\0';
            if (!hexToBytes(hex, r.hash, 16))
                return false;
            const uint64_t h = fnv(r.icao, codeLen);
            for (const uint64_t o : _seen)
                if (o == h)
                    return false;              // a repeated code
            _seen.push_back(h);
            if (++_count > kMaxLogos)
                return false;
            if (_visit)
                _visit(_ctx, r);
            return true;
        }

        Visit                 _visit;
        void                 *_ctx;
        char                  _line[48];     // longest valid line: 8 + 1 + 32
        size_t                _n = 0;
        size_t                _count = 0;
        bool                  _headerSeen = false;
        bool                  _bad = false;
        std::vector<uint64_t> _seen;
    };

    /** The whole index in memory: the same checks, with the entries collected into `out`. */
    inline bool parseLogoIndex(const char *text, size_t len, std::vector<LogoRef> &out)
    {
        out.clear();
        LogoIndexReader rd([](void *c, const LogoRef &r) { ((std::vector<LogoRef> *)c)->push_back(r); }, &out);
        return rd.feed(text, len) && rd.finish();
    }

    // ── where the bytes go ───────────────────────────────────────────────────

    enum class Fit : uint8_t
    {
        Temp,         // room for the old and the new copy together: write a temp file, then rename
        VerifyFirst,  // room for one copy only: hash a download first, then delete and rewrite
        TooBig,       // would not fit even alone: touch nothing
    };

    constexpr uint32_t kBlockBytes = 4096;     // LittleFS block: every file takes whole blocks
    constexpr uint32_t kSpareBytes = 8192;     // directory and metadata growth, and a margin

    inline uint32_t blocksFor(uint32_t bytes)
    {
        return ((bytes + kBlockBytes - 1) / kBlockBytes) * kBlockBytes;
    }

    /**
     * How to replace a file of `oldBytes` (0 = absent) with one of `newBytes`, given the
     * filesystem's `freeBytes`.  Whole blocks are counted, because that is what a file costs.
     */
    inline Fit planReplace(uint32_t newBytes, uint32_t oldBytes, uint32_t freeBytes)
    {
        const uint32_t need = blocksFor(newBytes);
        if (freeBytes >= need + kSpareBytes)
            return Fit::Temp;
        // Once the old copy is deleted its blocks come back.
        if ((uint64_t)freeBytes + blocksFor(oldBytes) >= (uint64_t)need + kSpareBytes)
            return Fit::VerifyFirst;
        return Fit::TooBig;
    }

    /** A table's first bytes against what the manifest said: magic and header version. */
    inline bool tableHeaderOk(const AssetSpec &spec, const uint8_t *b, size_t n, uint32_t fmt)
    {
        return n >= 5 && memcmp(b, spec.magic, 4) == 0 && b[4] == fmt;
    }
}
