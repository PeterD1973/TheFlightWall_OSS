#pragma once

#include <Arduino.h>
#include <vector>
#include "AirportInfo.h"
#include "FlightCategory.h"

struct FlightInfo
{
    // What kind of traffic this is, and the transponder address it was decided
    // from.  Both are set fresh from the state vector every fetch cycle, so
    // neither is ever read back from the enrichment cache.
    String         icao24;
    FlightCategory category = FLIGHT_CATEGORY_AIRLINE;

    // Who owns the aircraft, when its address is in the owner table (OwnerStore);
    // empty otherwise.  Set fresh every cycle and never cached.  A non-empty
    // owner is what makes an aircraft "private" for display purposes: it is always
    // described, shown in place of the airline, and drawn in its own radar colour.
    String         owner;

    // Flight identifiers
    String ident;
    String ident_icao;
    String ident_iata;

    // Operator
    String operator_code;
    String operator_icao;
    String operator_iata;

    // Route.  route_looked_up is true once a lookup has given a definitive answer,
    // whether or not it found a route: see core/RouteText.h for why that matters.
    // It is cached with the rest of the enrichment.
    bool        route_looked_up = false;
    AirportInfo origin;
    AirportInfo destination;

    // Aircraft
    String aircraft_code;
    String registration;      // tail number / civil registration, e.g. "G-EUPX"

    // Human-friendly display strings
    String airline_display_name_full;
    String aircraft_display_name_short;   // e.g. "A320neo"      — detailed view
    String aircraft_display_name_full;    // e.g. "Airbus A320neo" — readable view

    // Airline logo as RGB565 pixels (AirlineLogo::WIDTH * HEIGHT entries); empty if unavailable
    std::vector<uint16_t> airline_logo_rgb565;

    // Where the aircraft was when the flight was looked up.  Set by FlightDataFetcher before
    // the lookups, so a route can be checked against the aircraft's position
    // (core/RoutePlausibility.h); NAN when unknown.
    double lat = NAN;
    double lon = NAN;

    // Flight parameters (display-ready units: ft, kts, deg, fpm)
    double baro_altitude = NAN;
    double velocity = NAN;
    double heading = NAN;
    double vertical_rate = NAN;
    double distance_km = NAN;
    double bearing_deg = NAN;
};

namespace AirlineLogo
{
    static constexpr uint8_t WIDTH  = 32;
    static constexpr uint8_t HEIGHT = 32;
}
