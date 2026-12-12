#pragma once

/*
Purpose: First-boot WiFi provisioning via a captive-portal access point.

When no WiFi credentials exist (neither compile-time nor NVS-saved) the device
broadcasts a "FlightWall-Setup" AP.  Any connected client is redirected to a
setup page where the user can:
  • Pick a nearby network and enter its password.
  • Enter latitude, longitude, search radius, and UTC offset.

On save the credentials and basic location config are persisted to NVS and the
device restarts into normal station mode.

Credentials are stored in NVS namespace "fw_wifi" (keys "ssid" / "pass"),
separate from the main config namespace so they survive a config reset.

Usage:
  // In setup(), before the normal WiFi connect block:
  String ssid, pass;
  if (!WifiProvisioner::loadCredentials(ssid, pass) &&
      strlen(WiFiConfiguration::WIFI_SSID) == 0)
  {
      WifiProvisioner prov;
      prov.setStatusCallback([](const char *m){ g_display.displayMessage(m); });
      prov.run("FlightWall-Setup");   // blocks; calls ESP.restart() on success
  }
*/

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiServer.h>
#include <DNSServer.h>
#include <vector>

class WifiProvisioner
{
public:
    // ── NVS credential helpers ────────────────────────────────────────────────

    /// Returns true if a non-empty SSID has been saved by a previous provisioning run.
    static bool    hasCredentials();

    /// Fills ssid/password from NVS.  Returns false if nothing is saved.
    static bool    loadCredentials(String &ssid, String &password);

    /// Persist credentials to NVS.
    static void    saveCredentials(const String &ssid, const String &password);

    /// Erase saved credentials (e.g. triggered by a "Forget WiFi" button).
    /// Clears the whole namespace, so the counters below are reset too.
    static void    clearCredentials();

    // ── Failure and boot counters ────────────────────────────────────────────
    // Both live in the credentials namespace, so they survive a config reset
    // and are wiped by clearCredentials().

    /// Record a connection attempt that failed in a way pointing at the saved
    /// credentials rather than at a network that is merely down.
    /// Returns the new consecutive-failure count.
    static uint32_t recordFailure();

    /// Reset the consecutive-failure count after a successful connection.
    static void     clearFailures();

    /// Count this boot and return the number of boots not yet followed by a
    /// settled run.  Rapid power cycles accumulate here; markBootStable()
    /// clears the count once a boot has run long enough to be deliberate.
    static uint32_t noteBoot();

    /// Mark the current boot as settled, clearing the power-cycle counter.
    static void     markBootStable();

    // ── Provisioning AP ──────────────────────────────────────────────────────

    /// Optional callback invoked with short status strings for the display.
    /// Must be a plain function pointer (no capture) so it can be stored cheaply.
    void setStatusCallback(void (*cb)(const char *)) { _onStatus = cb; }

    /// Offer this network on the setup form instead of reading NVS.
    /// For callers that have just cleared the saved credentials on purpose but
    /// still want to offer them back — the rescue path in main.cpp does this,
    /// since the usual reason to be there is a wrong password rather than a
    /// different network.  Without it, run() reads NVS.
    ///
    /// The SSID pre-fills the form; the password never does.  It is held only
    /// so that submitting the same SSID with the password field left blank
    /// re-uses it, which keeps it out of a page served over plain HTTP on an
    /// open AP.
    void setPrefill(const String &ssid, const String &password)
    {
        _prefillSsid = ssid;
        _prefillPass = password;
        _prefillSet  = true;
    }

    /// Start the captive-portal AP and block until the user saves credentials,
    /// at which point it calls ESP.restart() and does not return.
    ///
    /// timeoutMs > 0 bounds the wait: if nothing is saved in that time the AP
    /// and DNS server are torn down, the radio is returned to station mode and
    /// the call returns false, letting the caller carry on without a network.
    /// timeoutMs == 0 waits forever, which is what first-boot setup wants —
    /// there is nothing useful to carry on to.
    bool run(const String &apName = "FlightWall-Setup", unsigned long timeoutMs = 0);

private:
    WiFiServer _server{80};
    DNSServer  _dns;
    void (*_onStatus)(const char *) = nullptr;

    String _prefillSsid;
    String _prefillPass;
    bool   _prefillSet = false;

    void status(const char *msg) { if (_onStatus) _onStatus(msg); }

    // ssid pre-fills the network field and hasSavedPassword only selects the
    // password placeholder — the password itself is never put in the page.
    // The location fields are filled from g_config when it holds a real position.
    static String buildPage(const String &apName,
                            const std::vector<String> &nets,
                            const String &ssid,
                            bool hasSavedPassword);
    static String buildSavedPage(const String &ssid);

    static void   sendHtml(WiFiClient &c, int code, const String &html);
    static void   sendRedirect(WiFiClient &c, const String &location);
    static String formField(const String &body, const String &key);
    /// Escape a value for use inside a double-quoted HTML attribute.
    static String htmlAttr(const String &s);
    static String urlDecode(const String &s);
};
