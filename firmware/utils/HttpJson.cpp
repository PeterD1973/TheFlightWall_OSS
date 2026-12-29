/*
Derived from core/HttpJson.cpp in TheFlightWall_OSS by Charles Schwartz (chaim354),
https://github.com/chaim354/TheFlightWall_OSS, Apache License 2.0.  Modified — see
the notes in HttpJson.h.
*/
#include "utils/HttpJson.h"
#include "utils/TelnetLogger.h"
#include "utils/DnsHealth.h"
#include "utils/TlsHealth.h"
#include "lwip/dns.h"

String HttpJson::hostOf(const String &url)
{
    int start = url.indexOf("://");
    start = (start < 0) ? 0 : start + 3;
    int end = url.indexOf('/', start);
    return (end < 0) ? url.substring(start) : url.substring(start, end);
}

String HttpJson::bareHost(const String &host)
{
    const int colon = host.indexOf(':');     // hostOf() keeps a ":port" suffix
    return colon < 0 ? host : host.substring(0, colon);
}

uint16_t HttpJson::portOf(const String &url)
{
    const String host  = hostOf(url);
    const int    colon = host.indexOf(':');
    if (colon >= 0)
        return (uint16_t)host.substring(colon + 1).toInt();
    return url.startsWith("https") ? 443 : 80;
}

bool HttpJson::resolveHost(const String &host)
{
    return DnsHealth::resolve(bareHost(host).c_str());
}

namespace
{
    // A Stream that only accepts writes, passing them to a sink: HTTPClient::writeToStream()
    // de-frames a chunked reply and honours Content-Length, and writes the body here.
    class SinkStream : public Stream
    {
    public:
        SinkStream(HttpBodySink sink, void *ctx) : _sink(sink), _ctx(ctx) {}
        size_t write(uint8_t b) override { return write(&b, 1); }
        size_t write(const uint8_t *data, size_t len) override
        {
            _sink(_ctx, data, len);
            return len;
        }
        int available() override { return 0; }
        int read() override      { return -1; }
        int peek() override      { return -1; }
    private:
        HttpBodySink _sink;
        void        *_ctx;
    };
}

HttpJsonResult HttpJson::getJson(const String          &url,
                                 JsonDocument          &doc,
                                 const JsonDocument    *filter,
                                 CircuitBreaker        *breaker,
                                 const HttpJsonOptions &opts)
{
    return request(url, breaker, opts, [&](HTTPClient &http) -> bool
    {
        // Stream the body straight into the parser when its length is known: no
        // whole-body String, and with a filter only the wanted fields are kept.  A
        // chunked body reports a size of -1, and its framing would reach the parser
        // through getStream(), so that case is read through getString(), which
        // decodes it.
        DeserializationError err;
        if (http.getSize() > 0)
        {
            err = filter
                ? deserializeJson(doc, http.getStream(), DeserializationOption::Filter(*filter))
                : deserializeJson(doc, http.getStream());
        }
        else
        {
            const String body = http.getString();
            err = filter
                ? deserializeJson(doc, body, DeserializationOption::Filter(*filter))
                : deserializeJson(doc, body);
        }
        if (err)
        {
            Log.printf("HttpJson: parse %s  %s\n", err.c_str(), url.c_str());
            return false;
        }
        return true;
    });
}

HttpJsonResult HttpJson::getStreamed(const String          &url,
                                     HttpBodySink           sink,
                                     void                  *sinkCtx,
                                     CircuitBreaker        *breaker,
                                     const HttpJsonOptions &opts)
{
    if (sink == nullptr)
    {
        _lastStatus = -1;
        return HttpJsonResult::Failed;
    }
    return request(url, breaker, opts, [&](HTTPClient &http) -> bool
    {
        SinkStream stream(sink, sinkCtx);
        const int n = http.writeToStream(&stream);
        if (n < 0)
        {
            Log.printf("HttpJson: body read failed (%d: %s)  %s\n", n,
                       HTTPClient::errorToString(n).c_str(), url.c_str());
            return false;
        }
        return true;
    });
}

HttpJsonResult HttpJson::request(const String          &url,
                                 CircuitBreaker        *breaker,
                                 const HttpJsonOptions &opts,
                                 const BodyReader      &readBody)
{
    if (breaker && breaker->isOpen())
    {
        _lastStatus = -1;
        Log.printf("%s: circuit open, skipping %s (%.0f s remaining)\n",
                   breaker->name(), url.c_str(), breaker->remainingMs() / 1000.0f);
        return HttpJsonResult::Failed;
    }

    if (!_secureInit)
    {
        _secure.setInsecure();   // hobby device; no cert pinning, as for every other fetcher
        _secure.setHandshakeTimeout(TimingConfiguration::TLS_HANDSHAKE_TIMEOUT_SECONDS);
        _secureInit = true;
    }

    // A kept-alive socket the server has since closed shows up as a transport error
    // on its first use.  Retry once on a fresh connection, but only when there was a
    // socket to go stale: against a dead host that would just double the wait.
    const String host   = hostOf(url);
    const bool   reused = _secure.connected() && host == _lastHost;
    _lastHost = host;
    _lastDnsFailed      = false;
    _lastTlsAllocFailed = false;
    _lastNetworkDown    = false;

    // Resolve first, unless a live socket makes it unnecessary.  HTTPClient reports a
    // failed lookup as an ordinary "connect failed", which the retry below would then
    // repeat at 7 s a time; resolving here tells the two apart and fails fast.  A DNS
    // failure says nothing about the host's health, so it bypasses the breaker.
    if (!reused && !resolveHost(host))
    {
        _secure.stop();
        _lastStatus    = -1;
        _lastDnsFailed = true;
        Log.printf("HttpJson: DNS unavailable for %s — skipping %s\n", host.c_str(), url.c_str());
        return HttpJsonResult::Failed;
    }

    HttpJsonResult result = attempt(url, opts, readBody);
    if (result == HttpJsonResult::Failed && _lastStatus < 0 && reused)
    {
        _secure.stop();
        if (resolveHost(host))
            result = attempt(url, opts, readBody);
        else
        {
            _lastStatus    = -1;
            _lastDnsFailed = true;
        }
    }
    else
    {
        // The connect itself failed.  Look the name up afresh before trying again:
        // lwIP hands back one address and keeps it for the record's TTL, so a
        // round-robin host with one dead server would otherwise fail until the entry
        // expires.  (The core calls dns_gethostbyname() from the user task the same
        // way, so flushing the cache from here is no less safe.)
        //
        // Not when the connect failed for lack of memory: nothing has changed on the
        // heap a few milliseconds later, so the retries would only fail again.  Nor when
        // the network itself is down: a fresh lookup of the same host cannot fix that,
        // and each retry would cost a handshake timeout.  Whether it is is checked
        // once, here, rather than after every retry.
        bool networkOk = true;
        if (result == HttpJsonResult::Failed &&
            _lastStatus == HTTPC_ERROR_CONNECTION_REFUSED && !_lastTlsAllocFailed)
        {
            networkOk = DnsHealth::networkOkAfterConnectFailure(bareHost(host).c_str(),
                                                                portOf(url));
            _lastNetworkDown = !networkOk;
        }

        for (uint8_t i = 0; i < opts.connectRetries &&
                            networkOk &&
                            result == HttpJsonResult::Failed &&
                            !_lastTlsAllocFailed &&
                            _lastStatus == HTTPC_ERROR_CONNECTION_REFUSED; ++i)
        {
            Log.printf("HttpJson: connect to %s failed — fresh DNS lookup, retry %u/%u\n",
                       host.c_str(), (unsigned)(i + 1), (unsigned)opts.connectRetries);
            _secure.stop();
            dns_clear_cache();
            if (!resolveHost(host))      // the resolver itself has gone: no point connecting
            {
                _lastStatus    = -1;
                _lastDnsFailed = true;
                break;
            }
            result = attempt(url, opts, readBody);
        }
    }

    // A dead link says nothing about the host, so it does not count against the breaker
    // (which would otherwise sit open for a minute after the link came back).
    if (breaker && !_lastNetworkDown)
    {
        if (result == HttpJsonResult::Failed)
        {
            if (breaker->recordFailure())
                _secure.stop();
        }
        else
        {
            breaker->recordSuccess();
        }
    }
    return result;
}

HttpJsonResult HttpJson::attempt(const String &url, const HttpJsonOptions &opts,
                                 const BodyReader &readBody)
{
    HTTPClient http;
    if (!http.begin(_secure, url))
    {
        _lastStatus = -1;
        Log.printf("HttpJson: begin() failed  %s\n", url.c_str());
        return HttpJsonResult::Failed;
    }
    http.setReuse(true);
    // Set on every attempt, not once: it must revert to the default for the next
    // caller after a request that asked for a shorter one.
    _secure.setHandshakeTimeout(opts.handshakeTimeoutS
                                    ? opts.handshakeTimeoutS
                                    : TimingConfiguration::TLS_HANDSHAKE_TIMEOUT_SECONDS);
    http.setTimeout(opts.timeoutMs);
    if (opts.connectTimeoutMs >= 0)
        http.setConnectTimeout(opts.connectTimeoutMs);
    http.addHeader("Accept", "application/json");
    for (uint8_t i = 0; i < opts.extraHeaderCount && opts.extraHeaders; ++i)
        http.addHeader(opts.extraHeaders[i].name, opts.extraHeaders[i].value);
    // setUserAgent(), not addHeader(): HTTPClient::addHeader() silently discards
    // User-Agent (it is one of the headers it writes itself), so the request would
    // go out as "ESP32HTTPClient" with no error and nothing to check.
    if (opts.userAgent)
        http.setUserAgent(opts.userAgent);
    if (opts.apiKey && opts.apiKey[0])
        http.addHeader("x-api-key", opts.apiKey);
    // HTTPClient only keeps the response headers it is told to collect, and must be told
    // before the request.
    static const char *kCollect[] = {"ETag", "Last-Modified"};
    if (opts.validatorsOut)
    {
        *opts.validatorsOut = HttpValidators();
        http.collectHeaders(kCollect, 2);
    }

    int code;
    if (opts.postBody)
    {
        http.addHeader("Content-Type", "application/json");
        code = http.POST(const_cast<uint8_t *>(opts.postBody), opts.postLen);
    }
    else
        code = http.GET();
    _lastStatus = code;

    if (opts.validatorsOut && (code == 200 || code == 304))
    {
        const String e = http.header("ETag"), m = http.header("Last-Modified");
        if (e.length() < sizeof opts.validatorsOut->etag)
            strcpy(opts.validatorsOut->etag, e.c_str());
        if (m.length() < sizeof opts.validatorsOut->lastModified)
            strcpy(opts.validatorsOut->lastModified, m.c_str());
    }

    if (code == 304)            // "unchanged since the validators you sent": a result, not a failure
    {
        http.end();
        return HttpJsonResult::NotModified;
    }

    if (code == 404)             // "not in this database" — expected, not an error
    {
        http.end();
        return HttpJsonResult::NotFound;
    }
    if (code != 200)
    {
        if (code < 0)
        {
            // HTTPClient reports every failed connect — TCP unreachable, DNS, or a
            // TLS handshake that did not complete — as "connection refused".  Say what
            // it is, and add mbedTLS's own error when there is one, which is what tells
            // a handshake failure from an address that simply does not answer.
            char tls[80] = "";
            const int tlsErr = _secure.lastError(tls, sizeof(tls));
            // Say which address was tried: adsb.lol round-robins across several servers,
            // and one that is down looks like any other connect failure.  The lookup is
            // answered from lwIP's cache, since the connect has just used it.
            String tried;
            if (code == HTTPC_ERROR_CONNECTION_REFUSED)
            {
                IPAddress ip;
                if (WiFi.hostByName(bareHost(hostOf(url)).c_str(), ip))
                    tried = String(" [") + ip.toString() + "]";
            }
            const TlsHealth::Heap8 h8 = TlsHealth::heap8();
            Log.printf("HttpJson: %s for %s%s (heap8 free %u, largest %u, low-water %u)",
                       code == HTTPC_ERROR_CONNECTION_REFUSED
                           ? "connect failed"
                           : HTTPClient::errorToString(code).c_str(),
                       url.c_str(), tried.c_str(), (unsigned)h8.free, (unsigned)h8.largest, (unsigned)h8.lowWater);
            if (tlsErr != 0)
                Log.printf(" — TLS error %d: %s", tlsErr, tls);
            Log.println();

            // Only a connect failure can be an allocation failure, and only then is
            // lastError() fresh (a failed lookup returns before setting it).
            if (code == HTTPC_ERROR_CONNECTION_REFUSED && tlsErr == TlsHealth::kSslAllocFailed)
            {
                _lastTlsAllocFailed = true;
                TlsHealth::recordAllocFailure();
                Log.printf("HttpJson: no room for a TLS session — %s\n",
                           TlsHealth::heapSummary().c_str());
            }
        }
        else
            Log.printf("HttpJson: HTTP %d for %s\n", code, url.c_str());
        http.end();
        return HttpJsonResult::Failed;
    }

    const bool read = readBody(http);
    http.end();
    return read ? HttpJsonResult::Ok : HttpJsonResult::Failed;
}
