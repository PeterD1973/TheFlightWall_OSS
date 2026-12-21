/*
Purpose: WebConfig — minimal HTTP server, config API, and log streaming.
Uses WiFiServer/WiFiClient (already a project dependency) instead of the
WebServer library to avoid framework include-path issues.
*/
#include "utils/WebConfig.h"
#include "utils/ApiKey.h"
#include "utils/LocalTime.h"
#include "utils/TelnetLogger.h"
#include "utils/WifiProvisioner.h"
#include "config/RuntimeConfig.h"
#include "core/NameFit.h"
#include "core/DeviceStatus.h"
#include "core/OtaReporter.h"
#include "core/OtaUpdater.h"
#include <ArduinoJson.h>
#include <WiFi.h>
#include <vector>

WebConfig g_webConfig;

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void WebConfig::begin(uint16_t port)
{
    _server = WiFiServer(port);
    _server.begin();
    Log.printf("WebConfig: UI at http://%s/\n", WiFi.localIP().toString().c_str());
}

void WebConfig::end()
{
    _server.end();
    Log.println("WebConfig: UI stopped (port released)");
}

bool WebConfig::noteClient(uint32_t addr)
{
    for (uint8_t i = 0; i < _seenCount; ++i)
        if (_seenClients[i] == addr)
            return false;

    if (_seenCount < kMaxSeenClients)
    {
        _seenClients[_seenCount++] = addr;
    }
    else
    {
        // Oldest slot wins; a busy network simply re-announces now and then.
        _seenClients[_seenNext] = addr;
        _seenNext = (uint8_t)((_seenNext + 1) % kMaxSeenClients);
    }
    return true;
}

void WebConfig::loop()
{
    WiFiClient client = _server.accept();
    if (!client) return;

    // Logged before the request is read, so a client that connects and then
    // says nothing still shows up — that is the signature of a browser's
    // speculative pre-connect, and of a half-open connection.
    const IPAddress peer = client.remoteIP();
    if (noteClient((uint32_t)peer))
        Log.printf("WebConfig: first contact from %s\n", peer.toString().c_str());

    // ── Read request headers (until CRLFCRLF) ─────────────────────────────
    String raw;
    raw.reserve(512);
    bool headersRead = false;
    unsigned long t0 = millis();
    while (client.connected() && millis() - t0 < 2000 && !headersRead)
    {
        while (client.available() && !headersRead)
        {
            raw += (char)client.read();
            if (raw.endsWith("\r\n\r\n"))
                headersRead = true;
        }
        if (!headersRead) delay(1);
    }
    if (!headersRead)
    {
        // The elapsed time distinguishes the two cases: ~2000ms is a socket
        // that stalled, a few ms is a browser pre-connect it never used.
        Log.printf("WebConfig: %s connected but sent no request (%lums)\n",
                   peer.toString().c_str(), (unsigned long)(millis() - t0));
        client.stop();
        return;
    }

    // ── Parse request line ─────────────────────────────────────────────────
    int sp1 = raw.indexOf(' ');
    int sp2 = raw.indexOf(' ', sp1 + 1);
    if (sp1 < 0 || sp2 < 0) { client.stop(); return; }

    Req r;
    r.method = raw.substring(0, sp1);
    String fullPath = raw.substring(sp1 + 1, sp2);
    int qpos = fullPath.indexOf('?');
    if (qpos >= 0)
    {
        r.path  = fullPath.substring(0, qpos);
        r.query = fullPath.substring(qpos + 1);
    }
    else
    {
        r.path = fullPath;
    }

    // Poll endpoints stay silent: /api/log is read once a second and would
    // otherwise feed itself, each line appearing in the next poll's response.
    if (r.path != "/api/log" && r.path != "/api/display" && r.path != "/api/ota")
        Log.printf("WebConfig: %s %s from %s\n",
                   r.method.c_str(), r.path.c_str(), peer.toString().c_str());

    // ── Read POST body (Content-Length driven) ─────────────────────────────
    if (r.method == "POST")
    {
        int clIdx = raw.indexOf("Content-Length: ");
        if (clIdx >= 0)
        {
            int clEnd = raw.indexOf("\r\n", clIdx + 16);
            int bodyLen = raw.substring(clIdx + 16, clEnd).toInt();
            if (bodyLen > 0 && bodyLen < 8192)
            {
                r.body.reserve(bodyLen + 1);
                unsigned long bt = millis();
                while ((int)r.body.length() < bodyLen && millis() - bt < 3000)
                {
                    if (client.available()) r.body += (char)client.read();
                    else delay(1);
                }
            }
        }
    }

    // ── Route ──────────────────────────────────────────────────────────────
    if      (r.path == "/"                  && r.method == "GET")  handleRoot(client);
    else if (r.path == "/api/config"        && r.method == "GET")  handleGetConfig(client);
    else if (r.path == "/api/config"        && r.method == "POST") handlePostConfig(client, r);
    else if (r.path == "/api/config/reset"  && r.method == "POST") handleResetConfig(client);
    else if (r.path == "/api/restart"       && r.method == "POST") handleRestart(client);
    else if (r.path == "/api/wifi/reset"    && r.method == "POST") handleWifiReset(client);
    else if (r.path == "/api/log"           && r.method == "GET")  handleGetLog(client, r);
    else if (r.path == "/api/display"       && r.method == "GET")  handleGetDisplay(client);
    else if (r.path == "/api/status"        && r.method == "GET")  handleGetStatus(client);
    else if (r.path == "/api/ota"           && r.method == "GET")  handleGetOta(client);
    else if (r.path == "/api/ota"           && r.method == "POST") handlePostOta(client, r);
    else sendHttp(client, 404, "text/plain", "Not found");

    client.flush();
    client.stop();
}

// ---------------------------------------------------------------------------
// HTTP helpers
// ---------------------------------------------------------------------------

void WebConfig::sendHttp(WiFiClient &c, int code,
                          const char *contentType, const String &body)
{
    const char *reason = (code == 200) ? "OK"
                       : (code == 400) ? "Bad Request"
                       :                 "Not Found";
    c.printf("HTTP/1.1 %d %s\r\n"
             "Content-Type: %s\r\n"
             "Content-Length: %u\r\n"
             "Cache-Control: no-store\r\n"
             "Connection: close\r\n\r\n",
             code, reason, contentType, (unsigned)body.length());
    c.print(body);
}

void WebConfig::sendHtmlDirect(WiFiClient &c, const char *html, size_t len)
{
    // no-store, so "the page loads" always means the device answered just now.
    // A cached shell with dead fetches behind it looks identical to a healthy
    // one, which has cost real debugging time.
    c.printf("HTTP/1.1 200 OK\r\n"
             "Content-Type: text/html; charset=utf-8\r\n"
             "Content-Length: %u\r\n"
             "Cache-Control: no-store\r\n"
             "Connection: close\r\n\r\n",
             (unsigned)len);
    // Send in 512-byte chunks to avoid any single large write
    const size_t kChunk = 512;
    for (size_t sent = 0; sent < len; sent += kChunk)
        c.write((const uint8_t *)html + sent, min(kChunk, len - sent));
}

String WebConfig::qparam(const String &query, const char *key)
{
    String k = String(key) + "=";
    int pos = query.indexOf(k);
    if (pos < 0) return "";
    int start = pos + k.length();
    int end = query.indexOf('&', start);
    return end < 0 ? query.substring(start) : query.substring(start, end);
}

// ---------------------------------------------------------------------------
// Route handlers
// ---------------------------------------------------------------------------

// Declared at the bottom of this file as a raw string literal
extern const char kHtmlPage[];
extern const size_t kHtmlPageLen;

void WebConfig::handleRoot(WiFiClient &c)
{
    sendHtmlDirect(c, kHtmlPage, kHtmlPageLen);
}

// Firmware identity, image/rollback state, reset reason, heap, WiFi and filesystem
// space.  Contains nothing private (see core/DeviceStatus.h), so it is safe to log
// or paste when reporting a fault.
void WebConfig::handleGetStatus(WiFiClient &c)
{
    JsonDocument doc;
    DeviceStatus::build(doc.to<JsonObject>());
    String out;
    serializeJson(doc, out);
    sendHttp(c, 200, "application/json", out);
}

// Over-the-air updates (core/OtaUpdater.h).  The work itself runs on the loop task: a POST only
// asks for it, and the page polls GET until `state` goes back to "idle".
void WebConfig::handleGetOta(WiFiClient &c)
{
    JsonDocument doc;
    OtaUpdater::fillStatus(doc.to<JsonObject>());
    String out;
    serializeJson(doc, out);
    sendHttp(c, 200, "application/json", out);
}

void WebConfig::handlePostOta(WiFiClient &c, const Req &r)
{
    JsonDocument in;
    if (deserializeJson(in, r.body) != DeserializationError::Ok || !in.is<JsonObject>())
    {
        sendHttp(c, 400, "application/json", "{\"ok\":false,\"error\":\"bad JSON\"}");
        return;
    }
    if (in["url"].is<const char *>())
    {
        if (OtaUpdater::busy() || !OtaUpdater::setManifestUrl(String(in["url"].as<const char *>())))
        {
            sendHttp(c, 400, "application/json",
                     "{\"ok\":false,\"error\":\"the address must start with https:// and name a file, e.g. https://example.com/flightwall/manifest.json\"}");
            return;
        }
        sendHttp(c, 200, "application/json", "{\"ok\":true}");
        return;
    }
    if (in["report_key"].is<const char *>())
    {
        if (!OtaReporter::setKey(String(in["report_key"].as<const char *>())))
        {
            sendHttp(c, 400, "application/json",
                     "{\"ok\":false,\"error\":\"the key must be 8 to 64 characters with no spaces (copy it from the server's setup page)\"}");
            return;
        }
        sendHttp(c, 200, "application/json", "{\"ok\":true}");
        return;
    }
    if (in["settings"].is<JsonObject>())
    {
        JsonObjectConst st = in["settings"];
        if (!OtaUpdater::setSettings(st["auto"] | -1, st["interval_h"] | -1, st["when"] | -1))
        {
            sendHttp(c, 400, "application/json",
                     "{\"ok\":false,\"error\":\"choose a mode, an interval of 1 to 168 hours, and when to install\"}");
            return;
        }
        sendHttp(c, 200, "application/json", "{\"ok\":true}");
        return;
    }
    const String action = in["action"] | "";
    bool ok = false;
    if (action == "check")
        ok = OtaUpdater::requestCheck();
    else if (action == "install")
        ok = OtaUpdater::requestInstall();
    else if (action == "install_data")
        ok = OtaUpdater::requestInstallData();
    sendHttp(c, ok ? 200 : 409, "application/json",
             ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"busy, or nothing to install: check first\"}");
}

void WebConfig::handleGetConfig(WiFiClient &c)
{
    JsonDocument doc;
    doc["tar1090_host"]                  = String(g_config.tar1090_host);
    doc["center_lat"]                    = g_config.center_lat;
    doc["center_lon"]                    = g_config.center_lon;
    doc["radius_km"]                     = g_config.radius_km;
    doc["min_altitude_ft"]               = g_config.min_altitude_ft;
    doc["display_view"]                  = g_config.display_view;
    doc["display_brightness"]            = g_config.display_brightness;
    doc["text_color_r"]                  = g_config.text_color_r;
    doc["text_color_g"]                  = g_config.text_color_g;
    doc["text_color_b"]                  = g_config.text_color_b;
    doc["display_nearest_only"]          = g_config.display_nearest_only;
    doc["show_military"]                 = g_config.show_military;
    doc["show_ga"]                       = g_config.show_ga;
    doc["display_border"]                = g_config.display_border;
    doc["show_flight_number_with_logo"]  = g_config.show_flight_number_with_logo;
    doc["show_aircraft_type"]            = g_config.show_aircraft_type;
    doc["show_aircraft_registration"]    = g_config.show_aircraft_registration;
    doc["swap_aircraft_type_reg"]        = g_config.swap_aircraft_type_reg;
    doc["screen_facing"]                 = String(g_config.screen_facing);
    doc["display_flip"]                  = g_config.display_flip;
    doc["panel_color_order"]             = g_config.panel_color_order;
    doc["night_mode_enabled"]            = g_config.night_mode_enabled;
    doc["night_start_minutes"]           = g_config.night_start_minutes;
    doc["night_end_minutes"]             = g_config.night_end_minutes;
    doc["night_brightness"]              = g_config.night_brightness;
    doc["timezone"]                      = String(g_config.timezone);
    doc["show_weather"]                  = g_config.show_weather;
    doc["fetch_interval_seconds"]        = g_config.fetch_interval_seconds;
    doc["local_fetch_interval_seconds"]  = g_config.local_fetch_interval_seconds;
    doc["display_cycle_seconds"]         = g_config.display_cycle_seconds;
    doc["aeroapi_cache_ttl_seconds"]     = g_config.aeroapi_cache_ttl_seconds;
    doc["aeroapi_fail_cache_ttl_seconds"] = g_config.aeroapi_fail_cache_ttl_seconds;

    // API keys: client ID is not secret; secrets are masked so they are never
    // transmitted back to the browser, but a "***" sentinel signals they are set.
    doc["opensky_client_id"]     = String(g_config.opensky_client_id);
    doc["opensky_client_secret"] = (strlen(g_config.opensky_client_secret) > 0) ? "***" : "";
    doc["position_source"]       = g_config.position_source;
    doc["aeroapi_key"]           = (strlen(g_config.aeroapi_key)           > 0) ? "***" : "";
    doc["adsblol_key"]           = (strlen(g_config.adsblol_key)           > 0) ? "***" : "";

    String out;
    serializeJson(doc, out);
    sendHttp(c, 200, "application/json", out);
}

void WebConfig::handlePostConfig(WiFiClient &c, const Req &r)
{
    if (r.body.isEmpty())
    {
        sendHttp(c, 400, "application/json", "{\"ok\":false,\"error\":\"empty body\"}");
        return;
    }

    JsonDocument doc;
    if (deserializeJson(doc, r.body))
    {
        sendHttp(c, 400, "application/json", "{\"ok\":false,\"error\":\"JSON parse error\"}");
        return;
    }

    // ArduinoJson "| current" idiom: keeps existing value when key is absent
    {
        const char *v = doc["tar1090_host"] | g_config.tar1090_host;
        strncpy(g_config.tar1090_host, v, sizeof(g_config.tar1090_host) - 1);
        g_config.tar1090_host[sizeof(g_config.tar1090_host) - 1] = '\0';
    }
    g_config.center_lat   = doc["center_lat"]   | g_config.center_lat;
    g_config.center_lon   = doc["center_lon"]   | g_config.center_lon;
    g_config.radius_km    = doc["radius_km"]    | g_config.radius_km;
    g_config.min_altitude_ft = doc["min_altitude_ft"] | g_config.min_altitude_ft;

    // Clamp to a known view so a bad value can't leave the renderer in limbo
    {
        const int v = doc["display_view"] | (int)g_config.display_view;
        g_config.display_view = (v == DISPLAY_VIEW_READABLE) ? DISPLAY_VIEW_READABLE
                              : (v == DISPLAY_VIEW_RADAR)    ? DISPLAY_VIEW_RADAR
                                                             : DISPLAY_VIEW_DETAILED;
    }
    g_config.display_brightness = (uint8_t)(doc["display_brightness"] | (int)g_config.display_brightness);
    g_config.text_color_r       = (uint8_t)(doc["text_color_r"]       | (int)g_config.text_color_r);
    g_config.text_color_g       = (uint8_t)(doc["text_color_g"]       | (int)g_config.text_color_g);
    g_config.text_color_b       = (uint8_t)(doc["text_color_b"]       | (int)g_config.text_color_b);

    g_config.display_nearest_only         = doc["display_nearest_only"]         | g_config.display_nearest_only;
    g_config.show_military                = doc["show_military"]                | g_config.show_military;
    g_config.show_ga                      = doc["show_ga"]                      | g_config.show_ga;
    g_config.display_border               = doc["display_border"]               | g_config.display_border;
    g_config.show_flight_number_with_logo = doc["show_flight_number_with_logo"] | g_config.show_flight_number_with_logo;
    g_config.show_aircraft_type           = doc["show_aircraft_type"]           | g_config.show_aircraft_type;
    g_config.show_aircraft_registration   = doc["show_aircraft_registration"]   | g_config.show_aircraft_registration;
    g_config.swap_aircraft_type_reg       = doc["swap_aircraft_type_reg"]       | g_config.swap_aircraft_type_reg;

    const char *facing = doc["screen_facing"] | g_config.screen_facing;
    strncpy(g_config.screen_facing, facing, sizeof(g_config.screen_facing) - 1);
    g_config.screen_facing[sizeof(g_config.screen_facing) - 1] = '\0';

    g_config.display_flip          = doc["display_flip"]          | g_config.display_flip;
    {
        const int o = doc["panel_color_order"] | (int)g_config.panel_color_order;
        if (o >= PANEL_COLOR_ORDER_RGB && o <= PANEL_COLOR_ORDER_BGR)
            g_config.panel_color_order = (uint8_t)o;
    }
    g_config.night_mode_enabled    = doc["night_mode_enabled"]    | g_config.night_mode_enabled;
    g_config.night_start_minutes   = (uint16_t)(doc["night_start_minutes"] | (int)g_config.night_start_minutes);
    g_config.night_end_minutes     = (uint16_t)(doc["night_end_minutes"]   | (int)g_config.night_end_minutes);
    g_config.night_brightness      = (uint8_t)(doc["night_brightness"]     | (int)g_config.night_brightness);
    g_config.show_weather          = doc["show_weather"]          | g_config.show_weather;
    if (doc["timezone"].is<const char *>())
    {
        // A POSIX TZ string: letters, digits and + - : , . / only.  Anything else is
        // refused and the current zone kept, so a mistyped field cannot leave the
        // clock somewhere odd.  Empty means UTC.
        const char *tz = doc["timezone"].as<const char *>();
        bool ok = strlen(tz) < sizeof(g_config.timezone);
        for (const char *q = tz; ok && *q; ++q)
            ok = isalnum((unsigned char)*q) || strchr("+-:,./", *q);
        if (ok)
            strncpy(g_config.timezone, tz, sizeof(g_config.timezone) - 1);
    }

    {
        // Clamp to a known source so a bad value cannot leave the wall with none.
        const int src = doc["position_source"] | (int)g_config.position_source;
        g_config.position_source = resolvePositionSource((uint8_t)src);
    }

    g_config.fetch_interval_seconds        = doc["fetch_interval_seconds"]        | g_config.fetch_interval_seconds;
    g_config.local_fetch_interval_seconds  = doc["local_fetch_interval_seconds"]  | g_config.local_fetch_interval_seconds;
    g_config.display_cycle_seconds         = doc["display_cycle_seconds"]         | g_config.display_cycle_seconds;
    g_config.aeroapi_cache_ttl_seconds     = doc["aeroapi_cache_ttl_seconds"]      | g_config.aeroapi_cache_ttl_seconds;
    g_config.aeroapi_fail_cache_ttl_seconds = doc["aeroapi_fail_cache_ttl_seconds"] | g_config.aeroapi_fail_cache_ttl_seconds;

    // API keys and credentials.  The page always posts these fields: "***" means "unchanged" (it is
    // what GET /api/config sends for a secret that is set), and anything else replaces the value,
    // including an empty string, which removes it.  An absent field leaves the value alone.
    auto setCredential = [&](const char *name, char *dst, size_t dstSize, bool isKey) {
        if (!doc[name].is<const char *>())
            return;
        const char *v = doc[name];
        if (strcmp(v, "***") == 0)
            return;
        if (isKey)
            sanitizeApiKey(v, dst, dstSize);
        else
        {
            strncpy(dst, v, dstSize - 1);
            dst[dstSize - 1] = '\0';
        }
    };
    setCredential("opensky_client_id",     g_config.opensky_client_id,     sizeof(g_config.opensky_client_id),     false);
    setCredential("opensky_client_secret", g_config.opensky_client_secret, sizeof(g_config.opensky_client_secret), false);
    setCredential("aeroapi_key",           g_config.aeroapi_key,           sizeof(g_config.aeroapi_key),           true);
    setCredential("adsblol_key",           g_config.adsblol_key,           sizeof(g_config.adsblol_key),           true);

    applyTimezone();
    saveConfig();
    Log.println("WebConfig: settings updated and saved to NVS");
    sendHttp(c, 200, "application/json", "{\"ok\":true}");
}

void WebConfig::handleResetConfig(WiFiClient &c)
{
    resetConfig();
    Log.println("WebConfig: settings reset to firmware defaults");
    sendHttp(c, 200, "application/json", "{\"ok\":true}");
}

void WebConfig::handleRestart(WiFiClient &c)
{
    Log.println("WebConfig: restart requested via web UI");
    sendHttp(c, 200, "application/json", "{\"ok\":true}");
    c.flush();
    c.stop();
    delay(200);
    ESP.restart();
}

void WebConfig::handleWifiReset(WiFiClient &c)
{
    Log.println("WebConfig: WiFi credentials cleared via web UI — restarting into setup AP");
    sendHttp(c, 200, "application/json", "{\"ok\":true}");
    c.flush();
    c.stop();
    delay(200);
    WifiProvisioner::clearCredentials();
    ESP.restart();
}

void WebConfig::setCurrentFlight(const FlightInfo *f)
{
    _displayActive  = (f != nullptr);
    _displayHasLogo = f && !f->airline_logo_rgb565.empty();
    if (f)
    {
        _displayFlight = *f;
        // Keep a separate copy for the web canvas preview, then clear from the
        // flight copy so the persistent heap object doesn't accumulate logo vectors
        // (which fragment the allocator and trigger MBEDTLS_ERR_SSL_ALLOC_FAILED).
        _displayLogo = _displayHasLogo ? f->airline_logo_rgb565 : std::vector<uint16_t>{};
        _displayFlight.airline_logo_rgb565.clear();
    }
    else
    {
        _displayLogo.clear();
    }
}

void WebConfig::handleGetDisplay(WiFiClient &c)
{
    JsonDocument doc;
    doc["active"] = _displayActive;

    if (_displayActive)
    {
        const FlightInfo &f = _displayFlight;

        const String ident = f.ident.length() ? f.ident : f.ident_icao;
        doc["ident"]      = ident;
        doc["ident_iata"] = f.ident_iata.length() ? f.ident_iata : ident;

        // Airline name: prefer full display name, then IATA/ICAO operator codes
        // Private aircraft show their owner in the airline slot, as the panel does,
        // shortened the same way where it will not fit the 15-character text column.
        char ownerFit[40] = "";
        const bool ownerAbbrev = f.owner.length() > 0 &&
                                 abbreviateName(f.owner.c_str(), 15, ownerFit, sizeof(ownerFit));
        doc["airline_name"] = f.owner.length()                     ? (ownerAbbrev ? String(ownerFit) : f.owner)
                            : f.airline_display_name_full.length() ? f.airline_display_name_full
                            : f.operator_iata.length()             ? f.operator_iata
                            : f.operator_icao.length()             ? f.operator_icao
                            : f.operator_code;

        // Airport codes: prefer IATA, fall back to ICAO
        doc["origin"] = f.origin.code_iata.length()      ? f.origin.code_iata      : f.origin.code_icao;
        doc["dest"]   = f.destination.code_iata.length() ? f.destination.code_iata : f.destination.code_icao;

        // Airport names for the readable view — same name → IATA → ICAO fallback
        // the renderer applies, so the preview degrades identically.
        doc["origin_name"] = f.origin.name.length()      ? f.origin.name
                           : f.origin.code_iata.length() ? f.origin.code_iata
                           :                               f.origin.code_icao;
        doc["dest_name"]   = f.destination.name.length()      ? f.destination.name
                           : f.destination.code_iata.length() ? f.destination.code_iata
                           :                                    f.destination.code_icao;

        // Aircraft: prefer human-readable short name, fall back to ICAO type code
        doc["aircraft_name"] = f.aircraft_display_name_short.length()
                                 ? f.aircraft_display_name_short : f.aircraft_code;
        doc["aircraft_name_full"] = f.aircraft_display_name_full.length()
                                 ? f.aircraft_display_name_full
                                 : (f.aircraft_display_name_short.length()
                                        ? f.aircraft_display_name_short : f.aircraft_code);
        doc["registration"]  = f.registration;
        // "MIL" / "GA" for traffic with no route, so the preview shows what the
        // panel shows in that slot.  Empty for airline traffic.
        doc["category"] = (f.category == FLIGHT_CATEGORY_MILITARY) ? "MIL"
                        : f.owner.length()                         ? "PVT"
                        : (f.category == FLIGHT_CATEGORY_GA)       ? "GA" : "";

        // Telemetry — FlightInfo stores display-ready units (ft, kt, deg, fpm).
        // Ground speed goes out in knots, matching what buildTelemetryLine1()
        // renders on the panel; the preview must not disagree with the display.
        doc["altitude_ft"] = isnan(f.baro_altitude) ? 0 : (int)round(f.baro_altitude);
        doc["speed_kt"]    = isnan(f.velocity)       ? 0 : (int)round(f.velocity);
        doc["heading_deg"] = isnan(f.heading)         ? 0 : (int)round(f.heading);
        doc["vspeed_fpm"]  = isnan(f.vertical_rate)   ? 0 : (int)round(f.vertical_rate);
        doc["distance_mi"] = isnan(f.distance_km)     ? 0 : (int)round(f.distance_km * 0.621371f);
        doc["bearing_deg"] = isnan(f.bearing_deg)     ? 0.0 : (double)f.bearing_deg;
        doc["has_logo"]    = _displayHasLogo;
    }

    String out;
    serializeJson(doc, out);

    // Append logo pixels after ArduinoJson serialisation to avoid a large
    // internal copy inside JsonDocument.  Each of the 1024 RGB565 pixels is
    // encoded as 4 lowercase hex digits; the JS canvas preview decodes them.
    if (_displayHasLogo && !_displayLogo.empty())
    {
        static const char kHex[] = "0123456789abcdef";
        out.remove(out.length() - 1);  // strip trailing '}'
        out += ",\"logo_hex\":\"";
        out.reserve(out.length() + _displayLogo.size() * 4 + 3);
        for (uint16_t v : _displayLogo)
        {
            out += kHex[(v >> 12) & 0xF];
            out += kHex[(v >>  8) & 0xF];
            out += kHex[(v >>  4) & 0xF];
            out += kHex[ v        & 0xF];
        }
        out += "\"}";
    }

    sendHttp(c, 200, "application/json", out);
}

void WebConfig::handleGetLog(WiFiClient &c, const Req &r)
{
    uint32_t cursor = 0;
    String cv = qparam(r.query, "cursor");
    if (cv.length()) cursor = (uint32_t)cv.toInt();

    // Streamed one line at a time from fixed stack buffers.  The old version copied up
    // to 150 Strings and built the whole reply in one ~12 KB block, once a second for
    // every open config page, which is exactly the allocation TLS needs to find free.
    // No Content-Length: the connection closes after the reply (as everywhere here).
    c.print("HTTP/1.1 200 OK\r\n"
            "Content-Type: application/json\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: close\r\n\r\n"
            "{\"lines\":[");

    char line[LogRing::kMaxLine + 1];
    char out[640];              // worst case: every char escaped (2x) plus quotes/comma
    size_t o = 0;
    size_t len = 0;
    uint32_t seq = 0;
    uint32_t next = cursor;
    bool any = false;
    bool first = true;

    while (Log.readLine(next, line, sizeof line, len, seq))
    {
        next = seq + 1;
        any = true;
        if (o + 2 * len + 4 > sizeof out)
        {
            c.write((const uint8_t *)out, o);
            o = 0;
        }
        if (!first) out[o++] = ',';
        first = false;
        out[o++] = '"';
        for (size_t i = 0; i < len; ++i)
        {
            const char ch = line[i];
            if      (ch == '"')  { out[o++] = '\\'; out[o++] = '"'; }
            else if (ch == '\\') { out[o++] = '\\'; out[o++] = '\\'; }
            else if (ch == '\r') { /* skip */ }
            else if ((unsigned char)ch < 0x20) { out[o++] = ' '; }   // keep the JSON valid
            else                 out[o++] = ch;
        }
        out[o++] = '"';
    }

    // Nothing sent: report where the log is now, which also resets a cursor the page
    // kept across a reboot.
    if (!any) next = Log.nextSeq();

    if (o + 32 > sizeof out)    // room for the closing bracket, key and a 10-digit number
    {
        c.write((const uint8_t *)out, o);
        o = 0;
    }
    o += snprintf(out + o, sizeof out - o, "],\"cursor\":%u}", (unsigned)next);
    c.write((const uint8_t *)out, o);
}

// ---------------------------------------------------------------------------
// Embedded single-page UI
// ---------------------------------------------------------------------------

// One <option> per zone in utils/LocalTime.h, so the page and the firmware cannot
// disagree about which zones exist.
#define FW_TZ_OPTION(label, tz) "<option value=\"" tz "\">" label "</option>"

const char kHtmlPage[] =
"<!DOCTYPE html>"
"<html>"
"<head>"
"<meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
"<title>FlightWall</title>"
"<style>"
"*{box-sizing:border-box;margin:0;padding:0}"
"body{background:#0d1117;color:#c9d1d9;font:13px/1.5 monospace;height:100vh;display:flex;flex-direction:column}"
"header{padding:10px 16px;background:#161b22;border-bottom:1px solid #30363d;font-size:15px}"
".main{display:flex;flex:1;overflow:hidden}"
".pane{overflow-y:auto}"
".cfg{width:340px;min-width:240px;border-right:1px solid #30363d;padding:14px}"
".log{flex:1;display:flex;flex-direction:column;padding:12px}"
"h2{color:#8b949e;font-size:11px;text-transform:uppercase;letter-spacing:.06em;margin:14px 0 6px;padding-bottom:4px;border-bottom:1px solid #21262d}"
"h2:first-child{margin-top:0}"
".r2{display:grid;gap:8px;grid-template-columns:1fr 1fr;margin-bottom:8px}"
".r3{display:grid;gap:8px;grid-template-columns:1fr 1fr 1fr}"
".f{margin-bottom:8px}"
"label{display:block;color:#8b949e;font-size:11px;margin-bottom:3px}"
"input,select{width:100%;background:#161b22;border:1px solid #30363d;color:#c9d1d9;padding:5px 7px;border-radius:4px;font:inherit}"
"input:focus,select:focus{outline:1px solid #388bfd;border-color:#388bfd}"
".ck{display:flex;align-items:center;margin-bottom:7px;font-size:12px;cursor:pointer}"
".ck input{width:auto;margin-right:6px;accent-color:#238636;cursor:pointer}"
".acts{display:flex;align-items:center;gap:8px;margin-top:14px;flex-wrap:wrap}"
".btn{border:none;padding:7px 14px;border-radius:5px;cursor:pointer;font:inherit;font-size:12px}"
".bs{background:#238636;color:#fff}.br{background:#21262d;border:1px solid #30363d;color:#c9d1d9}"
".btn:hover{opacity:.85}"
"#st{font-size:12px;color:#8b949e}"
"#lb{height:160px;background:#161b22;border:1px solid #21262d;border-radius:4px;overflow-y:auto;padding:8px;font-size:11px;line-height:1.4}"
".ll{color:#8b949e;white-space:pre-wrap;word-break:break-all}"
".lln{color:#c9d1d9}"
"#lc{font-size:11px;color:#484f58;margin-top:4px}"
"@media(max-width:680px){.main{flex-direction:column;height:auto}.cfg{width:100%;border-right:none;border-bottom:1px solid #30363d}.log{min-height:400px}}"
"input[type=time]::-webkit-calendar-picker-indicator{filter:invert(.7)}"
"#dmp{font:12px/12px 'Courier New',monospace;zoom:0.333;display:block;align-self:flex-start;white-space:pre;background:#000;border:1px solid #333;margin-bottom:8px}"
"</style>"
"</head>"
"<body>"
"<header>&#9992; FlightWall</header>"
"<div class=\"main\">"
"<div class=\"pane cfg\">"
"<h2>WiFi</h2>"
"<div class=\"acts\" style=\"margin-bottom:12px\">"
"<button class=\"btn br\" onclick=\"wifiReset()\">Change WiFi network&hellip;</button>"
"</div>"
"<h2>Local ADS-B</h2>"
"<div class=\"f\"><label>tar1090 host (IP or hostname, blank = OpenSky only)</label>"
"<input id=\"tar1090_host\" autocomplete=\"off\" spellcheck=\"false\" placeholder=\"e.g. 192.168.1.10\"></div>"
"<div class=\"f\"><label>Internet position source <small>(used when there is no local receiver, or it does not answer; the other is the fallback)</small></label>"
"<select id=\"position_source\">"
"<option value=\"0\">adsb.lol (key optional)</option>"
"<option value=\"1\">OpenSky (needs credentials)</option>"
"<option value=\"3\">Flightradar24 (unofficial &ndash; see note)</option>"
"</select>"
"<small style=\"display:block;margin-top:6px\">Flightradar24 is an unofficial scrape of its own web page&rsquo;s feed. It breaches their Terms of Service, so use it for personal, non-commercial purposes only, and at your own risk. It sends browser-like request headers, which the feed requires, and gives each flight&rsquo;s route directly. If it refuses a request, or changes format, the wall falls back to adsb.lol and leaves it alone for a while.</small></div>"
"<h2>Location</h2>"
"<div class=\"r2\">"
"<div class=\"f\"><label>Latitude</label><input type=\"number\" step=\"any\" id=\"center_lat\"></div>"
"<div class=\"f\"><label>Longitude</label><input type=\"number\" step=\"any\" id=\"center_lon\"></div>"
"</div>"
"<div class=\"f\"><label>Search radius (km)</label><input type=\"number\" step=\"1\" min=\"1\" id=\"radius_km\"></div>"
"<div class=\"f\"><label>Minimum altitude (ft) <small>(blank = no filter)</small></label><input type=\"number\" step=\"1\" min=\"0\" placeholder=\"blank = no filter\" id=\"min_altitude_ft\"></div>"
"<h2>Display</h2>"
"<div class=\"f\"><label>Card layout</label>"
"<label class=\"ck\"><input type=\"radio\" name=\"display_view\" value=\"0\" id=\"display_view_0\">"
"Detailed &mdash; airport codes, ICAO type, registration</label>"
"<label class=\"ck\"><input type=\"radio\" name=\"display_view\" value=\"1\" id=\"display_view_1\">"
"Readable &mdash; airline, aircraft and airport names</label>"
"<label class=\"ck\"><input type=\"radio\" name=\"display_view\" value=\"2\" id=\"display_view_2\">"
"Radar &mdash; every aircraft in range, plotted on a scope</label>"
"</div>"
"<div class=\"r2\">"
"<div class=\"f\"><label>Brightness (0-255)</label><input type=\"number\" min=\"0\" max=\"255\" id=\"display_brightness\"></div>"
"<div class=\"f\"><label>Screen facing</label>"
"<select id=\"screen_facing\">"
"<option>N</option><option>NNE</option><option>NE</option><option>ENE</option>"
"<option>E</option><option>ESE</option><option>SE</option><option>SSE</option>"
"<option>S</option><option>SSW</option><option>SW</option><option>WSW</option>"
"<option>W</option><option>WNW</option><option>NW</option><option>NNW</option>"
"</select></div>"
"</div>"
"<div class=\"f\"><label>Text colour (R / G / B)</label>"
"<div class=\"r3\">"
"<input type=\"number\" min=\"0\" max=\"255\" id=\"text_color_r\" placeholder=\"R\">"
"<input type=\"number\" min=\"0\" max=\"255\" id=\"text_color_g\" placeholder=\"G\">"
"<input type=\"number\" min=\"0\" max=\"255\" id=\"text_color_b\" placeholder=\"B\">"
"</div></div>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"display_nearest_only\">Nearest flight only</label>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"show_military\">Show military aircraft <small>(cards and radar detail)</small></label>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"show_ga\">Show GA / private aircraft <small>(cards and radar detail)</small></label>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"show_weather\">Show airport weather (METAR) when there are no flights <small>(off: show the local time)</small></label>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"display_border\">Show border</label>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"show_flight_number_with_logo\">Flight number with logo</label>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"show_aircraft_type\">Show aircraft type</label>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"show_aircraft_registration\">Show aircraft registration</label>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"swap_aircraft_type_reg\">&nbsp;&nbsp;&#8627; Swap order (reg above type)</label>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"display_flip\">Flip display 180&#176; (USB on opposite side)</label>"
"<div class=\"f\"><label>Panel colour order <small>(only change if colours are wrong)</small></label>"
"<select id=\"panel_color_order\">"
"<option value=\"0\">RGB &mdash; standard</option>"
"<option value=\"1\">RBG &mdash; green and blue swapped</option>"
"<option value=\"2\">GRB</option>"
"<option value=\"3\">GBR</option>"
"<option value=\"4\">BRG</option>"
"<option value=\"5\">BGR &mdash; red and blue swapped</option>"
"</select></div>"
"<h2>Night mode</h2>"
"<label class=\"ck\"><input type=\"checkbox\" id=\"night_mode_enabled\">Enable night dimming</label>"
"<div class=\"r2\">"
"<div class=\"f\"><label>Night start (local time)</label><input type=\"time\" id=\"night_start_time\"></div>"
"<div class=\"f\"><label>Night end (local time)</label><input type=\"time\" id=\"night_end_time\"></div>"
"</div>"
"<div class=\"f\"><label>Night brightness (0-255)</label><input type=\"number\" min=\"0\" max=\"255\" id=\"night_brightness\"></div>"
"<div class=\"f\"><label>Time zone <small>(night times and the clock are local time here, daylight saving included)</small></label>"
"<select id=\"tz_select\" onchange=\"tzPick()\">"
FW_TIMEZONE_LIST(FW_TZ_OPTION)
"<option value=\"custom\">Other (POSIX TZ string)&hellip;</option>"
"</select>"
"<input type=\"text\" id=\"timezone\" maxlength=\"47\" placeholder=\"e.g. GMT0BST,M3.5.0/1,M10.5.0\" style=\"display:none;margin-top:6px\">"
"</div>"
"<h2>Timing</h2>"
"<div class=\"r2\">"
"<div class=\"f\"><label>Fetch interval &mdash; local ADS-B (s)</label><input type=\"number\" min=\"1\" id=\"local_fetch_interval_seconds\"></div>"
"<div class=\"f\"><label>Fetch interval &mdash; online services (s)</label><input type=\"number\" min=\"10\" id=\"fetch_interval_seconds\"></div>"
"</div>"
"<div class=\"r2\">"
"<div class=\"f\"><label>Display cycle (s)</label><input type=\"number\" min=\"1\" id=\"display_cycle_seconds\"></div>"
"</div>"
"<div class=\"r2\">"
"<div class=\"f\"><label>API cache TTL (s)</label><input type=\"number\" min=\"60\" id=\"aeroapi_cache_ttl_seconds\"></div>"
"<div class=\"f\"><label>Fail cache TTL (s)</label><input type=\"number\" min=\"30\" id=\"aeroapi_fail_cache_ttl_seconds\"></div>"
"</div>"
"<h2>API Keys</h2>"
"<div class=\"f\"><small>A saved key shows as dots. Leave it alone to keep it, or empty the box to remove it.</small></div>"
"<div class=\"f\"><label>OpenSky Client ID</label>"
"<input id=\"opensky_client_id\" autocomplete=\"off\" spellcheck=\"false\" placeholder=\"From OpenSky developer settings\"></div>"
"<div class=\"f\"><label>OpenSky Client Secret</label>"
"<input type=\"password\" id=\"opensky_client_secret\" autocomplete=\"new-password\" placeholder=\"Not set\"></div>"
"<div class=\"f\"><label>AeroAPI Key</label>"
"<input type=\"password\" id=\"aeroapi_key\" autocomplete=\"new-password\" placeholder=\"Not set\"></div>"
"<div class=\"f\"><label>adsb.lol API key <small>(optional; blank = anonymous requests)</small></label>"
"<input type=\"password\" id=\"adsblol_key\" autocomplete=\"new-password\" spellcheck=\"false\" placeholder=\"Blank = anonymous\"></div>"
"<h2>Firmware updates</h2>"
"<div class=\"f\"><small>Signed releases only: the wall checks a signature against a key built into the firmware, so a wrong or tampered file is refused. The wall can check by itself and, if you allow it, install what it finds.</small></div>"
"<div class=\"f\"><label>Update manifest address</label>"
"<input id=\"ota_url\" autocomplete=\"off\" spellcheck=\"false\" placeholder=\"https://example.com/flightwall/manifest.json\"></div>"
"<div class=\"acts\" style=\"margin-bottom:6px\">"
"<button class=\"btn\" onclick=\"otaSaveUrl()\">Save address</button>"
"<button class=\"btn\" id=\"ota_check\" onclick=\"otaDo('check')\">Check now</button>"
"<button class=\"btn bs\" id=\"ota_install\" onclick=\"otaInstall()\" disabled>Install update</button>"
"<button class=\"btn bs\" id=\"ota_data\" onclick=\"otaInstallData()\" disabled>Update data files</button>"
"</div>"
"<div class=\"f\"><small id=\"ota_msg\">Loading…</small></div>"
"<div class=\"f\"><label>Automatic updates</label>"
"<select id=\"ota_auto\">"
"<option value=\"0\">Off: only when I press a button</option>"
"<option value=\"1\">Check, and tell me here (installs nothing)</option>"
"<option value=\"2\">Check, and install data files and logos</option>"
"<option value=\"3\">Check, and install everything, firmware included</option>"
"</select></div>"
"<div class=\"f\"><label>Check every (hours, 1 to 168)</label>"
"<input type=\"number\" min=\"1\" max=\"168\" step=\"1\" id=\"ota_int\"></div>"
"<div class=\"f\"><label>Install</label>"
"<select id=\"ota_when\">"
"<option value=\"1\">Only when the wall is quiet (night window, or no flights on show)</option>"
"<option value=\"0\">As soon as an update is found</option>"
"</select></div>"
"<div class=\"acts\" style=\"margin-bottom:6px\"><button class=\"btn\" onclick=\"otaSaveSettings()\">Save update settings</button></div>"
"<div class=\"f\"><label>Status report key <small>(optional; lets the update server show this wall)</small></label>"
"<input type=\"password\" id=\"ota_rkey\" autocomplete=\"new-password\" spellcheck=\"false\" placeholder=\"Not set\"></div>"
"<div class=\"acts\" style=\"margin-bottom:6px\">"
"<button class=\"btn\" onclick=\"otaSaveKey()\">Save key</button>"
"<button class=\"btn br\" onclick=\"otaRemoveKey()\">Remove key</button></div>"
"<div class=\"f\"><small id=\"ota_rpt\">&nbsp;</small></div>"
"<div class=\"acts\">"
"<button class=\"btn bs\" onclick=\"save()\">Save &amp; Apply</button>"
"<button class=\"btn br\" onclick=\"rst()\">Reset defaults</button>"
"<button class=\"btn\" onclick=\"reboot()\">Restart ESP32</button>"
"<span id=\"st\"></span>"
"</div>"
"<p><small>Aircraft owner data &copy; <a href=\"https://www.celebplanes.com\" target=\"_blank\" rel=\"noopener\">celebplanes.com</a></small></p>"
"</div>"
"<div class=\"pane log\">"
"<h2>Display Preview</h2>"
"<pre id=\"dmp\"></pre>"
"<h2>Serial log</h2>"
"<div id=\"lb\"></div>"
"<div id=\"lc\"></div>"
"</div>"
"</div>"
"<script>"
"var cur=0,tot=0,lb=document.getElementById('lb'),dispData=null;"
"function load(){"
"fetch('/api/config').then(function(r){return r.json();}).then(function(d){"
"Object.keys(d).forEach(function(k){"
"var e=document.getElementById(k);if(!e)return;"
"if(e.type==='checkbox')e.checked=!!d[k];else e.value=d[k];"
"});"
// display_view is a radio group, so the generic loop above skips it (there is
// no element whose id is 'display_view') — select the matching radio by value.
"var vr=document.querySelector('input[name=display_view][value=\"'+(d.display_view||0)+'\"]');"
"if(vr)vr.checked=true;"
"var toTime=function(m){var h=Math.floor(m/60),n=m%60;return(h<10?'0'+h:''+h)+':'+(n<10?'0'+n:''+n);};"
"var maEl=document.getElementById('min_altitude_ft');if(maEl&&d.min_altitude_ft===-1)maEl.value='';"
"document.getElementById('night_start_time').value=toTime(d.night_start_minutes||0);"
"document.getElementById('night_end_time').value=toTime(d.night_end_minutes||0);"
// The zone is a preset when it matches an option exactly, otherwise a custom string.
"var tzs=document.getElementById('tz_select');tzs.value=d.timezone||'UTC0';"
"if(tzs.value!==(d.timezone||'UTC0'))tzs.value='custom';"
"tzPick();"
// Secret fields: the server sends "***" for one that is set and never the value itself.  The
// marker stays in the box meaning "unchanged"; emptying the box removes the secret.
"['opensky_client_secret','aeroapi_key','adsblol_key'].forEach(function(k){"
"var e=document.getElementById(k);if(e)e.value=d[k]||'';"
"});"
"updateDisp();"
"});"
"}"
"function tzPick(){"
"var s=document.getElementById('tz_select'),t=document.getElementById('timezone');"
"t.style.display=s.value==='custom'?'block':'none';"
"}"
"function save(){"
"var d={};"
"['center_lat','center_lon','radius_km'].forEach(function(k){d[k]=parseFloat(document.getElementById(k).value);});"
"['display_brightness','text_color_r','text_color_g','text_color_b',"
"'fetch_interval_seconds','local_fetch_interval_seconds','display_cycle_seconds',"
"'aeroapi_cache_ttl_seconds','aeroapi_fail_cache_ttl_seconds',"
"'night_brightness','panel_color_order','position_source'].forEach(function(k){d[k]=parseInt(document.getElementById(k).value);});"
"['display_nearest_only','show_military','show_ga','display_border','show_flight_number_with_logo',"
"'show_aircraft_type','show_aircraft_registration','swap_aircraft_type_reg',"
"'display_flip','night_mode_enabled','show_weather'].forEach(function(k){d[k]=document.getElementById(k).checked;});"
"d.screen_facing=document.getElementById('screen_facing').value;"
"var vsel=document.querySelector('input[name=display_view]:checked');"
"d.display_view=vsel?parseInt(vsel.value):0;"
"d.tar1090_host=document.getElementById('tar1090_host').value;"
"var ma=document.getElementById('min_altitude_ft').value;d.min_altitude_ft=ma===''?-1:parseInt(ma);"
"var toMin=function(t){var p=(t||'00:00').split(':');return parseInt(p[0])*60+(parseInt(p[1])||0);};"
"d.night_start_minutes=toMin(document.getElementById('night_start_time').value);"
"d.night_end_minutes=toMin(document.getElementById('night_end_time').value);"
"var tzv=document.getElementById('tz_select').value;"
"d.timezone=tzv==='custom'?document.getElementById('timezone').value.trim():tzv;"
// Credentials are always posted: "***" = unchanged, empty = remove.
"['opensky_client_id','opensky_client_secret','aeroapi_key','adsblol_key'].forEach(function(k){"
"d[k]=document.getElementById(k).value;"
"});"
"var s=document.getElementById('st');s.textContent='Saving...';"
"fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(d)})"
".then(function(r){return r.json();})"
".then(function(j){s.textContent=j.ok?'Saved!':'Error: '+(j.error||'?');setTimeout(function(){s.textContent='';},3000);})"
".catch(function(){s.textContent='Network error';});"
"}"
"function rst(){"
"if(!confirm('Reset all settings to firmware defaults?'))return;"
"fetch('/api/config/reset',{method:'POST'})"
".then(function(){load();var s=document.getElementById('st');s.textContent='Reset!';setTimeout(function(){s.textContent='';},2000);});"
"}"
"function reboot(){"
"if(!confirm('Restart the ESP32 now?'))return;"
"var s=document.getElementById('st');s.textContent='Restarting…';"
"fetch('/api/restart',{method:'POST'}).catch(function(){});"
"setTimeout(function(){s.textContent='Reconnecting…';},1000);"
"setTimeout(function(){location.reload();},6000);"
"}"
"function wifiReset(){"
"if(!confirm('This will erase the saved WiFi credentials and restart the device as a setup hotspot (FlightWall-Setup).\\n\\nMake sure you are ready to connect to that network before continuing.'))return;"
"fetch('/api/wifi/reset',{method:'POST'}).catch(function(){});"
"document.getElementById('st').textContent='Credentials cleared — connect to FlightWall-Setup';"
"}"
"var otaT=null,otaLast=null;"
"function otaShow(d){"
"otaLast=d;var m=document.getElementById('ota_msg'),b=document.getElementById('ota_install'),c=document.getElementById('ota_check');"
"var u=document.getElementById('ota_url');if(document.activeElement!==u&&u.dataset.set!=='1'){u.value=d.url||'';u.dataset.set='1';}"
"if(d.auto!==undefined&&document.activeElement.id!=='ota_auto'&&document.activeElement.id!=='ota_int'&&document.activeElement.id!=='ota_when'&&!document.body.dataset.otaSet){"
"document.getElementById('ota_auto').value=d.auto;document.getElementById('ota_int').value=d.interval_h;document.getElementById('ota_when').value=d.when;document.body.dataset.otaSet='1';}"
"var t='Running build '+d.running_build+'. ';"
"if(!d.selftest)t+='SIGNATURE SELF-TEST FAILED: updates are disabled. ';"
"if(d.state==='checking')t+='Checking…';"
"else if(d.state==='downloading'&&d.progress_kind==='data')t+='Updating data files: '+d.progress_bytes+' of '+d.progress_total+' done…';"
"else if(d.state==='downloading')t+='Downloading '+(d.progress_total?Math.round(100*d.progress_bytes/d.progress_total):0)+'%…';"
"else if(d.state==='restarting')t+='Installed, restarting…';"
"else{t+=d.check_message+(d.checked?' ('+otaAgo(d.checked_ago_s)+' ago'+(d.check_auto?', automatic':'')+(d.check_unchanged?', nothing new':'')+')':'')+'.';"
"if(d.next_check_s!==undefined)t+=' Next automatic check in about '+otaAgo(d.next_check_s)+(d.check_failures?' (after '+d.check_failures+' failed '+(d.check_failures>1?'tries':'try')+')':'')+'.';}"
"if(d.last_result)t+=' Last install: '+d.last_result+(d.last_detail?' — '+d.last_detail:'')+'.';"
"if(d.note)t+=' '+d.note+'.';"
"if(d.auto_note)t+=' '+d.auto_note.charAt(0).toUpperCase()+d.auto_note.slice(1)+'.';"
"if(d.data&&d.data.notes&&d.data.notes.length)t+=' Not checked: '+d.data.notes.join('; ')+'.';"
"m.textContent=t;"
"var rp=document.getElementById('ota_rpt'),r=d.report;if(r){rp.textContent=r.enabled?('Status reports are on. This wall is '+r.device_id+'. '+r.status+(r.last_ok_ago_s!==undefined?' (last sent '+otaAgo(r.last_ok_ago_s)+' ago)':'')+(r.queued?', '+r.queued+' waiting':'')+'.'):('Status reports are off. This wall will call itself '+r.device_id+' when you set a key.');}"
"b.disabled=!d.can_install;b.textContent=d.available?'Install build '+d.available.build:'Install update';"
"var db=document.getElementById('ota_data');db.disabled=!d.can_install_data;"
"c.disabled=d.state!=='idle';"
"if(d.state!=='idle'&&!otaT)otaT=setInterval(otaPoll,1500);"
"if(d.state==='idle'&&otaT){clearInterval(otaT);otaT=null;}"
"if(d.state==='restarting'){setTimeout(function(){location.reload();},20000);}"
"}"
"function otaKeyPost(k){fetch('/api/ota',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({report_key:k})})"
".then(function(r){return r.json();}).then(function(j){if(!j.ok)alert(j.error);else{document.getElementById('ota_rkey').value='';otaPoll();}});}"
"function otaSaveKey(){var k=document.getElementById('ota_rkey').value.trim();if(!k){alert('Type the key first, or press Remove key.');return;}otaKeyPost(k);}"
"function otaRemoveKey(){if(confirm('Stop sending status reports and forget the key?'))otaKeyPost('');}"
"function otaAgo(s){if(s<90)return s+' s';if(s<5400)return Math.round(s/60)+' min';return (Math.round(s/360)/10)+' h';}"
"function otaSaveSettings(){var h=parseInt(document.getElementById('ota_int').value,10);"
"if(!(h>=1&&h<=168)){alert('Enter a number of hours from 1 to 168.');return;}"
"fetch('/api/ota',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({settings:{auto:parseInt(document.getElementById('ota_auto').value,10),interval_h:h,when:parseInt(document.getElementById('ota_when').value,10)}})})"
".then(function(r){return r.json();}).then(function(j){if(!j.ok)alert(j.error);else{document.body.dataset.otaSet='';otaPoll();}});}"
"function otaPoll(){fetch('/api/ota').then(function(r){return r.json();}).then(otaShow).catch(function(){});}"
"function otaDo(a){fetch('/api/ota',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({action:a})})"
".then(function(r){return r.json();}).then(function(j){if(!j.ok)alert(j.error||'Not possible right now');otaPoll();if(!otaT)otaT=setInterval(otaPoll,1500);});}"
"function otaInstall(){var a=otaLast&&otaLast.available;"
"if(!confirm('Install build '+(a?a.build:'?')+'? The wall restarts when the download finishes. If the new build cannot get online it rolls back by itself.'))return;otaDo('install');}"
"function otaInstallData(){var x=otaLast&&otaLast.data,n=x&&x.tables?x.tables.length:0,l=x?(x.logos_new||0)+(x.logos_changed||0):0;"
"if(!confirm('Update '+n+' data file(s) and '+l+' logo(s)? The wall keeps showing flights meanwhile; a table is briefly unavailable while it is replaced.'))return;otaDo('install_data');}"
"function otaSaveUrl(){var u=document.getElementById('ota_url').value.trim();"
"fetch('/api/ota',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({url:u})})"
".then(function(r){return r.json();}).then(function(j){if(!j.ok)alert(j.error);else otaPoll();});}"
"function poll(){"
"fetch('/api/log?cursor='+cur)"
".then(function(r){return r.json();})"
".then(function(d){"
"if(d.lines&&d.lines.length){"
"var ab=lb.scrollHeight-lb.scrollTop<=lb.clientHeight+8;"
"d.lines.forEach(function(l){"
"var v=document.createElement('div');v.className='ll lln';v.textContent=l;lb.appendChild(v);"
"tot++;if(tot>500)lb.removeChild(lb.firstChild);"
"});cur=d.cursor;"
"if(ab)lb.scrollTop=lb.scrollHeight;"
"document.getElementById('lc').textContent=tot+' lines';"
"}"
"}).catch(function(){}).finally(function(){setTimeout(poll,1000);});"
"}"
"function updateDisp(){renderDotMatrix(dispData);}"
// ── Poll /api/display every 3 s ────────────────────────────────────────────────
"function pollDisplay(){"
"fetch('/api/display')"
".then(function(r){return r.json();})"
".then(function(d){dispData=d;updateDisp();})"
".catch(function(){})"
".finally(function(){setTimeout(pollDisplay,3000);});"
"}"
"['text_color_r','text_color_g','text_color_b','display_brightness'].forEach(function(id){document.getElementById(id).addEventListener('input',updateDisp);});"
"['display_border','show_aircraft_type','show_aircraft_registration','swap_aircraft_type_reg','show_flight_number_with_logo'].forEach(function(id){document.getElementById(id).addEventListener('change',updateDisp);});"
"document.getElementById('screen_facing').addEventListener('change',updateDisp);"
"Array.prototype.forEach.call(document.querySelectorAll('input[name=display_view]'),"
"function(e){e.addEventListener('change',updateDisp);});"
// ── Canvas pixel preview ──────────────────────────────────────────────────────
"(function(){"
// GFX 5x7 font, chars 32-127, 5 bytes/char. bit0=top row, bit6=bottom row.
"var FH='000000000000005f00000007000700147f147f14242a7f2a12231308646236495620500008070300001c2241000041221c002a1c7f1c2a08083e080800807030000808080808000060600020100804023e5149453e00427f400072494949462141494d331814127f1027454545393c4a49493141211109073649494936464949291e0000140000004034000000081422411414141414004122140802015909063e415d594e7c1211127c7f494949363e414141227f4141413e7f494949417f090909013e414151737f0808087f00417f41002040413f017f081422417f404040407f021c027f7f0408107f3e4141413e7f090909063e4151215e7f09192946264949493203017f01033f4040403f1f2040201f3f4038403f631408146303047804036159494d43007f4141410204081020004141417f04020102044040404040000307080020545478407f284444383844444428384444287f385454541800087e090218a4a49c787f0804047800447d40002040403d007f1028440000417f40007c047804787c080404783844444438fc1824241818242418fc7c08040408485454542404043f44243c4040207c1c2040201c3c4030403c44281028444c9090907c4464544c4400083641000000770000004136080002010204023c2623263c';"
"var F=[];for(var i=0;i<FH.length;i+=2)F.push(parseInt(FH.substr(i,2),16));"
// 8-direction arrows (7 rows each); bit6=leftmost pixel
"var AR=[[0x08,0x1C,0x2A,0x08,0x08,0x08,0x00],[0x07,0x03,0x05,0x08,0x10,0x20,0x00],"
"[0x00,0x04,0x02,0x7F,0x02,0x04,0x00],[0x20,0x10,0x08,0x05,0x03,0x07,0x00],"
"[0x08,0x08,0x08,0x2A,0x1C,0x08,0x00],[0x02,0x04,0x08,0x50,0x60,0x70,0x00],"
"[0x00,0x10,0x20,0x7F,0x20,0x10,0x00],[0x70,0x60,0x50,0x08,0x04,0x02,0x00]];"
// Updated airplane icon: 32 rows encoded as 32-bit masks (bit31=col0)
"var PL=[0x00018000,0x00018000,0x0003C000,0x0003C000,0x0003C000,0x0003C000,0x0003C000,0x0003C000,"
"0x0003C000,0x0003C000,0x0003C000,0x0003C000,0x000FF000,0x001FF800,0x003FFC00,0x00FFFF00,"
"0x01FFFF80,0x03FFFFC0,0x07FFFFE0,0x1FFFFFF8,0x3FF3CFFC,0x7F83C3FE,0xFE03C07F,0xF003C01E,"
"0x4003C003,0x0003C000,0x0003C000,0x000FF000,0x003FF800,0x003EFC00,0x00781E00,0x00200400];"
// Pixel buffer + per-pixel colour.  setCol() sets current colour; px() marks a
// pixel lit with that colour.  flush() draws each lit pixel as a coloured '*'
// character on the canvas — ASCII-art look with correct per-element colours.
"var BUF=new Uint8Array(128*64),CR=new Uint8Array(128*64),CG=new Uint8Array(128*64),CB=new Uint8Array(128*64);"
"var _r=255,_g=255,_b=255;"
"function setCol(r,g,b){_r=r;_g=g;_b=b;}"
"function px(x,y){if(x<0||x>=128||y<0||y>=64)return;var i=y*128+x;BUF[i]=1;CR[i]=_r;CG[i]=_g;CB[i]=_b;}"
"function dc(x,y,c,s){"
"  if(c<32||c>127)return;"
"  var idx=(c-32)*5;"
"  for(var col=0;col<5;col++){"
"    var b=F[idx+col];"
"    for(var row=0;row<7;row++)"
"      if((b>>row)&1)"
"        for(var sy=0;sy<s;sy++)for(var sx=0;sx<s;sx++)px(x+col*s+sx,y+row*s+sy);"
"  }"
"}"
"function ds(x,y,str,s){for(var i=0;i<str.length;i++){dc(x,y,str.charCodeAt(i),s);x+=6*s;}}"
"function df(x,y,str,mW,s){"
"  var cw=s>=2?12:6;"
"  if(str.length*cw>mW&&s>1){s=1;cw=6;}"
"  var mx=Math.floor(mW/cw);"
"  ds(x,y,str.length>mx?str.substring(0,mx):str,s);"
"}"
"function da(x,y,si){"
"  for(var r=0;r<7;r++){var b=AR[si][r];for(var c=0;c<7;c++)if((b>>(6-c))&1)px(x+c,y+r);}"
"}"
// Mirrors aircraftLabel() in NeoMatrixDisplay.cpp: full name when it fits in
// m characters, else the short one rather than a clipped long one.
"function acft(d,m){"
"  var f=d.aircraft_name_full||'',s=d.aircraft_name||'';"
"  if(f&&f.length<=m)return f;"
"  if(s)return s;"
"  return f;"
"}"
"function bsec(deg){"
"  var cd={N:0,NNE:22.5,NE:45,ENE:67.5,E:90,ESE:112.5,SE:135,SSE:157.5,"
"          S:180,SSW:202.5,SW:225,WSW:247.5,W:270,WNW:292.5,NW:315,NNW:337.5};"
"  var fc=document.getElementById('screen_facing').value||'N';"
"  var rel=((deg-(cd[fc]||0))%360+360)%360;"
"  return Math.round(rel/45)%8;"
"}"
"function renderDotMatrix(d){"
"  var el=document.getElementById('dmp');if(!el)return;"
"  BUF.fill(0);"
// Build innerHTML: unlit = space, lit = <span style="color:rgb(...)">*</span>.
// Same-colour runs are merged into one span.
// The pre is rendered at 12px then CSS zoom:0.333 shrinks it to ~4px apparent,
// bypassing the browser minimum-font-size that plagued smaller font-size values.
"  function flush(){var h='';for(var ry=0;ry<64;ry++){for(var rx=0;rx<128;){if(!BUF[ry*128+rx]){h+=' ';rx++;}else{var i=ry*128+rx,r=CR[i],g=CG[i],b=CB[i],x0=rx;while(rx<128&&BUF[ry*128+rx]&&CR[ry*128+rx]===r&&CG[ry*128+rx]===g&&CB[ry*128+rx]===b)rx++;h+='<span style=\"color:rgb('+r+','+g+','+b+')\">'+(new Array(rx-x0+1).join('*'))+'</span>';}}if(ry<63)h+='\\n';}el.innerHTML=h;}"
"  if(!d||!d.active){flush();return;}"
"  var kI=2,tX=35,tY=3,tW=91,rE=126;"
"  var vSel=document.querySelector('input[name=display_view]:checked');"
"  var rdbl=vSel&&vSel.value==='1';"
// The preview mirrors the card layouts pixel for pixel, but /api/display sends
// only the current card — it has no list to plot — so the radar says so rather
// than showing a card the panel is not displaying.
"  if(vSel&&vSel.value==='2'){el.innerHTML='<span style=\"color:#8b949e\">Radar view \\u2014 shown on the panel; no preview here.</span>';return;}"
"  var cr=parseInt(document.getElementById('text_color_r').value)||255;"
"  var cg=parseInt(document.getElementById('text_color_g').value)||255;"
"  var cb=parseInt(document.getElementById('text_color_b').value)||255;"
// Border in white, matching the real display
"  if(document.getElementById('display_border').checked){"
"    setCol(255,255,255);"
"    for(var bx=0;bx<128;bx++){px(bx,0);px(bx,63);}"
"    for(var by=1;by<63;by++){px(0,by);px(127,by);}"
"  }"
// Logo / airplane icon.  Detailed: centred against the 41px top block (tY+4=7).
// Readable: flush with the content top, with the text rows centred against it.
"  var iY=rdbl?tY:7;"
"  if(d.has_logo&&d.logo_hex&&d.logo_hex.length>=4096){"
// Decode RGB565 pixels to RGB888 for canvas.  The logo .bin files contain
// standard RGB565 (R in bits 15:11, G in bits 10:5, B in bits 4:0).
// NeoMatrixDisplay::drawLogo swaps R↔B to produce the BGR565 the HUB75
// panel driver expects; for the canvas we just decode standard RGB565 directly.
"    for(var pi=0;pi<1024;pi++){"
"      var v=parseInt(d.logo_hex.substr(pi*4,4),16);"
"      if(v===0xF81F)continue;"  // kTransparentRGB565 = magenta, skip
"      var r5=(v>>11)&0x1F,g6=(v>>5)&0x3F,b5=v&0x1F;"
"      setCol((r5<<3)|(r5>>2),(g6<<2)|(g6>>4),(b5<<3)|(b5>>2));"
"      px(kI+(pi%32),iY+Math.floor(pi/32));"
"    }"
"  }else{"
// Airplane fallback: same blue as NeoMatrixDisplay color565(0,100,255)
"    setCol(0,100,255);"
"    for(var pr=0;pr<32;pr++){var pv=PL[pr]||0;for(var pc=0;pc<32;pc++)if((pv>>>(31-pc))&1)px(kI+pc,iY+pr);}"
"  }"
// Text lines in configured colour
"  setCol(cr,cg,cb);"
// ── Readable view: 3 rows beside the logo, 2 airport rows, 1 telemetry row ──
// Offsets mirror kRead*OffsetY in NeoMatrixDisplay.cpp.
"  if(rdbl){"
"    var rC=Math.floor(tW/6);"
"    var tr=function(s,m){return s.length<=m?s:(m<=3?s.substring(0,m):s.substring(0,m-3)+'...');};"
"    ds(tX,tY+3,tr(d.airline_name||'',rC),1);"
"    ds(tX,tY+12,tr(d.ident_iata||d.ident||'',rC),1);"
"    ds(tX,tY+21,tr(acft(d,rC),rC),1);"
// Airport rows: indented past a 7px arrow drawn on the destination row only
"    var aX=kI+7+2,aC=Math.floor((128-kI-aX)/6);"
"    if(!(d.origin_name||d.origin||d.dest_name||d.dest)){ds(kI,tY+33,d.category||'',1);}"
"    ds(aX,tY+33,tr(d.origin_name||d.origin||'',aC),1);"
"    if(d.dest_name||d.dest){da(kI,tY+42,2);ds(aX,tY+42,tr(d.dest_name||d.dest||'',aC),1);}"
// Single telemetry row: altitude/speed left, arrow + distance sharing the right
"    var rf=Math.round(d.altitude_ft||0),rs='';"
"    if(rf>=1000){var rr=rf%1000;rs=Math.floor(rf/1000)+','+(rr<100?'0':'')+(rr<10?'0':'')+rr+'ft';}else rs=rf+'ft';"
"    var rt=rs+' '+Math.round(d.speed_kt||0)+'kt';"
"    var rd=Math.round(d.distance_mi||0)+'mi',cur=rE,lim=kI+rt.length*6+2;"
"    setCol(100,100,100);"
"    if(cur-rd.length*6>=lim){cur-=rd.length*6;ds(cur,tY+51,rd,1);cur-=2;}"
"    if(cur-7>=lim){cur-=7;da(cur,tY+51,bsec(d.bearing_deg||0));}"
"    setCol(cr,cg,cb);"
"    ds(kI,tY+51,tr(rt,Math.floor(124/6)),1);"
"    flush();return;"
"  }"
// Line 1: airline name or flight ident
"  var fnl=document.getElementById('show_flight_number_with_logo').checked;"
"  df(tX,tY,(fnl&&d.has_logo)?(d.ident_iata||d.ident||''):(d.airline_name||d.ident||''),tW,1);"
// Line 2: route (size-2 if fits)
"  df(tX,tY+9,(d.origin||d.dest)?(d.origin||'')+'-'+(d.dest||''):(d.category||''),tW,2);"
// Lines 3/3b: aircraft type and registration
"  var sT=document.getElementById('show_aircraft_type').checked;"
"  var sR=document.getElementById('show_aircraft_registration').checked;"
"  var sw=document.getElementById('swap_aircraft_type_reg').checked;"
"  var ac=acft(d,Math.floor(tW/6)),rg=d.registration||'';"
"  var l3='',l3b='';"
"  if(sT&&sR){l3=sw?rg:ac;l3b=sw?ac:rg;}else if(sT){l3=ac;}else if(sR){l3=rg;}"
"  if(l3.length)df(tX,tY+25,l3,tW,1);"
"  if(l3b.length)df(tX,tY+34,l3b,tW,1);"
// Line 4: altitude  speed [arrow in grey, matching NeoMatrixDisplay]
"  var af=Math.round(d.altitude_ft||0),as2='';"
"  if(af>=1000){var rm=af%1000;as2=Math.floor(af/1000)+','+(rm<100?'0':'')+(rm<10?'0':'')+rm+'ft';}else as2=af+'ft';"
"  var l4=as2+'  '+Math.round(d.speed_kt||0)+'kts';"
"  var sec=bsec(d.bearing_deg||0);"
"  setCol(cr,cg,cb);"
"  ds(kI,tY+43,l4.length*6>120?l4.substring(0,20):l4,1);"
"  setCol(100,100,100);"  // grey for arrow
"  da(rE-7,tY+43,sec);"
// Line 5: heading  vspeed [distance in grey, right-aligned]
"  setCol(cr,cg,cb);"
"  var vs2=Math.round(d.vspeed_fpm||0);"
"  var l5=Math.round(d.heading_deg||0)+'*  '+(vs2>=0?'+':'')+vs2+'fpm';"
"  var ds2s=Math.round(d.distance_mi||0)+'mi';"
"  var l5mW=124-ds2s.length*6;"
"  ds(kI,tY+51,l5.length*6>l5mW?l5.substring(0,Math.floor(l5mW/6)):l5,1);"
"  setCol(100,100,100);"  // grey for distance
"  ds(rE-ds2s.length*6,tY+51,ds2s,1);"
"  flush();"
"}"
"window.renderDotMatrix=renderDotMatrix;"
"})();"
"load();poll();pollDisplay();otaPoll();"
"</script>"
"</body>"
"</html>";

const size_t kHtmlPageLen = sizeof(kHtmlPage) - 1;  // exclude null terminator
