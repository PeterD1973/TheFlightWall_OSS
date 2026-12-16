/*
Purpose: WifiProvisioner — captive-portal AP for first-boot WiFi setup.
See WifiProvisioner.h for full usage notes.
*/
#include "utils/WifiProvisioner.h"
#include "config/RuntimeConfig.h"
#include "utils/LocalTime.h"
#include "utils/TelnetLogger.h"
#include <Preferences.h>
#include <vector>
#include <math.h>

static constexpr const char *kNS = "fw_wifi";

// ────────────────────────────────────────────────────────────────────────────
// Credential helpers
// ────────────────────────────────────────────────────────────────────────────

bool WifiProvisioner::hasCredentials()
{
    String s, p;
    return loadCredentials(s, p);
}

bool WifiProvisioner::loadCredentials(String &ssid, String &password)
{
    Preferences p;
    if (!p.begin(kNS, /*readOnly=*/true)) return false;
    if (!p.isKey("ssid"))                { p.end(); return false; }
    ssid     = p.getString("ssid", "");
    password = p.getString("pass", "");
    p.end();
    return ssid.length() > 0;
}

void WifiProvisioner::saveCredentials(const String &ssid, const String &password)
{
    Preferences p;
    if (!p.begin(kNS, /*readOnly=*/false)) return;
    p.putString("ssid", ssid);
    p.putString("pass", password);
    p.end();
}

void WifiProvisioner::clearCredentials()
{
    Preferences p;
    if (!p.begin(kNS, /*readOnly=*/false)) return;
    p.clear();
    p.end();
}

// ────────────────────────────────────────────────────────────────────────────
// Failure and boot counters
// ────────────────────────────────────────────────────────────────────────────

uint32_t WifiProvisioner::recordFailure()
{
    Preferences p;
    if (!p.begin(kNS, /*readOnly=*/false)) return 0;
    const uint32_t n = p.getUInt("failcnt", 0) + 1;
    p.putUInt("failcnt", n);
    p.end();
    return n;
}

void WifiProvisioner::clearFailures()
{
    Preferences p;
    if (!p.begin(kNS, /*readOnly=*/false)) return;
    if (p.getUInt("failcnt", 0) != 0)   // skip a pointless flash write
        p.putUInt("failcnt", 0);
    p.end();
}

uint32_t WifiProvisioner::noteBoot()
{
    Preferences p;
    if (!p.begin(kNS, /*readOnly=*/false)) return 0;
    const uint32_t n = p.getUInt("bootcnt", 0) + 1;
    p.putUInt("bootcnt", n);
    p.end();
    return n;
}

void WifiProvisioner::markBootStable()
{
    Preferences p;
    if (!p.begin(kNS, /*readOnly=*/false)) return;
    if (p.getUInt("bootcnt", 0) != 0)   // skip a pointless flash write
        p.putUInt("bootcnt", 0);
    p.end();
}

// ────────────────────────────────────────────────────────────────────────────
// HTTP helpers
// ────────────────────────────────────────────────────────────────────────────

void WifiProvisioner::sendHtml(WiFiClient &c, int code, const String &html)
{
    const char *reason = (code == 200) ? "OK" : "Bad Request";
    c.printf("HTTP/1.1 %d %s\r\n"
             "Content-Type: text/html; charset=utf-8\r\n"
             "Content-Length: %u\r\n"
             "Cache-Control: no-cache\r\n"
             "Connection: close\r\n\r\n",
             code, reason, (unsigned)html.length());
    // Send in 512-byte chunks
    const char *p = html.c_str();
    size_t      rem = html.length();
    while (rem > 0)
    {
        size_t chunk = rem < 512 ? rem : 512;
        c.write((const uint8_t *)p, chunk);
        p += chunk;
        rem -= chunk;
    }
}

void WifiProvisioner::sendRedirect(WiFiClient &c, const String &location)
{
    c.printf("HTTP/1.1 302 Found\r\nLocation: %s\r\n"
             "Content-Length: 0\r\nConnection: close\r\n\r\n",
             location.c_str());
}

// ────────────────────────────────────────────────────────────────────────────
// Form parsing
// ────────────────────────────────────────────────────────────────────────────

String WifiProvisioner::urlDecode(const String &s)
{
    String out;
    out.reserve(s.length());
    for (size_t i = 0; i < s.length(); ++i)
    {
        char c = s[i];
        if (c == '+')
        {
            out += ' ';
        }
        else if (c == '%' && i + 2 < s.length())
        {
            char hex[3] = { s[i + 1], s[i + 2], '\0' };
            out += (char)strtol(hex, nullptr, 16);
            i += 2;
        }
        else
        {
            out += c;
        }
    }
    return out;
}

String WifiProvisioner::formField(const String &body, const String &key)
{
    String k   = key + "=";
    int    pos = body.indexOf(k);
    if (pos < 0) return "";
    int start = pos + k.length();
    int end   = body.indexOf('&', start);
    return urlDecode(end < 0 ? body.substring(start)
                             : body.substring(start, end));
}

// ────────────────────────────────────────────────────────────────────────────
// HTML page builders
// ────────────────────────────────────────────────────────────────────────────

String WifiProvisioner::htmlAttr(const String &s)
{
    String out;
    out.reserve(s.length() + 8);
    for (int i = 0; i < (int)s.length(); ++i)
    {
        const char c = s[i];
        switch (c)
        {
            case '&': out += "&amp;";  break;
            case '"': out += "&quot;"; break;
            case '<': out += "&lt;";   break;
            case '>': out += "&gt;";   break;
            default:  out += c;        break;
        }
    }
    return out;
}

String WifiProvisioner::buildPage(const String &apName,
                                  const std::vector<String> &nets,
                                  const String &ssid,
                                  bool hasSavedPassword)
{
    String opts;
    for (const auto &n : nets)
        opts += "<option value=\"" + htmlAttr(n) + "\">";

    // Location is only offered back when g_config holds a real position — on a
    // genuine first boot the compile-time default is 0,0, and pre-filling that
    // would let the user submit a meaningless location without noticing.
    const bool haveLocation = !(g_config.center_lat  == 0.0 &&
                                g_config.center_lon == 0.0);
    char latBuf[24] = "", lonBuf[24] = "", radBuf[24];
    if (haveLocation)
    {
        snprintf(latBuf, sizeof(latBuf), "%.6g", g_config.center_lat);
        snprintf(lonBuf, sizeof(lonBuf), "%.6g", g_config.center_lon);
    }
    // Rounded to match the field's own step="1" — a fractional value would
    // be pre-filled and then rejected by the browser on submit.
    snprintf(radBuf, sizeof(radBuf), "%ld", lround(g_config.radius_km));

    // Time zone choices: the same table as the web UI.  A zone typed there that is not
    // in the table is kept as an extra, selected option so saving this form cannot lose it.
    String tzOptions;
    {
        bool matched = false;
        for (size_t i = 0; i < LocalTime::kPresetCount; ++i)
        {
            const bool sel = strcmp(LocalTime::kPresets[i].tz, g_config.timezone) == 0;
            matched = matched || sel;
            tzOptions += String("<option value=\"") + htmlAttr(LocalTime::kPresets[i].tz) + "\"" +
                         (sel ? " selected" : "") + ">" + htmlAttr(LocalTime::kPresets[i].label) + "</option>";
        }
        if (!matched && g_config.timezone[0])
            tzOptions += String("<option value=\"") + htmlAttr(g_config.timezone) +
                         "\" selected>" + htmlAttr(g_config.timezone) + "</option>";
    }

    return String(
        "<!DOCTYPE html><html><head>"
        "<meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>FlightWall Setup</title>"
        "<style>"
        "*{box-sizing:border-box;margin:0;padding:0}"
        "body{background:#0d1117;color:#c9d1d9;font:14px/1.6 sans-serif;"
             "display:flex;justify-content:center;padding:20px 16px}"
        ".card{background:#161b22;border:1px solid #30363d;border-radius:8px;"
              "padding:24px;width:100%;max-width:420px}"
        "h1{font-size:18px;margin-bottom:4px}"
        "p.sub{color:#8b949e;font-size:13px;margin-bottom:18px}"
        "h2{font-size:11px;color:#8b949e;text-transform:uppercase;"
            "letter-spacing:.06em;margin:18px 0 8px;"
            "border-bottom:1px solid #21262d;padding-bottom:3px}"
        ".f{margin-bottom:10px}"
        "label{display:block;font-size:11px;color:#8b949e;margin-bottom:3px}"
        "input{width:100%;background:#0d1117;border:1px solid #30363d;"
              "color:#c9d1d9;padding:7px 9px;border-radius:4px;font:inherit}"
        "input:focus{outline:1px solid #388bfd;border-color:#388bfd}"
        ".r2{display:grid;grid-template-columns:1fr 1fr;gap:10px}"
        "button{width:100%;background:#238636;color:#fff;border:none;"
               "padding:10px;border-radius:5px;font:inherit;font-size:14px;"
               "cursor:pointer;margin-top:18px}"
        "button:hover{background:#2ea043}"
        ".hint{font-size:11px;color:#484f58;text-align:center;margin-top:10px}"
        "</style></head>"
        "<body><div class=\"card\">"
        "<h1>&#9992; FlightWall Setup</h1>"
        "<p class=\"sub\">Enter your WiFi details to get started.</p>"
        "<form method=\"POST\" action=\"/save\">"
        "<h2>WiFi</h2>"
        "<div class=\"f\"><label>Network (SSID)</label>"
        "<input name=\"ssid\" list=\"nl\" required autocomplete=\"off\""
               " placeholder=\"Select or type your network name\""
               " value=\"" + htmlAttr(ssid) + "\">"
        "<datalist id=\"nl\">" + opts + "</datalist></div>"
        "<div class=\"f\"><label>Password</label>"
        "<input name=\"pass\" type=\"password\" autocomplete=\"new-password\""
               " placeholder=\"" + String(hasSavedPassword
                   ? "Leave blank to keep the saved password"
                   : "Leave blank for open networks") + "\"></div>"
        "<h2>Location</h2>"
        "<div class=\"r2\">"
        "<div class=\"f\"><label>Latitude</label>"
        "<input name=\"lat\" type=\"number\" step=\"any\" required placeholder=\"e.g. 51.5\""
               " value=\"" + String(latBuf) + "\"></div>"
        "<div class=\"f\"><label>Longitude</label>"
        "<input name=\"lon\" type=\"number\" step=\"any\" required placeholder=\"e.g. -0.12\""
               " value=\"" + String(lonBuf) + "\"></div>"
        "</div>"
        "<div class=\"f\"><label>Search radius (km)</label>"
        "<input name=\"radius\" type=\"number\" step=\"1\" min=\"1\""
               " value=\"" + String(radBuf) + "\"></div>"
        "<div class=\"f\"><label>Time zone</label>"
        "<select name=\"tz\">" + tzOptions + "</select></div>"
        "<button type=\"submit\">Save &amp; Connect &#8594;</button>"
        "</form>"
        "<p class=\"hint\">AP: " + apName + " &bull; 192.168.4.1</p>"
        "</div></body></html>"
    );
}

String WifiProvisioner::buildSavedPage(const String &ssid)
{
    return String(
        "<!DOCTYPE html><html><head>"
        "<meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>FlightWall &mdash; Saved</title>"
        "<style>"
        "*{box-sizing:border-box;margin:0;padding:0}"
        "body{background:#0d1117;color:#c9d1d9;font:14px/1.6 sans-serif;"
             "display:flex;justify-content:center;padding:40px 16px}"
        ".card{background:#161b22;border:1px solid #30363d;border-radius:8px;"
              "padding:32px 24px;width:100%;max-width:380px;text-align:center}"
        ".ok{color:#3fb950;font-size:40px;margin-bottom:12px}"
        "h1{font-size:17px;margin-bottom:10px}"
        "p{color:#8b949e;font-size:13px}"
        "</style></head>"
        "<body><div class=\"card\">"
        "<div class=\"ok\">&#10003;</div>"
        "<h1>Connecting to " + ssid + "</h1>"
        "<p>FlightWall is restarting and will join your network.<br><br>"
        "Reconnect your device to <strong>" + ssid + "</strong> "
        "then browse to the FlightWall IP for the live config panel.</p>"
        "</div></body></html>"
    );
}

// ────────────────────────────────────────────────────────────────────────────
// Main provisioning loop
// ────────────────────────────────────────────────────────────────────────────

bool WifiProvisioner::run(const String &apName, unsigned long timeoutMs)
{
    status("Scanning WiFi...");
    Log.println("WifiProvisioner: scanning for networks...");

    // Scan in STA mode before switching to AP (avoids mode-switch interference)
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    delay(100);

    int n = WiFi.scanNetworks(/*async=*/false, /*hidden=*/false);
    std::vector<String> nets;
    for (int i = 0; i < n && i < 20; ++i)
        nets.push_back(WiFi.SSID(i));
    WiFi.scanDelete();
    Log.printf("WifiProvisioner: found %d networks\n", n);

    // ── Start AP ──────────────────────────────────────────────────────────────
    WiFi.mode(WIFI_AP);
    WiFi.softAP(apName.c_str());
    delay(500);   // AP needs a moment to initialise

    IPAddress apIP = WiFi.softAPIP();
    Log.printf("WifiProvisioner: AP ready — SSID: \"%s\"  IP: %s\n",
               apName.c_str(), apIP.toString().c_str());

    // Show SSID then IP alternating on the display so the user can see both
    status(("AP: " + apName).c_str());

    // ── DNS: redirect every query to our IP (captive portal trick) ─────────────
    _dns.setErrorReplyCode(DNSReplyCode::NoError);
    _dns.start(53, "*", apIP);

    _server.begin();

    // Offer the existing network back so it can be edited or simply re-used.
    // setPrefill() wins when the caller has deliberately cleared NVS first.
    String fillSsid = _prefillSsid;
    String fillPass = _prefillPass;
    if (!_prefillSet)
        loadCredentials(fillSsid, fillPass);

    String page = buildPage(apName, nets, fillSsid, fillPass.length() > 0);

    // ── Service loop ──────────────────────────────────────────────────────────
    unsigned long lastStatusFlip = millis();
    bool          showIp         = false;

    // Signed comparison against the deadline so the loop still terminates
    // across a millis() rollover.
    const unsigned long deadline = timeoutMs ? millis() + timeoutMs : 0;

    for (;;)
    {
        if (deadline && (long)(millis() - deadline) >= 0)
        {
            Log.println("WifiProvisioner: portal timed out with nothing saved");
            status("Setup closed");
            _dns.stop();
            _server.stop();
            WiFi.softAPdisconnect(true);
            WiFi.mode(WIFI_STA);
            return false;
        }

        _dns.processNextRequest();

        // Alternate display between SSID and IP every 3 s
        if (millis() - lastStatusFlip >= 3000UL)
        {
            lastStatusFlip = millis();
            showIp = !showIp;
            status(showIp ? "192.168.4.1" : ("AP: " + apName).c_str());
        }

        WiFiClient client = _server.accept();
        if (!client) { delay(5); continue; }

        // ── Read request headers ──────────────────────────────────────────────
        String       raw;
        bool         headersRead = false;
        unsigned long t0         = millis();
        raw.reserve(512);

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
        if (!headersRead) { client.stop(); continue; }

        // ── Parse request line ────────────────────────────────────────────────
        int sp1 = raw.indexOf(' ');
        int sp2 = raw.indexOf(' ', sp1 + 1);
        if (sp1 < 0 || sp2 < 0) { client.stop(); continue; }

        String method   = raw.substring(0, sp1);
        String fullPath = raw.substring(sp1 + 1, sp2);
        String path     = fullPath;
        int    qp       = path.indexOf('?');
        if (qp >= 0) path = path.substring(0, qp);

        // ── Read POST body ────────────────────────────────────────────────────
        String body;
        if (method == "POST")
        {
            int clIdx = raw.indexOf("Content-Length: ");
            if (clIdx >= 0)
            {
                int clEnd   = raw.indexOf("\r\n", clIdx + 16);
                int bodyLen = raw.substring(clIdx + 16, clEnd).toInt();
                if (bodyLen > 0 && bodyLen < 4096)
                {
                    body.reserve(bodyLen + 1);
                    unsigned long bt = millis();
                    while ((int)body.length() < bodyLen && millis() - bt < 3000)
                    {
                        if (client.available()) body += (char)client.read();
                        else delay(1);
                    }
                }
            }
        }

        // ── Route ─────────────────────────────────────────────────────────────
        if (path == "/save" && method == "POST")
        {
            String ssid     = formField(body, "ssid");
            String pass     = formField(body, "pass");
            String latStr   = formField(body, "lat");
            String lonStr   = formField(body, "lon");
            String radStr   = formField(body, "radius");
            String tzStr    = formField(body, "tz");

            // A blank password means "keep the saved one", but only for the
            // network that password belongs to — picking a different SSID and
            // leaving it blank means an open network, not a recycled key.
            if (pass.length() == 0 && fillPass.length() > 0 && ssid == fillSsid)
            {
                pass = fillPass;
                Log.println("WifiProvisioner: re-using the saved password");
            }

            if (ssid.length() == 0)
            {
                sendHtml(client, 400,
                         "<h2>SSID is required. <a href=\"/\">Go back</a></h2>");
                client.flush();
                client.stop();
                continue;
            }

            // Persist WiFi credentials
            saveCredentials(ssid, pass);

            // Apply location / timezone directly into g_config and save
            if (latStr.length()) g_config.center_lat = latStr.toDouble();
            if (lonStr.length()) g_config.center_lon = lonStr.toDouble();
            if (radStr.length() && radStr.toFloat() > 0)
                g_config.radius_km = radStr.toDouble();
            // Only a zone from the table (or the one already saved) is accepted.
            if (tzStr.length())
            {
                bool known = (tzStr == g_config.timezone);
                for (size_t i = 0; !known && i < LocalTime::kPresetCount; ++i)
                    known = (tzStr == LocalTime::kPresets[i].tz);
                if (known && tzStr.length() < sizeof(g_config.timezone))
                {
                    strncpy(g_config.timezone, tzStr.c_str(), sizeof(g_config.timezone) - 1);
                    g_config.timezone[sizeof(g_config.timezone) - 1] = '\0';
                    applyTimezone();
                }
            }
            saveConfig();

            Log.printf("WifiProvisioner: credentials saved (SSID: \"%s\") — restarting\n",
                       ssid.c_str());
            status("Saved! Restarting...");

            sendHtml(client, 200, buildSavedPage(ssid));
            client.flush();
            client.stop();
            delay(500);

            _dns.stop();
            _server.stop();
            WiFi.softAPdisconnect(true);

            ESP.restart();
            // unreachable
        }
        else
        {
            // All other paths (including OS captive-portal probes) → setup page.
            // The OS sees a 200 (not the expected 204/connecttest) and pops up the
            // "Sign in to network" dialog, bringing the user straight to our form.
            sendHtml(client, 200, page);
        }

        client.flush();
        client.stop();
    }
}
