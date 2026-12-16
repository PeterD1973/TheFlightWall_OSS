#pragma once

#include <Arduino.h>

struct StateVector
{
    String icao24;
    String callsign;
    String registration;    // tail number from local ADS-B db (tar1090 "r"), may be empty
    String aircraft_type;   // ICAO type code from local ADS-B db (tar1090 "t"), may be empty
    // Route and operator carried inline by a position feed that has them (Flightradar24),
    // as that feed gives them: IATA airport codes, the IATA flight number ("BA227") and the
    // operator's ICAO code.  Empty for every other source, whose routes come from the
    // adsbdb / hexdb lookups.  An inline route is a claim to be checked against the
    // aircraft's position, not a fact (see core/InlineRoute.h).
    String origin_iata;
    String dest_iata;
    String flight_number;
    String airline_icao;
    bool hasInlineRoute() const { return origin_iata.length() > 0 && dest_iata.length() > 0; }

    // tar1090's database flags ("dbFlags"; bit 0 = military).  -1 means the
    // source does not provide the field at all, which is how OpenSky vectors
    // stay out of the dbFlags test: only the tar1090 and adsb.lol fetchers ever
    // set this, so an OpenSky fallback cycle cannot use it by construction.  0
    // means the source has no flags for this aircraft.
    int    db_flags = -1;
    String origin_country;
    long time_position = 0;
    long last_contact = 0;
    double lon = NAN;
    double lat = NAN;
    double baro_altitude = NAN;
    bool on_ground = false;
    double velocity = NAN;
    double heading = NAN;
    double vertical_rate = NAN;
    long sensors = 0;
    double geo_altitude = NAN;
    String squawk;
    bool spi = false;
    int position_source = 0;
    double distance_km = NAN;
    double bearing_deg = NAN;
};
