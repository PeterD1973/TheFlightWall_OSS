#pragma once
/*
Purpose: One shared HTTPS+JSON client for the enrichment lookups (adsbdb, hexdb.io
and the FlightWall CDN).

Derived from core/HttpJson.{h,cpp} in TheFlightWall_OSS by Charles Schwartz
(chaim354) — https://github.com/chaim354/TheFlightWall_OSS — licensed under the
Apache License 2.0 (see LICENSE and NOTICE at the repository root).
Modified for this project: lives in utils/; reports 404 separately from failure;
retries once on a stale keep-alive socket; falls back to a buffered read when the
body is chunked (hexdb.io's /aircraft endpoint sometimes is, and getStream() would
hand the chunk framing to the JSON parser); takes an optional CircuitBreaker;
logs through Log rather than Serial; takes its timeouts from TimingConfiguration.

Why one client: every HTTPS connection needs ~40 KB of mbedTLS buffers, allocated
at connect and freed at stop().  On a fragmented heap a second concurrent session
is what fails with MBEDTLS_ERR_SSL_ALLOC_FAILED (-32512).  Sharing one client
caps the enrichment path at a single live session.  Consecutive calls to the same
host reuse the connection (keep-alive); a call to a different host makes HTTPClient
drop it and handshake again, so callers batch their lookups by host.  Call close()
when a pass is finished so the buffers are not held while idle.
*/

#include <Arduino.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include "config/TimingConfiguration.h"
#include "utils/CircuitBreaker.h"

enum class HttpJsonResult : uint8_t
{
    Ok,         // HTTP 200 and the body parsed
    NotFound,   // HTTP 404 — the source answered: it has no such entry
    Failed,     // anything else: transport error, other HTTP status, bad body,
                // or the breaker is open.  Transient — worth retrying later.
};

class HttpJson
{
public:
    // On Ok, `doc` holds the body (only the fields kept by `filter`, when given).
    // `breaker`, when given, is consulted before the request and updated after it:
    // Ok and NotFound count as success, Failed as a failure.
    HttpJsonResult getJson(const String        &url,
                           JsonDocument        &doc,
                           const JsonDocument  *filter    = nullptr,
                           CircuitBreaker      *breaker   = nullptr,
                           uint32_t             timeoutMs = TimingConfiguration::ENRICHMENT_TIMEOUT_MS);

    // Status of the last request: the HTTP code, a negative HTTPClient error for a
    // transport failure, or -1 when the request was skipped.
    int lastStatus() const { return _lastStatus; }

    // Drop the connection and free its TLS buffers.
    void close() { _secure.stop(); }

private:
    WiFiClientSecure _secure;
    bool             _secureInit = false;
    int              _lastStatus = -1;
    String           _lastHost;       // host of the previous request, for stale-socket detection

    HttpJsonResult attempt(const String &url, JsonDocument &doc,
                           const JsonDocument *filter, uint32_t timeoutMs);
    static String  hostOf(const String &url);
};
