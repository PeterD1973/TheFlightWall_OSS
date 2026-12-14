#pragma once

#include <Arduino.h>

namespace TimingConfiguration
{
    // Fetch cadence when using OpenSky/AeroAPI — limited by monthly API quotas.
    static const uint32_t FETCH_INTERVAL_SECONDS = 30; // seconds

    // Fetch cadence when a local ADS-B receiver is the active source.
    // No rate-limit concerns; keep this tight for fresh position data.
    static const uint32_t LOCAL_FETCH_INTERVAL_SECONDS = 5; // seconds

    // HTTP timeouts — local LAN can afford a tight deadline; internet APIs need more slack.
    static const uint32_t LOCAL_ADSB_TIMEOUT_MS =  5000;  // tar1090 on LAN
    static const uint32_t AEROAPI_TIMEOUT_MS    =  8000;  // FlightAware AeroAPI
    static const uint32_t OPENSKY_TIMEOUT_MS    = 15000;  // OpenSky OAuth token + state vectors
    static const uint32_t ENRICHMENT_TIMEOUT_MS =  8000;  // adsbdb, hexdb.io and the FlightWall CDN (HttpJson)
    static const uint32_t ADSBLOL_TIMEOUT_MS    = 15000;  // adsb.lol position feed: tens of KB over TLS
    // adsb.lol round-robins across four servers, one of which has been seen accepting the
    // TCP connection and then never answering the TLS hello, costing the whole handshake
    // timeout (15 s by default) before the retry.  A healthy fetch, handshake included,
    // takes 2-6 s on the wall, so give up on a silent server sooner and try again with a
    // fresh DNS lookup.  Worst case is (retries + 1) x handshake timeout of frozen loop.
    static const uint32_t ADSBLOL_CONNECT_TIMEOUT_MS      = 3000;
    static const uint8_t  ADSBLOL_HANDSHAKE_TIMEOUT_SECONDS = 8;
    static const uint8_t  ADSBLOL_CONNECT_RETRIES         = 2;

    // Bound on the TLS handshake itself.  The core's default is 120 s, long enough
    // for an unreachable host to freeze the single-threaded main loop and display.
    static const uint32_t TLS_HANDSHAKE_TIMEOUT_SECONDS = 15;

    // Display cycling configuration
    static const uint32_t DISPLAY_CYCLE_SECONDS = 10; // seconds per flight when multiple flights

    // How long to cache a *successful* AeroAPI enrichment (route, airline, aircraft, logos).
    // Telemetry is always refreshed from OpenSky regardless of this setting.
    static const uint32_t AEROAPI_CACHE_TTL_SECONDS = 1800; // 30 minutes

    // How long to suppress retries for a callsign that returned no route data
    // (GA aircraft, 429s, etc.).  Short enough to recover from transient errors.
    static const uint32_t AEROAPI_FAIL_CACHE_TTL_SECONDS = 300; // 5 minutes
}
