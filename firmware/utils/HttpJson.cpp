/*
Derived from core/HttpJson.cpp in TheFlightWall_OSS by Charles Schwartz (chaim354),
https://github.com/chaim354/TheFlightWall_OSS, Apache License 2.0.  Modified — see
the notes in HttpJson.h.
*/
#include "utils/HttpJson.h"
#include "utils/TelnetLogger.h"

String HttpJson::hostOf(const String &url)
{
    int start = url.indexOf("://");
    start = (start < 0) ? 0 : start + 3;
    int end = url.indexOf('/', start);
    return (end < 0) ? url.substring(start) : url.substring(start, end);
}

HttpJsonResult HttpJson::getJson(const String       &url,
                                 JsonDocument       &doc,
                                 const JsonDocument *filter,
                                 CircuitBreaker     *breaker,
                                 uint32_t            timeoutMs)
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

    HttpJsonResult result = attempt(url, doc, filter, timeoutMs);
    if (result == HttpJsonResult::Failed && _lastStatus < 0 && reused)
    {
        _secure.stop();
        result = attempt(url, doc, filter, timeoutMs);
    }

    if (breaker)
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

HttpJsonResult HttpJson::attempt(const String &url, JsonDocument &doc,
                                 const JsonDocument *filter, uint32_t timeoutMs)
{
    HTTPClient http;
    if (!http.begin(_secure, url))
    {
        _lastStatus = -1;
        Log.printf("HttpJson: begin() failed  %s\n", url.c_str());
        return HttpJsonResult::Failed;
    }
    http.setReuse(true);
    http.setTimeout(timeoutMs);
    http.addHeader("Accept", "application/json");

    const int code = http.GET();
    _lastStatus = code;

    if (code == 404)             // "not in this database" — expected, not an error
    {
        http.end();
        return HttpJsonResult::NotFound;
    }
    if (code != 200)
    {
        if (code < 0)
            Log.printf("HttpJson: %s for %s (max block %u)\n",
                       HTTPClient::errorToString(code).c_str(), url.c_str(),
                       (unsigned)ESP.getMaxAllocHeap());
        else
            Log.printf("HttpJson: HTTP %d for %s\n", code, url.c_str());
        http.end();
        return HttpJsonResult::Failed;
    }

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
    http.end();

    if (err)
    {
        Log.printf("HttpJson: parse %s  %s\n", err.c_str(), url.c_str());
        return HttpJsonResult::Failed;
    }
    return HttpJsonResult::Ok;
}
