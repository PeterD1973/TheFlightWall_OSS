#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include "config/APIConfiguration.h"
#include "utils/HttpJson.h"

class FlightWallFetcher
{
public:
    // Shares the enrichment HTTP client, so a name lookup never opens a second
    // TLS session alongside the adsbdb / hexdb one.
    explicit FlightWallFetcher(HttpJson &http) : _http(http) {}
    ~FlightWallFetcher() = default;

    bool getAirlineName(const String &airlineIcao, String &outDisplayNameFull);

    bool getAircraftName(const String &aircraftIcao,
                         String &outDisplayNameShort,
                         String &outDisplayNameFull);

private:
    HttpJson &_http;
};
