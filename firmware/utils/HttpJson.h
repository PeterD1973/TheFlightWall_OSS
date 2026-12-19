#pragma once
/*
Purpose: One shared HTTPS+JSON client for the online lookups (adsb.lol, adsbdb and
hexdb.io).

Derived from core/HttpJson.{h,cpp} in TheFlightWall_OSS by Charles Schwartz
(chaim354) — https://github.com/chaim354/TheFlightWall_OSS — licensed under the
Apache License 2.0 (see LICENSE and NOTICE at the repository root).
Modified for this project: lives in utils/; reports 404 separately from failure;
retries once on a stale keep-alive socket; falls back to a buffered read when the
body is chunked (hexdb.io's /aircraft endpoint sometimes is, and getStream() would
hand the chunk framing to the JSON parser); takes an optional CircuitBreaker;
logs through Log rather than Serial; takes its timeouts from TimingConfiguration;
accepts extra request headers; and can hand the body to a callback as it arrives
(getStreamed) instead of parsing it as one JSON document.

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
#include <functional>
#include "config/TimingConfiguration.h"
#include "utils/CircuitBreaker.h"

enum class HttpJsonResult : uint8_t
{
    Ok,         // HTTP 200 and the body parsed
    NotFound,   // HTTP 404 — the source answered: it has no such entry
    NotModified, // HTTP 304 — only ever seen when the request was conditional (it carried
                // If-None-Match / If-Modified-Since); nothing was delivered
    Failed,     // anything else: transport error, other HTTP status, bad body,
                // or the breaker is open.  Transient — worth retrying later.
};

// One extra request header.  Both strings must outlive the request.
struct HttpHeader
{
    const char *name;
    const char *value;
};

// Receives the response body in pieces, in order, as it arrives.  The chunk is only valid
// for the duration of the call.
typedef void (*HttpBodySink)(void *ctx, const uint8_t *data, size_t len);

// The cache validators of a reply, for the next conditional request.  Empty = none sent.
struct HttpValidators
{
    char etag[72]         = "";
    char lastModified[40] = "";
    bool any() const { return etag[0] || lastModified[0]; }
};

// Per-request settings.  The defaults suit the small enrichment lookups.
struct HttpJsonOptions
{
    // Time allowed for the request and reading the reply.
    uint32_t    timeoutMs        = TimingConfiguration::ENRICHMENT_TIMEOUT_MS;

    // Time allowed for the TCP connect alone; -1 keeps HTTPClient's default (5 s).
    int32_t     connectTimeoutMs = -1;

    // Replaces HTTPClient's default "ESP32HTTPClient" — some community APIs
    // (adsb.lol) ask for an identifiable one with contact details.
    const char *userAgent        = nullptr;

    // Sent as the x-api-key header when non-null and non-empty (adsb.lol: a key raises
    // the daily request limit; without one the request goes out anonymously).  The
    // caller passes a key cleaned by sanitizeApiKey().  Never logged.
    const char *apiKey           = nullptr;

    // Further request headers, sent after Accept.  Not User-Agent: HTTPClient writes that
    // one itself and silently drops it here, so use `userAgent`.
    const HttpHeader *extraHeaders     = nullptr;
    uint8_t           extraHeaderCount = 0;

    // Time allowed for the TLS handshake, in seconds; 0 keeps the default
    // (TimingConfiguration::TLS_HANDSHAKE_TIMEOUT_SECONDS).  A server that accepts the
    // TCP connection and then never answers the hello costs this whole timeout, so a
    // feed that retries wants it short.
    uint8_t     handshakeTimeoutS = 0;

    // Extra attempts after a failed CONNECT, each preceded by a fresh DNS lookup.
    // The core resolves a name to a single address and caches it for the record's TTL,
    // so when a host round-robins across several servers and one is dead, retrying with
    // the cached address would hit the same dead server every time.  0 = no retry.
    uint8_t     connectRetries   = 0;

    // When non-null, receives the ETag and Last-Modified of a 200 or 304 reply (cleared
    // first; left empty when the server sent none).  Values too long for the buffers are
    // dropped, not cut, so a validator is never sent back wrong.
    HttpValidators *validatorsOut = nullptr;

    // When non-null the request is a POST of these bytes (Content-Type: application/json), not a
    // GET.  Must outlive the call.  Used for the wall's status report (core/OtaReporter).
    const uint8_t *postBody = nullptr;
    size_t         postLen  = 0;
};

class HttpJson
{
public:
    // On Ok, `doc` holds the body (only the fields kept by `filter`, when given).
    // `breaker`, when given, is consulted before the request and updated after it:
    // Ok and NotFound count as success, Failed as a failure — once per call, however
    // many attempts it took.
    HttpJsonResult getJson(const String          &url,
                           JsonDocument          &doc,
                           const JsonDocument    *filter  = nullptr,
                           CircuitBreaker        *breaker = nullptr,
                           const HttpJsonOptions &opts    = HttpJsonOptions());

    // As getJson(), but the body is handed to `sink` in order as it arrives rather than
    // parsed, for replies too large to hold whole or not shaped as one document.  The
    // framing (Content-Length or chunked) is decoded first, so the sink sees body bytes
    // only.  Ok means the whole body was delivered; a reply cut short is Failed, and the
    // sink may already have seen part of it.  There is no 404-versus-failure nuance
    // beyond getJson's: a 404 is NotFound with nothing delivered.
    HttpJsonResult getStreamed(const String          &url,
                               HttpBodySink           sink,
                               void                  *sinkCtx,
                               CircuitBreaker        *breaker = nullptr,
                               const HttpJsonOptions &opts    = HttpJsonOptions());

    // Status of the last request: the HTTP code, a negative HTTPClient error for a
    // transport failure, or -1 when the request was skipped.
    int lastStatus() const { return _lastStatus; }

    // True when the last request failed because the host name would not resolve (or a
    // recent failure made the lookup be skipped), so that it, or its retry, was never
    // sent.  A request that never got going on its first try does not touch the
    // breaker: a dead resolver says nothing about the host.  See utils/DnsHealth.h.
    bool lastFailureWasDns() const { return _lastDnsFailed; }

    // True when the last connect failed because there was no memory for a TLS session
    // (-32512).  Retrying at once is pointless, and so is trying another HTTPS source;
    // see utils/TlsHealth.h.
    bool lastFailureWasTlsAlloc() const { return _lastTlsAllocFailed; }

    // Drop the connection and free its TLS buffers.
    void close() { _secure.stop(); }

private:
    WiFiClientSecure _secure;
    bool             _secureInit = false;
    int              _lastStatus = -1;
    bool             _lastDnsFailed = false;
    bool             _lastTlsAllocFailed = false;
    bool             _lastNetworkDown    = false;
    String           _lastHost;       // host of the previous request, for stale-socket detection

    static bool     resolveHost(const String &host);
    static String   bareHost(const String &host);      // without any ":port"
    static uint16_t portOf(const String &url);

    // Reads the body of a 200 reply.  False when it could not be read or understood.
    using BodyReader = std::function<bool(HTTPClient &)>;

    HttpJsonResult request(const String &url, CircuitBreaker *breaker,
                           const HttpJsonOptions &opts, const BodyReader &readBody);
    HttpJsonResult attempt(const String &url, const HttpJsonOptions &opts,
                           const BodyReader &readBody);
    static String  hostOf(const String &url);
};
