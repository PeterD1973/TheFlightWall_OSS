/*
Purpose: Firmware entry point for ESP32.
Responsibilities:
- Initialize serial, connect to Wi‑Fi, and construct fetchers and display.
- Periodically fetch state vectors (OpenSky), enrich flights (AeroAPI), and render.
Configuration: UserConfiguration (location/filters/colors), TimingConfiguration (intervals),
               WiFiConfiguration (SSID/password), HardwareConfiguration (display specs).
*/
#include <vector>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "config/WiFiConfiguration.h"
#include "adapters/OpenSkyFetcher.h"
#include "adapters/AdsbLolFetcher.h"
#include "adapters/FlightRadar24Fetcher.h"
#include "adapters/InternetStateFetcher.h"
#include "adapters/Tar1090Fetcher.h"
#include "adapters/FallbackStateVectorFetcher.h"
#include "adapters/AeroAPIFetcher.h"
#include "adapters/AdsbdbFetcher.h"
#include "adapters/HexDbFetcher.h"
#include "adapters/FallbackFlightFetcher.h"
#include "adapters/LocalLogoStore.h"
#include "adapters/AirportNameStore.h"
#include "adapters/AirlineNameStore.h"
#include "adapters/AircraftTypeStore.h"
#include "adapters/IataCodeStore.h"
#include "adapters/OwnerStore.h"
#include "adapters/MetarFetcher.h"
#include "core/FlightDataFetcher.h"
#include "utils/TlsHealth.h"
#include "core/FlightFilter.h"
#include "adapters/NeoMatrixDisplay.h"
#include "utils/HttpJson.h"
#include "utils/TelnetLogger.h"
#include "utils/WebConfig.h"
#include "utils/WifiProvisioner.h"
#include "config/RuntimeConfig.h"
#include "core/FirmwareUpdater.h"
#include "core/OtaUpdater.h"
#include "utils/ProvingWindow.h"

// The Arduino loop task gets 8 KB of stack by default, and the deepest path through it is the
// enrichment chain (FlightDataFetcher -> FallbackFlightFetcher x2 -> AdsbdbFetcher -> HttpJson ->
// TLS handshake), which needs about 8.1 KB: with OpenSky as the route source it overflowed the
// stack canary on the first adsbdb lookup (a TLS ECDH handshake alone is ~4 KB).  The extra
// stack comes out of the heap at boot, before it fragments.
SET_LOOP_TASK_STACK_SIZE(12 * 1024);

// One HTTPS client shared by adsb.lol, adsbdb and hexdb.io, so
// only a single TLS session (~40 KB of mbedTLS buffers) is ever live on this path.
static HttpJson                   g_http;
static OpenSkyFetcher             g_openSky;
static AdsbLolFetcher             g_adsbLol(g_http);
static FlightRadar24Fetcher       g_flightRadar24(g_http);
static Tar1090Fetcher             g_tar1090;
// Positions: local tar1090 first, else the internet source chosen in the config
// (adsb.lol, OpenSky or, opt-in, Flightradar24 — see InternetStateFetcher).
static InternetStateFetcher       g_internetState(g_openSky, g_adsbLol, g_flightRadar24);
static FallbackStateVectorFetcher g_stateFetcher(&g_tar1090, &g_internetState);
static HexDbFetcher               g_hexDb(g_http);
static AirportNameStore           g_airportNames;
static AdsbdbFetcher              g_adsbdb(g_http, g_hexDb, &g_airportNames);
static AeroAPIFetcher             g_aeroApi;
static IataCodeStore              g_iataCodes;
static OwnerStore                 g_owners;
// Chain: adsbdb (hexdb for its gaps) → AeroAPI (if key set).  Each closes its HTTPS session
// when it is done with it, since two live sessions at once do not fit in the heap: g_http (adsbdb
// and hexdb) before AeroAPI opens its own, and AeroAPI's after it, before the next flight's adsbdb
// lookup.  (OpenSky's flights endpoint is not a route source: it is updated by a nightly batch,
// so it only knows yesterday's flights.)
static FallbackFlightFetcher      g_flightFetcher(&g_adsbdb, &g_aeroApi,
                                                  []() { g_http.close(); },
                                                  []() { g_aeroApi.close(); });
static LocalLogoStore             g_logoStore;
static AirlineNameStore           g_airlineNames;
static AircraftTypeStore          g_aircraftTypes;
static MetarFetcher               g_metar(g_http);
static FlightDataFetcher         *g_fetcher = nullptr;
static NeoMatrixDisplay g_display;

static unsigned long g_lastFetchMs = 0;
static unsigned long g_lastDisplayMs = 0;
static std::vector<StateVector> g_states;
static std::vector<FlightInfo> g_flights;
static bool   g_wasNightSuppressed = false;  // tracks night-mode suppression for wake-up flush
static String g_wifiSsid;                   // active SSID  (NVS > compile-time)
static String g_wifiPass;                   // active password

// ── WiFi recovery tuning ─────────────────────────────────────────────────────
// Consecutive credential-shaped connect failures before the rescue portal is
// offered.  More than one, so a single glitch or an AP that is slow to come
// back after a power cut does not hijack a working display.
static constexpr uint32_t      kRescueAfterFailures = 3;
// How long the rescue portal stays up before handing control back.  It must
// end: a display that stops showing flights because the router blinked would
// be a worse fault than the one being recovered from.
static constexpr unsigned long kRescuePortalMs      = 5UL * 60UL * 1000UL;
// Power cycles with no settled run in between that force setup mode.
static constexpr uint32_t      kRescueBootCount     = 3;
// Uptime after which a boot counts as settled rather than a power cycle.
static constexpr unsigned long kBootSettledMs       = 10UL * 1000UL;

static bool g_bootMarkedSettled = false;

// True for an over-the-air image the bootloader is still waiting to hear is healthy.  It
// stays pending, and is reverted on the next restart, until the device proves it can do
// its job (WiFi up AND a fetch answered) or the proving window runs out; see
// utils/ProvingWindow.h and core/FirmwareUpdater.h.  Always false for a cable-flashed build.
//
// The update-channel check (OtaUpdater::channelProved(), phase 4 of docs/OTA-PLAN.md) is a second
// proof, because the flight fetch is suppressed with the screen off at night and an image
// installed then would otherwise sit unproven until the deadline.
static bool g_unprovenImage = false;
// Set once the network services below have been started, so the rescue portal
// knows whether port 80 is already spoken for.
static bool g_networkServicesStarted = false;

// True when a failed connection looks like the saved credentials are wrong,
// rather than the network simply being unreachable.  WL_CONNECT_FAILED is the
// AP rejecting us; WL_NO_SSID_AVAIL is the configured network not being on the
// air at all.  A network that is merely down leaves the status at
// WL_DISCONNECTED or WL_IDLE_STATUS, which must NOT trigger the portal.
static bool credentialShapedFailure()
{
    const wl_status_t st = WiFi.status();
    return st == WL_CONNECT_FAILED || st == WL_NO_SSID_AVAIL;
}

// Offer the captive portal for a bounded window so wrong credentials can be
// corrected without a reflash.  Returns only if nothing was saved — a save
// restarts the device from inside run().
static void offerRescuePortal()
{
    Log.println("WiFi: credentials look wrong — opening rescue portal");
    g_display.displayMessage("WiFi setup");
    delay(800);

    // The captive portal needs port 80, which the config UI is already holding
    // whenever it managed to start before the network went bad.  Hand the port
    // over for the duration and take it back if the portal closes unsaved.
    const bool webConfigWasUp = g_networkServicesStarted;
    if (webConfigWasUp)
        g_webConfig.end();

    WifiProvisioner prov;
    prov.setStatusCallback([](const char *m) { g_display.displayMessage(m); });
    prov.run("FlightWall-Setup", kRescuePortalMs);

    if (webConfigWasUp)
        g_webConfig.begin(80);

    // Timed out.  Reset the counter rather than re-opening on every retry:
    // another run of failures has to accumulate before we interrupt again.
    WifiProvisioner::clearFailures();
    Log.println("WiFi: rescue portal closed — continuing without network");
    g_display.invalidate();
}

// Services that require a live network connection.  Started on the FIRST
// successful connection, wherever that happens: the boot-time connect in
// setup(), or a later recovery in ensureWiFi().  Keeping them here rather
// than inline in setup() is what stops a boot with no WiFi from leaving the
// web UI and the clock permanently unavailable until the next reboot.
static void startNetworkServicesOnce()
{
    if (g_networkServicesStarted)
        return;
    g_networkServicesStarted = true;

    // Synchronise to UTC wall-clock time for night-mode scheduling.
    // SNTP syncs in the background; night-mode reads time(nullptr) and
    // applies the configured time zone, so only UTC is needed here.
    configTime(0, 0, "pool.ntp.org", "time.nist.gov");
    Log.println("NTP sync started (pool.ntp.org)");
    // configTime() has just reset the process time zone to UTC; put the user's zone
    // (and its daylight saving rules) back.
    applyTimezone();

    g_webConfig.begin(80);  // start HTTP config + log UI

    // Run the web server on a dedicated FreeRTOS task pinned to the
    // application core (core 1, same as loop()).  Single-core scheduling
    // means no true parallelism — no data-race risk — but the web task
    // gets CPU during every blocking socket/HTTP operation in the main loop,
    // keeping the UI responsive throughout the AeroAPI fetch cycle.
    xTaskCreatePinnedToCore(
        [](void *) { for (;;) { g_webConfig.loop(); delay(5); } },
        "webcfg",
        8192,       // stack: HTML send + ArduinoJson + log build
        nullptr,
        1,          // same priority as loop()
        nullptr,
        APP_CPU_NUM // core 1
    );
}

void setup()
{
    Serial.begin(115200);
    delay(200);

    // Identify the image first: if it crashes later, this line says which build it was.
    g_unprovenImage = FirmwareUpdater::awaitingValidation();
    Serial.printf("[boot] build %u (%s) %s, partition %s, image %s, reset: %s\n",
                  FirmwareUpdater::runningBuild(), FirmwareUpdater::runningVersion(),
                  FirmwareUpdater::buildTarget(), FirmwareUpdater::runningPartition(),
                  FirmwareUpdater::imageState(), FirmwareUpdater::resetReason());

    // Load config first so g_config is fully populated before any component reads it.
    // initialize() calls setBrightness8(g_config.display_brightness) — must be non-zero.
    loadConfig();
    OtaUpdater::begin(
        g_http, [](const char *m) { g_display.displayMessage(String(m)); },
        // A lookup table's file was just replaced: its store re-reads the header.
        [](const char *table) {
            const String t = table;
            if (t == "airports.bin")      g_airportNames.initialize();
            else if (t == "iata.bin")     g_iataCodes.initialize();
            else if (t == "airlines.bin") g_airlineNames.initialize();
            else if (t == "aircraft.bin") g_aircraftTypes.initialize();
            else if (t == "owners.bin")   g_owners.initialize();
        });
    // The install window ("when quiet") asks these two questions, on the loop task only.
    OtaUpdater::setViewerProbes([]() { return isNightActive(); },
                                []() { return !noFlightsVisible(g_flights); });
    applyTimezone();      // local time (clock screen, night mode, log timestamps) follows the saved zone

    g_display.initialize();
    g_display.displayMessage(String("FlightWall"));

    // Mount LittleFS for local logo storage. Failure is non-fatal.
    g_logoStore.initialize();

    // Airport name table lives in the same filesystem — must come after the
    // mount above.  Failure is non-fatal: names fall back to IATA / ICAO codes.
    g_airportNames.initialize();

    // Airline and aircraft-type name tables, same filesystem.  Failure is non-fatal: an
    // airline keeps the name its route lookup gave it, and a type shows its ICAO code.
    g_airlineNames.initialize();
    g_aircraftTypes.initialize();

    // ICAO→IATA table, same filesystem again.  Only the OpenSky route source
    // needs it; failure is non-fatal and leaves ICAO codes on display.
    g_iataCodes.initialize();

    // Aircraft owner table, same filesystem again.  Generated per user from the
    // celebplanes.com API, so its absence is normal: owners are simply not shown.
    g_owners.initialize();

    // Rapid power-cycle escape hatch.  When saved credentials are wrong the web
    // UI is unreachable, so there is no software route back in; cycling the
    // power three times without letting the device settle forces setup mode.
    bool forceProvisioning = false;
    // Remembered across clearCredentials() so the portal can offer the previous
    // network back — the usual reason to be here is a password typo, not a
    // network the user has never seen before.
    String rescueSsid, rescuePass;
    if (WifiProvisioner::noteBoot() >= kRescueBootCount)
    {
        Log.println("WiFi: repeated power cycles — forcing setup mode");
        WifiProvisioner::loadCredentials(rescueSsid, rescuePass);
        // Also resets the boot counter: it shares the namespace that
        // clearCredentials() wipes, so the hatch disarms itself here.  That
        // matters because the forced portal below never returns to loop(),
        // where the counter is otherwise cleared.
        WifiProvisioner::clearCredentials();
        forceProvisioning = true;
        g_display.displayMessage("WiFi reset");
        delay(1200);
    }

    // Resolve WiFi credentials: NVS-saved (provisioner) overrides compile-time constants.
    // If neither has an SSID, launch the captive-portal AP so the user can configure.
    g_wifiSsid = String(WiFiConfiguration::WIFI_SSID);
    g_wifiPass = String(WiFiConfiguration::WIFI_PASSWORD);
    {
        String savedSsid, savedPass;
        if (WifiProvisioner::loadCredentials(savedSsid, savedPass))
        {
            g_wifiSsid = savedSsid;
            g_wifiPass = savedPass;
        }
    }
    // forceProvisioning matters on its own: clearCredentials() only wipes NVS,
    // so a build with a compile-time SSID would otherwise fall straight back to
    // it and the escape hatch would achieve nothing.
    if (g_wifiSsid.length() == 0 || forceProvisioning)
    {
        g_display.displayMessage("WiFi Setup");
        delay(800);
        WifiProvisioner provisioner;
        provisioner.setStatusCallback([](const char *m) { g_display.displayMessage(m); });
        if (rescueSsid.length() > 0)
            provisioner.setPrefill(rescueSsid, rescuePass);
        // No timeout: on first boot there is nothing to carry on to.
        provisioner.run("FlightWall-Setup");
        // run() calls ESP.restart() — execution never reaches here
    }

    if (g_wifiSsid.length() > 0)
    {
        WiFi.mode(WIFI_STA);
        // The core defaults to modem power-save, which lets the radio sleep between the
        // access point's beacons.  On this mains-powered wall that saves nothing, and
        // a link has been seen reporting "connected" at -34 dBm while carrying no traffic
        // and not answering ping.  The setting is kept across reconnects.
        WiFi.setSleep(false);
        g_display.displayMessage(String("WiFi: ") + g_wifiSsid);
        WiFi.begin(g_wifiSsid.c_str(), g_wifiPass.c_str());
        Log.print("Connecting to WiFi");
        int attempts = 0;
        while (WiFi.status() != WL_CONNECTED && attempts < 100)
        {
            delay(200);
            Log.print(".");
            attempts++;
        }
        Log.println();
        if (WiFi.status() == WL_CONNECTED)
        {
            Log.printf("WiFi connected: %s\n", WiFi.localIP().toString().c_str());
            WifiProvisioner::clearFailures();

            startNetworkServicesOnce();

            g_display.displayMessage(String("WiFi OK ") + WiFi.localIP().toString());
            delay(1000);
            g_display.displayMessage(String("Web: ") + WiFi.localIP().toString());
            delay(1500);
            g_display.showLoading();
        }
        else
        {
            Log.println("WiFi not connected; proceeding without network");
            Log.println("Web UI and NTP will start automatically once WiFi connects");
            g_display.displayMessage(String("WiFi FAIL"));

            if (credentialShapedFailure() &&
                WifiProvisioner::recordFailure() >= kRescueAfterFailures)
                offerRescuePortal();
        }
    }

    // adsbdb.com is always the primary enrichment source (free, no key required),
    // with hexdb.io filling whatever fields it lacks.  AeroAPI is used only as a
    // fallback when neither has a route for a callsign, and only when a key has
    // been saved via the web config UI.
    Log.printf("Flight enrichment: adsbdb.com primary (hexdb.io fills gaps)%s\n",
               strlen(g_config.aeroapi_key) > 0 ? " + AeroAPI fallback" : "");
    g_fetcher = new FlightDataFetcher(&g_stateFetcher, &g_flightFetcher, g_http,
                                      &g_logoStore, &g_airportNames, &g_owners,
                                      &g_airlineNames, &g_aircraftTypes);
    g_fetcher->setIataCodes(&g_iataCodes);

    // Force the first fetch to fire on the very first loop() iteration rather
    // than waiting a full FETCH_INTERVAL_SECONDS from boot.
    // Unsigned wraparound is intentional — now - g_lastFetchMs will equal
    // exactly FETCH_INTERVAL_SECONDS * 1000 on the first call.
    g_lastFetchMs = millis() -
        (unsigned long)(g_config.fetch_interval_seconds * 1000UL);
}

// Reconnect WiFi if the connection has dropped.
// Returns true when connected (either was already up or just recovered).
static bool ensureWiFi()
{
    if (WiFi.status() == WL_CONNECTED)
        return true;

    if (g_wifiSsid.length() == 0)
        return false;

    Log.println("WiFi lost — reconnecting...");
    g_display.displayMessage("WiFi...");

    WiFi.disconnect(true);
    delay(200);
    WiFi.setSleep(false);        // disconnect(true) powers the radio down; see setup()
    WiFi.begin(g_wifiSsid.c_str(), g_wifiPass.c_str());

    for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; ++i)
        delay(500);

    if (WiFi.status() == WL_CONNECTED)
    {
        Log.printf("WiFi reconnected: %s\n", WiFi.localIP().toString().c_str());
        WifiProvisioner::clearFailures();
        g_display.displayMessage("WiFi OK");
        delay(1000);

        // If the boot-time connect failed, this is the first connection the
        // device has had, so the web UI and NTP still need starting.  Show the
        // address, since this is the user's only chance to see where it lives.
        if (!g_networkServicesStarted)
        {
            startNetworkServicesOnce();
            g_display.displayMessage(String("Web: ") + WiFi.localIP().toString());
            delay(1500);
        }

        g_display.invalidate();
        return true;
    }

    Log.println("WiFi reconnect failed");
    g_display.displayMessage("WiFi FAIL");

    // Same classification as at boot.  This is where a device that was
    // reconfigured onto a different network, or had its password changed,
    // gets its chance to be put right without a reflash.
    if (credentialShapedFailure() &&
        WifiProvisioner::recordFailure() >= kRescueAfterFailures)
        offerRescuePortal();

    return false;
}

void loop()
{
    // Once this boot has run long enough to be deliberate, clear the
    // power-cycle counter so only genuinely rapid cycles reach the threshold.
    if (!g_bootMarkedSettled && millis() >= kBootSettledMs)
    {
        g_bootMarkedSettled = true;
        WifiProvisioner::markBootStable();
    }

    // An unproven over-the-air image that has run out of time restarts into the previous one.
    // Does not return unless there is nothing to go back to.
    if (unprovenImageExpired(g_unprovenImage, WiFi.status() == WL_CONNECTED, (uint32_t)millis()))
        FirmwareUpdater::rollBack();

    // A check or install asked for from the config page.  Blocks while it runs.
    OtaUpdater::service();

    // The other proof a new image can give: it fetched a signature-verified manifest from the
    // update host, so its network path works end to end.  The flight fetch below is suppressed
    // with the screen off at night, and an image installed then would otherwise run out its
    // proving window and be reverted for nothing.
    if (g_unprovenImage && OtaUpdater::channelProved() && WiFi.status() == WL_CONNECTED)
    {
        Log.println("[ota] the new image reached the update host and verified its manifest: marked valid");
        FirmwareUpdater::markRunningImageValid();
        g_unprovenImage = false;
    }

    // Use the local interval when tar1090 was the active source last cycle,
    // and the (slower) API interval when OpenSky was used as fallback.
    const unsigned long intervalMs = g_stateFetcher.usedFallback()
        ? g_config.fetch_interval_seconds       * 1000UL
        : g_config.local_fetch_interval_seconds * 1000UL;
    const unsigned long now = millis();

    // Night-mode transition check — runs every loop() tick, independently of the
    // fetch timer.  When the device wakes from a screen-off night period, reset the
    // fetch timer so the very next timer check fires immediately rather than waiting
    // up to a full fetch_interval_seconds.
    const bool screenOffAtNight = isNightActive() && g_config.night_brightness == 0;
    if (screenOffAtNight && !g_wasNightSuppressed)
    {
        Log.println("Night mode — API calls suppressed (screen off)");
        g_wasNightSuppressed = true;
    }
    else if (!screenOffAtNight && g_wasNightSuppressed)
    {
        Log.println("Night mode ended — queuing immediate fetch");
        g_wasNightSuppressed = false;
        // Back-date the timer so the fetch block below fires this iteration
        g_lastFetchMs = now - intervalMs;
    }

    if (now - g_lastFetchMs >= intervalMs)
    {
        g_lastFetchMs = now;

        if (screenOffAtNight)
        {
            // Nothing to do — already logged the suppression above.
        }
        else if (!ensureWiFi())
        {
            Log.println("Skipping fetch — no WiFi");
        }
        else
        {
        size_t enriched = g_fetcher->fetchFlights(g_states, g_flights);
        g_display.invalidate();

        // The proof a new image owes the bootloader: it is on the network and a position
        // source answered.  (An empty sky still counts; only a failed fetch does not.)
        if (g_unprovenImage && g_fetcher->lastFetchSucceeded() && WiFi.status() == WL_CONNECTED)
        {
            FirmwareUpdater::markRunningImageValid();
            g_unprovenImage = false;
        }

        Log.printf("State vectors: %d\n", (int)g_states.size());
        Log.printf("Flights to display: %d\n", (int)enriched);

        for (const auto &s : g_states)
            Log.printf("  %s @ %.1fkm bearing %.1f\n",
                       s.callsign.c_str(), s.distance_km, s.bearing_deg);

        for (const auto &f : g_flights)
        {
            // The list now carries every aircraft in range, so the radar can
            // plot them.  The per-state-vector lines above already cover those;
            // the full dump is only for flights that will actually be described.
            if (!isDisplayable(f))
                continue;

            Log.println("=== FLIGHT INFO ===");
            Log.printf("Ident: %s\n", f.ident.c_str());
            Log.printf("Ident ICAO: %s\n", f.ident_icao.c_str());
            Log.printf("Ident IATA: %s\n", f.ident_iata.c_str());
            if (f.owner.length())
                Log.printf("Owner: %s\n", f.owner.c_str());
            Log.printf("Airline: %s\n", f.airline_display_name_full.c_str());
            Log.printf("Aircraft: %s\n",
                       (f.aircraft_display_name_short.length()
                           ? f.aircraft_display_name_short
                           : f.aircraft_code).c_str());
            if (f.aircraft_display_name_full.length())
                Log.printf("Aircraft (full): %s\n", f.aircraft_display_name_full.c_str());
            Log.printf("Operator Code: %s\n", f.operator_code.c_str());
            Log.printf("Operator ICAO: %s\n", f.operator_icao.c_str());
            Log.printf("Operator IATA: %s\n", f.operator_iata.c_str());

            String org = f.origin.code_iata.length() ? f.origin.code_iata : f.origin.code_icao;
            if (f.origin.code_iata.length() && f.origin.code_icao.length())
                org += " (" + f.origin.code_icao + ")";
            if (f.origin.name.length())
                org += " " + f.origin.name;
            Log.printf("Origin: %s\n", org.c_str());

            String dst = f.destination.code_iata.length() ? f.destination.code_iata : f.destination.code_icao;
            if (f.destination.code_iata.length() && f.destination.code_icao.length())
                dst += " (" + f.destination.code_icao + ")";
            if (f.destination.name.length())
                dst += " " + f.destination.name;
            Log.printf("Destination: %s\n", dst.c_str());

            Log.println("===================");
            Log.printf("Altitude: %.0f\n", f.baro_altitude);
            Log.printf("Speed: %.0f\n", f.velocity);
            Log.printf("Heading: %.0f\n", f.heading);
        }

        // stackLeft is the least stack the loop task has ever had spare, in bytes: it shows how
        // close the deepest path so far came to overflowing.
        // The first four figures count memory a TLS session cannot use.  heap8 is the 8-bit heap that
        // it can (see utils/TlsHealth.h): free, largest block, number of free blocks, lowest ever.
        const TlsHealth::Heap8 h8 = TlsHealth::heap8();
        // The low-water mark is the least free the heap has been since boot; it moves between log lines, so
        // say when it has, to tie a failure to the cycle that drained the heap.
        static uint32_t s_lastLow = UINT32_MAX;
        const bool newLow = h8.lowWater < s_lastLow;
        s_lastLow = h8.lowWater;
        Log.printf("Heap: free=%u maxAlloc=%u minFree=%u stackLeft=%u | heap8 free=%u largest=%u blocks=%u low=%u%s | flightCache=%u\n",
                   (unsigned)ESP.getFreeHeap(),
                   (unsigned)ESP.getMaxAllocHeap(),
                   (unsigned)ESP.getMinFreeHeap(),
                   (unsigned)uxTaskGetStackHighWaterMark(NULL),
                   (unsigned)h8.free, (unsigned)h8.largest, (unsigned)h8.blocks, (unsigned)h8.lowWater,
                   newLow ? " (new low)" : "",
                   (unsigned)(g_fetcher ? g_fetcher->cacheSize() : 0));
        } // else (ensureWiFi)
    }

    // Weather for the nearest airport, fetched only while there is nothing else to
    // look at: no flight is visible in the current view (see noFlightsVisible()), so
    // the wall would otherwise be blank, and the user has not turned the weather off
    // (the clock is shown instead).  Skipped with the screen off at night and when
    // there is no network, like the flight fetch above.
    if (g_config.show_weather && !screenOffAtNight && noFlightsVisible(g_flights) &&
        WiFi.status() == WL_CONNECTED && g_metar.due(millis()))
    {
        if (g_metar.update(millis()))
            g_display.setWeather(g_metar.latest());
    }

    // Update display once per second — the HUB75 DMA engine refreshes the panel
    // continuously from the framebuffer, so we only need to redraw when content changes.
    // Use a fresh millis() here: the fetch block above can take several seconds,
    // which would make the captured `now` stale and cause the display tick to be
    // skipped entirely on the cycle immediately following a long fetch.
    {
        const unsigned long displayNow = millis();
        if (displayNow - g_lastDisplayMs >= 1000UL)
        {
            g_lastDisplayMs = displayNow;
            g_display.displayFlights(g_flights);

            // Keep the web preview in sync with the card currently on screen.
            const size_t idx = g_display.currentFlightIndex();
            if (!g_flights.empty() && idx < g_flights.size())
                g_webConfig.setCurrentFlight(&g_flights[idx]);
            else
                g_webConfig.setCurrentFlight(nullptr);
        }
    }
    delay(10);
}