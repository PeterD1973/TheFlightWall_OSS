#pragma once
/*
Purpose: The wall's status report to the update server (phase 5 of docs/OTA-PLAN.md): what the
body looks like, which events exist, and the queue that holds them until they can be sent.
Pure logic (no Arduino, no mbedtls, no String), so `pio test -e native` covers it; the sending
and the HMAC live in core/OtaReporter.cpp.

The wire format is fixed by the server, server/src/Report.php, which this file mirrors:
  POST <manifest folder>/report.php   body: JSON, at most 4096 bytes
  X-Sig: lowercase hex HMAC-SHA256(body, report key)
  { "id": "<16-32 lowercase hex>", "event": "poll|boot|update_started|installed|asset_installed|failed|rolled_back",
    "detail": "short text",
    "fw": {build, version, dirty, target}, "image": {partition, state},
    "boot": {reset_reason, uptime_s}, "heap": {free, min_free, loop_stack_left},
    "wifi": {rssi}, "fs": {free}, "assets": {"aircraft.bin": 3, ...}, "logos": 2,
    "ota": {seq, result, error} }

What is NOT in it, on purpose: WiFi name or password, IP address, location, API keys, the
manifest address.  The server treats the channel as advisory (a leaked key lets someone post
junk, never change what a wall runs), and the wall treats it as best effort: it never delays or
fails an update.
*/

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <ArduinoJson.h>

namespace OtaReport
{
    constexpr size_t kMaxBody = 4096;          // the server refuses more

    inline bool validEvent(const char *e)
    {
        static const char *const k[] = {"poll", "boot", "update_started", "installed", "asset_installed", "failed", "rolled_back"};
        if (!e)
            return false;
        for (const char *n : k)
            if (strcmp(e, n) == 0)
                return true;
        return false;
    }

    /** Events that must reach the server even if the wall reboots first (kept in NVS by the caller). */
    inline bool isLifecycle(const char *e)
    {
        return e && (strcmp(e, "installed") == 0 || strcmp(e, "rolled_back") == 0);
    }

    /** The shared report key as typed on the config page: 8 to 64 printable characters, no spaces
     *  (setup.php makes 48 hex characters). */
    inline bool validKey(const char *k)
    {
        if (!k)
            return false;
        const size_t n = strlen(k);
        if (n < 8 || n > 64)
            return false;
        for (size_t i = 0; i < n; ++i)
            if ((unsigned char)k[i] <= 0x20 || (unsigned char)k[i] >= 0x7F)
                return false;
        return true;
    }

    /** 32 lowercase hex characters from 128 random bits.  `out` needs 33 bytes. */
    inline void deviceIdFromRandom(const uint32_t r[4], char *out)
    {
        static const char *h = "0123456789abcdef";
        for (int w = 0; w < 4; ++w)
            for (int i = 0; i < 8; ++i)
                out[w * 8 + i] = h[(r[w] >> (28 - 4 * i)) & 15];
        out[32] = '\0';
    }

    inline bool validDeviceId(const char *id)
    {
        if (!id)
            return false;
        const size_t n = strlen(id);
        if (n < 16 || n > 32)
            return false;
        for (size_t i = 0; i < n; ++i)
            if (!((id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f')))
                return false;
        return true;
    }

    /** `hmac` (32 bytes) as lowercase hex into `out` (65 bytes). */
    inline void hexOf(const uint8_t *b, size_t n, char *out)
    {
        static const char *h = "0123456789abcdef";
        for (size_t i = 0; i < n; ++i)
        {
            out[2 * i] = h[b[i] >> 4];
            out[2 * i + 1] = h[b[i] & 15];
        }
        out[2 * n] = '\0';
    }

    /** Printable ASCII only, cut to cap-1 bytes: what the server would make of it anyway. */
    inline void cleanText(char *dst, size_t cap, const char *src)
    {
        size_t o = 0;
        for (size_t i = 0; src && src[i] && o + 1 < cap; ++i)
        {
            const unsigned char c = (unsigned char)src[i];
            dst[o++] = (c < 0x20 || c >= 0x7F) ? ' ' : (char)c;
        }
        while (o > 0 && dst[o - 1] == ' ')
            --o;
        dst[o] = '\0';
    }

    // ── the body ─────────────────────────────────────────────────────────────
    struct Asset
    {
        const char *name;
        uint32_t    ver;     // 0 = behind (or unknown)
    };

    struct Input
    {
        const char *id = "";
        const char *event = "poll";
        const char *detail = "";
        uint32_t    build = 0;
        const char *version = "";
        bool        dirty = false;
        const char *target = "";
        const char *partition = "";
        const char *imageState = "";
        const char *resetReason = "";
        uint32_t    uptimeS = 0;
        uint32_t    heapFree = 0;
        uint32_t    heapMin = 0;
        uint32_t    stackLeft = 0;          // 0 = unknown
        bool        haveRssi = false;
        int         rssi = 0;
        bool        haveFs = false;
        uint32_t    fsFree = 0;
        const Asset *assets = nullptr;
        size_t       assetCount = 0;
        bool        haveLogos = false;
        uint32_t    logosVer = 0;
        uint32_t    otaSeq = 0;
        const char *otaResult = "";
        const char *otaError = "";
    };

    /** Writes the JSON body.  Returns its length, or 0 if the id/event are invalid or it does not
     *  fit `cap` (the assets are dropped first when space is short, since they are the only part
     *  that can grow). */
    inline size_t build(const Input &in, char *out, size_t cap)
    {
        if (!validDeviceId(in.id) || !validEvent(in.event) || cap < 2)
            return 0;
        for (int withAssets = 1; withAssets >= 0; --withAssets)
        {
            JsonDocument d;
            d["id"] = in.id;
            d["event"] = in.event;
            if (in.detail && in.detail[0])
                d["detail"] = in.detail;
            JsonObject fw = d["fw"].to<JsonObject>();
            fw["build"] = in.build;
            fw["version"] = in.version;
            fw["dirty"] = in.dirty;
            fw["target"] = in.target;
            JsonObject im = d["image"].to<JsonObject>();
            im["partition"] = in.partition;
            im["state"] = in.imageState;
            JsonObject bt = d["boot"].to<JsonObject>();
            bt["reset_reason"] = in.resetReason;
            bt["uptime_s"] = in.uptimeS;
            JsonObject hp = d["heap"].to<JsonObject>();
            hp["free"] = in.heapFree;
            hp["min_free"] = in.heapMin;
            if (in.stackLeft)
                hp["loop_stack_left"] = in.stackLeft;
            if (in.haveRssi)
                d["wifi"]["rssi"] = in.rssi;
            if (in.haveFs)
                d["fs"]["free"] = in.fsFree;
            if (withAssets && in.assets && in.assetCount)
            {
                JsonObject as = d["assets"].to<JsonObject>();
                for (size_t i = 0; i < in.assetCount; ++i)
                    as[in.assets[i].name] = in.assets[i].ver;
            }
            if (in.haveLogos)
                d["logos"] = in.logosVer;
            JsonObject ota = d["ota"].to<JsonObject>();
            ota["seq"] = in.otaSeq;
            if (in.otaResult && in.otaResult[0])
                ota["result"] = in.otaResult;
            if (in.otaError && in.otaError[0])
                ota["error"] = in.otaError;

            const size_t need = measureJson(d);
            if (need >= cap || need > kMaxBody)
                continue;
            return serializeJson(d, out, cap);
        }
        return 0;
    }

    // ── the queue ────────────────────────────────────────────────────────────
    struct Entry
    {
        char name[16] = "";
        char detail[104] = "";
    };

    /** Events waiting to be sent, oldest first.  A routine poll is only ever queued once (a newer
     *  one replaces it), and when the queue is full the oldest poll, else the oldest event, goes.
     *  Sending is paced: at least kGapMs between two, and a failed send waits 1, 2, 4, 8, then 15
     *  minutes.  Times are millis(); wrap-around is handled. */
    class Outbox
    {
    public:
        static constexpr size_t   kCap = 6;
        static constexpr uint32_t kGapMs = 6000;            // the server refuses polls closer than 5 s
        static constexpr uint32_t kRetryFirstMs = 60000;
        static constexpr uint32_t kRetryMaxMs = 15UL * 60000;
        static constexpr uint8_t  kMaxTries = 6;            // then a routine event is dropped

        bool push(const char *event, const char *detail)
        {
            if (!validEvent(event))
                return false;
            const bool isPoll = strcmp(event, "poll") == 0;
            if (isPoll)
                for (size_t i = 0; i < _n; ++i)
                    if (strcmp(_e[i].name, "poll") == 0)
                    {
                        cleanText(_e[i].detail, sizeof _e[i].detail, detail);
                        return true;
                    }
            if (_n == kCap)
            {
                size_t victim = 0;
                for (size_t i = 0; i < _n; ++i)
                    if (strcmp(_e[i].name, "poll") == 0)
                    {
                        victim = i;
                        break;
                    }
                erase(victim);
            }
            Entry &e = _e[_n++];
            snprintf(e.name, sizeof e.name, "%s", event);
            cleanText(e.detail, sizeof e.detail, detail);
            if (_n == 1)
                _tries = 0;
            return true;
        }

        size_t       size() const { return _n; }
        bool         empty() const { return _n == 0; }
        const Entry *front() const { return _n ? &_e[0] : nullptr; }

        bool due(uint32_t now) const { return _n && (int32_t)(now - _notBefore) >= 0; }

        /** The front event went through. */
        void sent(uint32_t now)
        {
            if (_n)
                erase(0);
            _tries = 0;
            _notBefore = now + kGapMs;
        }

        /** It did not.  `permanent`: the server answered and will never take this one (drop it). */
        void failed(uint32_t now, bool permanent)
        {
            if (!_n)
                return;
            if (permanent)
            {
                erase(0);
                _tries = 0;
                _notBefore = now + kGapMs;
                return;
            }
            if (_tries < 255)
                ++_tries;
            uint32_t wait = kRetryFirstMs;
            for (uint8_t i = 1; i < _tries && wait < kRetryMaxMs; ++i)
                wait *= 2;
            if (wait > kRetryMaxMs)
                wait = kRetryMaxMs;
            _notBefore = now + wait;
            if (_tries >= kMaxTries && !isLifecycle(_e[0].name))
            {
                erase(0);
                _tries = 0;
            }
        }

        /** Forget the routine polls (before an install: they would only be refused as too frequent). */
        void dropPolls()
        {
            for (size_t i = 0; i < _n;)
            {
                if (strcmp(_e[i].name, "poll") == 0)
                    erase(i);
                else
                    ++i;
            }
        }

        /** Could not try (no WiFi, no memory): look again shortly, no penalty. */
        void deferred(uint32_t now, uint32_t ms) { _notBefore = now + ms; }

        uint8_t tries() const { return _tries; }

    private:
        void erase(size_t i)
        {
            for (size_t j = i + 1; j < _n; ++j)
                _e[j - 1] = _e[j];
            --_n;
        }
        Entry    _e[kCap];
        size_t   _n = 0;
        uint8_t  _tries = 0;
        uint32_t _notBefore = 0;
    };
}
