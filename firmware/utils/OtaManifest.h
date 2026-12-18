#pragma once
/*
Purpose: What to do with a release manifest that has ALREADY passed its signature
check.  Pure logic: no Arduino, no mbedtls, no String, so `pio test -e native` covers
every rule.  The signature check itself (mbedtls) lives in core/OtaUpdater.cpp and runs
first: nothing here ever sees bytes that have not been verified.

The manifest format is written by tools/ota_publish.py (format 1); the server-side twin
of these checks is server/src/Verifier.php.  See docs/OTA-PLAN.md sections 3 and 4.

Order of checks, which matters:  well-formed -> format -> seq (anti-replay) -> this
board's entry -> the entry's own fields -> is it newer -> was it already tried and rolled
back -> can we step straight to it.  A manifest that fails an early check never reaches a
later one, so the verdict names the FIRST thing wrong.
*/

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <ArduinoJson.h>

namespace Ota
{
    enum class Verdict : uint8_t
    {
        Update,           // a newer image for this board is on offer and may be installed
        UpToDate,         // same build as the one running
        NotNewer,         // the manifest's build is OLDER than the running one: never downgrade
        BadJson,          // not parseable, or not an object
        BadFormat,        // a manifest format this firmware does not understand
        Replay,           // seq below the highest this device has accepted: an old release re-served
        NoTarget,         // the release has no image for this board
        BadEntry,         // the board's entry is malformed or names an unsafe file
        TooLarge,         // the image cannot fit an app slot
        TriedAndFailed,   // this exact build was installed before and rolled back
        NeedsStepping,    // min_prev_build is above the running build: a stepping stone is required
    };

    inline const char *verdictText(Verdict v)
    {
        switch (v)
        {
        case Verdict::Update:         return "update available";
        case Verdict::UpToDate:       return "up to date";
        case Verdict::NotNewer:       return "manifest is older than the running build";
        case Verdict::BadJson:        return "manifest is not valid JSON";
        case Verdict::BadFormat:      return "unsupported manifest format";
        case Verdict::Replay:         return "manifest sequence is older than one already accepted";
        case Verdict::NoTarget:       return "release has no image for this board";
        case Verdict::BadEntry:       return "firmware entry is malformed";
        case Verdict::TooLarge:       return "image does not fit an app slot";
        case Verdict::TriedAndFailed: return "this build was installed before and rolled back";
        case Verdict::NeedsStepping:  return "needs an intermediate release first";
        }
        return "?";
    }

    constexpr unsigned kManifestFormat = 1;

    /** What the device knows when it reads a manifest. */
    struct Context
    {
        const char *target;        // FW_TARGET, e.g. "esp32dev"
        uint32_t    runningBuild;
        uint32_t    storedSeq;     // highest manifest seq ever accepted (0 = none)
        uint32_t    slotBytes;     // size of one app slot
        uint32_t    badBuild;      // a build that was installed and rolled back (0 = none)
    };

    struct Firmware
    {
        uint32_t    build = 0;
        std::string version;
        uint32_t    minPrevBuild = 0;
        std::string file;          // relative to the manifest's folder, always under fw/
        uint32_t    size = 0;
        uint8_t     sha256[32] = {};
    };

    struct Result
    {
        Verdict     verdict = Verdict::BadJson;
        uint32_t    seq = 0;       // valid when the manifest got past the seq check
        std::string issued;
        Firmware    fw;            // valid when the verdict is Update, UpToDate, NotNewer,
                                   // TriedAndFailed or NeedsStepping
    };

    /** A plain relative path: letters, digits, _ . - and /, starting with a letter or digit,
     *  no "..", no "//", no trailing slash.  Same rule as the signing tool and the server. */
    inline bool safeRelativeName(const char *s)
    {
        if (s == nullptr || s[0] == '\0')
            return false;
        const size_t n = strlen(s);
        if (n > 120)
            return false;
        const auto alnum = [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        };
        if (!alnum(s[0]))
            return false;
        for (size_t i = 0; i < n; ++i)
        {
            const char c = s[i];
            if (!(alnum(c) || c == '_' || c == '.' || c == '-' || c == '/'))
                return false;
            if (c == '.' && i + 1 < n && s[i + 1] == '.')
                return false;
            if (c == '/' && i + 1 < n && s[i + 1] == '/')
                return false;
        }
        return s[n - 1] != '/';
    }

    /** n bytes from 2n hex digits (either case); false on any other character or length. */
    inline bool hexToBytes(const char *hex, uint8_t *out, size_t n)
    {
        if (hex == nullptr || strlen(hex) != 2 * n)
            return false;
        const auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (size_t i = 0; i < n; ++i)
        {
            const int hi = nib(hex[2 * i]), lo = nib(hex[2 * i + 1]);
            if (hi < 0 || lo < 0)
                return false;
            out[i] = (uint8_t)(hi << 4 | lo);
        }
        return true;
    }

    /** Standard base64 (with '=' padding), ignoring whitespace.  Returns the byte count, or 0
     *  when the input is malformed or does not fit `cap`. */
    inline size_t base64Decode(const char *in, size_t len, uint8_t *out, size_t cap)
    {
        const auto val = [](char c) -> int {
            if (c >= 'A' && c <= 'Z') return c - 'A';
            if (c >= 'a' && c <= 'z') return c - 'a' + 26;
            if (c >= '0' && c <= '9') return c - '0' + 52;
            if (c == '+') return 62;
            if (c == '/') return 63;
            return -1;
        };
        size_t n = 0;
        uint32_t acc = 0;
        int bits = 0, pad = 0;
        for (size_t i = 0; i < len; ++i)
        {
            const char c = in[i];
            if (c == ' ' || c == '\n' || c == '\r' || c == '\t')
                continue;
            if (c == '=')
            {
                ++pad;
                continue;
            }
            const int v = val(c);
            if (v < 0 || pad > 0)       // junk, or data after padding
                return 0;
            acc = (acc << 6) | (uint32_t)v;
            bits += 6;
            if (bits >= 8)
            {
                bits -= 8;
                if (n >= cap)
                    return 0;
                out[n++] = (uint8_t)(acc >> bits);
                acc &= (1u << bits) - 1;
            }
        }
        if (pad > 2 || bits >= 6)       // a stray sextet that cannot form a byte
            return 0;
        return n;
    }

    /** First bytes of an ESP32 application image: magic 0xE9 and chip id 0 (ESP32; the S2, S3,
     *  C3 and others use other ids).  Stops a perfectly signed image for the wrong chip. */
    inline bool imageHeaderOk(const uint8_t *b, size_t n)
    {
        if (n < 16 || b[0] != 0xE9)
            return false;
        const uint16_t chip = (uint16_t)(b[12] | (b[13] << 8));
        return chip == 0;
    }

    /** "https://host/dir/manifest.json" -> "https://host/dir/".  Empty if there is no path. */
    inline std::string manifestBaseUrl(const std::string &manifestUrl)
    {
        const size_t scheme = manifestUrl.find("://");
        const size_t slash = manifestUrl.rfind('/');
        if (scheme == std::string::npos || slash == std::string::npos || slash < scheme + 3)
            return "";
        return manifestUrl.substr(0, slash + 1);
    }

    /** https only: the update files go over TLS (the signature is the trust, not the transport,
     *  but plain HTTP is not offered because the shared HTTPS client is the only one wired up). */
    inline bool isHttpsUrl(const std::string &url)
    {
        return url.size() > 8 && url.compare(0, 8, "https://") == 0 && url.size() <= 200;
    }

    /**
     * Decide what to do with a manifest whose signature has verified.
     * `json`/`len` are the exact signed bytes.
     */
    inline Result evaluate(const char *json, size_t len, const Context &ctx)
    {
        Result r;
        JsonDocument doc;
        if (deserializeJson(doc, json, len) != DeserializationError::Ok || !doc.is<JsonObject>())
        {
            r.verdict = Verdict::BadJson;
            return r;
        }
        if (!doc["format"].is<unsigned>() || doc["format"].as<unsigned>() != kManifestFormat)
        {
            r.verdict = Verdict::BadFormat;
            return r;
        }
        if (!doc["seq"].is<uint32_t>() || doc["seq"].as<uint32_t>() < 1)
        {
            r.verdict = Verdict::BadFormat;
            return r;
        }
        r.seq = doc["seq"].as<uint32_t>();
        if (r.seq < ctx.storedSeq)
        {
            r.verdict = Verdict::Replay;
            return r;
        }
        r.issued = doc["issued"].is<const char *>() ? doc["issued"].as<const char *>() : "";

        JsonVariantConst e = doc["firmware"][ctx.target];
        if (!e.is<JsonObjectConst>())
        {
            r.verdict = Verdict::NoTarget;
            return r;
        }
        const char *file = e["file"].is<const char *>() ? e["file"].as<const char *>() : nullptr;
        const bool ok = e["build"].is<uint32_t>() && e["size"].is<uint32_t>() && e["min_prev_build"].is<uint32_t>()
                        && file != nullptr && safeRelativeName(file) && strncmp(file, "fw/", 3) == 0
                        && e["sha256"].is<const char *>()
                        && hexToBytes(e["sha256"].as<const char *>(), r.fw.sha256, 32);
        if (!ok)
        {
            r.verdict = Verdict::BadEntry;
            return r;
        }
        r.fw.build = e["build"].as<uint32_t>();
        r.fw.size = e["size"].as<uint32_t>();
        r.fw.minPrevBuild = e["min_prev_build"].as<uint32_t>();
        r.fw.file = file;
        r.fw.version = e["version"].is<const char *>() ? e["version"].as<const char *>() : "";
        if (r.fw.size == 0 || r.fw.size > ctx.slotBytes)
        {
            r.verdict = Verdict::TooLarge;
            return r;
        }
        if (r.fw.build == ctx.runningBuild)
        {
            r.verdict = Verdict::UpToDate;
            return r;
        }
        if (r.fw.build < ctx.runningBuild)
        {
            r.verdict = Verdict::NotNewer;
            return r;
        }
        if (ctx.badBuild != 0 && r.fw.build == ctx.badBuild)
        {
            r.verdict = Verdict::TriedAndFailed;
            return r;
        }
        if (r.fw.minPrevBuild > ctx.runningBuild)
        {
            r.verdict = Verdict::NeedsStepping;
            return r;
        }
        r.verdict = Verdict::Update;
        return r;
    }
}
