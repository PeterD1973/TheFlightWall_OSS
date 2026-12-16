#pragma once

/*
Purpose: Mutable runtime copy of all user-configurable settings.
Initialized from the compile-time defaults in UserConfiguration.h /
TimingConfiguration.h on first boot.  Changes persist across reboots via
ESP32 NVS (Preferences library).

Usage:
  1. Call loadConfig() once in setup() after LittleFS / filesystem is ready.
  2. Read g_config.xxx anywhere instead of UserConfiguration::XXX.
  3. The web UI writes updated values, calls saveConfig(), and they take effect
     immediately since all render/fetch code reads g_config at call time.
*/

#include <Arduino.h>
#include <time.h>
#include "utils/PositionSource.h"

// Which flight-card layout NeoMatrixDisplay renders.  Stored as a uint8_t
// rather than a bool so a third view costs nothing in the config plumbing.
enum DisplayView : uint8_t
{
    DISPLAY_VIEW_DETAILED = 0,  // codes:  route IATA pair, ICAO type, registration
    DISPLAY_VIEW_READABLE = 1,  // names:  airline, aircraft type, airport names
    DISPLAY_VIEW_RADAR    = 2,  // scope:  every aircraft in range, plotted at once
};

// Order in which a HUB75 panel's three data lines are wired to its red, green
// and blue LEDs.  Most panels are RGB, but plenty are not, and a mismatch is
// invisible on white (R=G=B) while turning every other colour into something
// else — a BGR panel renders blue as orange.  NeoMatrixDisplay permutes every
// colour it emits to match, so a new panel is a config change, not a code one.
enum PanelColorOrder : uint8_t
{
    PANEL_COLOR_ORDER_RGB = 0,  // standard
    PANEL_COLOR_ORDER_RBG = 1,  // green and blue crossed
    PANEL_COLOR_ORDER_GRB = 2,
    PANEL_COLOR_ORDER_GBR = 3,
    PANEL_COLOR_ORDER_BRG = 4,
    PANEL_COLOR_ORDER_BGR = 5,  // red and blue crossed
};

struct RuntimeConfig
{
    // Location
    double   center_lat;
    double   center_lon;
    double   radius_km;

    // Display
    uint8_t  display_view;               // DisplayView: 0 = detailed, 1 = readable, 2 = radar
    uint8_t  display_brightness;
    uint8_t  text_color_r;
    uint8_t  text_color_g;
    uint8_t  text_color_b;
    bool     display_nearest_only;
    bool     display_border;
    bool     show_flight_number_with_logo;
    bool     show_aircraft_type;          // show ICAO type on line 3
    bool     show_aircraft_registration;  // show tail number on line 3b (or 3 if type hidden)
    bool     swap_aircraft_type_reg;      // swap order: reg on line 3, type on line 3b
    char     screen_facing[8];           // e.g. "N", "NNW" — null-terminated
    bool     display_flip;               // true = rotate 180° (USB on opposite side)
    uint8_t  panel_color_order;          // PanelColorOrder: how the panel wires R/G/B

    // Night mode — optional time-based brightness reduction
    bool     night_mode_enabled;
    uint16_t night_start_minutes;        // local time of night start (minutes since midnight)
    uint16_t night_end_minutes;          // local time of night end
    uint8_t  night_brightness;           // brightness during night period (0 = screen off)
    // POSIX TZ string for the user's location (see utils/LocalTime.h), daylight saving
    // included.  Night mode's start and end, the clock and the log timestamps are all
    // local time in this zone.  Empty means UTC.
    char     timezone[48];

    // Local ADS-B receiver (tar1090 / readsb / dump1090)
    // Set to IP or hostname, e.g. "10.11.10.84".  Empty = disabled (OpenSky only).
    char     tar1090_host[64];

    // API keys — runtime-configurable; override the compile-time APIConfiguration.h
    // constants when non-empty.  Stored separately in NVS so a config reset does
    // not wipe credentials entered via the web UI.
    char     opensky_client_id[64];
    char     opensky_client_secret[64];
    char     aeroapi_key[64];
    // adsb.lol key for the x-api-key header; empty = anonymous requests.
    char     adsblol_key[64];

    // Internet position source, used when no local tar1090 receiver answers.
    // PositionSource: 0 = adsb.lol (default), 1 = OpenSky, 3 = Flightradar24 (unofficial,
    // opt-in).  The other of adsb.lol / OpenSky is the fallback (OpenSky only when it has
    // credentials); Flightradar24 falls back to adsb.lol and is never itself a fallback.
    // Read every fetch, so a change applies at once.
    uint8_t  position_source;

    // Route lookup source priority
    // false (default): adsbdb (+ hexdb for its gaps) → AeroAPI → OpenSky
    // true:            OpenSky → AeroAPI → adsbdb (+ hexdb)  (useful when adsbdb is rate-limited)
    bool     opensky_priority;

    // What the wall shows when no flight is visible.  true (default): the METAR for the
    // nearest airport.  false: the local time, HH:MM.  Either way the other is the
    // fallback when its own data is not available (no observation yet -> the clock).
    bool     show_weather;

    // Filtering
    int      min_altitude_ft;               // ignore aircraft below this altitude; -1 = disabled
    // Which non-airline traffic the cards and the radar detail column describe.
    // The radar scope itself always plots everything; these only narrow what
    // is described.  Both default to off, so a fresh install behaves as it
    // always has — airline flights with a complete route and nothing else.
    bool     show_military;
    bool     show_ga;                       // general aviation, private, unidentified

    // Timing
    uint32_t fetch_interval_seconds;        // used when an online source (OpenSky / adsb.lol) is active
    uint32_t local_fetch_interval_seconds;  // used when local ADS-B is the active source
    uint32_t display_cycle_seconds;
    uint32_t aeroapi_cache_ttl_seconds;
    uint32_t aeroapi_fail_cache_ttl_seconds;
};

// Global mutable config — use this everywhere instead of UserConfiguration /
// TimingConfiguration constants.
extern RuntimeConfig g_config;

// Load saved values from NVS into g_config.
// Falls back to compile-time defaults (UserConfiguration.h) for any key that
// has never been saved.  Call once from setup() before connecting to WiFi.
void loadConfig();

// Persist the current g_config to NVS.
void saveConfig();

// Reset g_config to the compile-time defaults and persist to NVS.
void resetConfig();

// Returns true when night mode is enabled AND the current local time falls
// inside the configured night window.  Returns false if NTP has not yet synced
// (wall clock < year 2000) so night mode is never triggered on a cold boot.
bool isNightActive();

// Make g_config.timezone the process time zone.  Call after loadConfig(), after any
// change to the setting, and after configTime(), which resets the zone.
void applyTimezone();

// Local time at the user's location, daylight saving included.
// False while the clock is not yet set, so callers never show 00:00 for "unknown".
bool currentLocalTime(struct tm &out);
