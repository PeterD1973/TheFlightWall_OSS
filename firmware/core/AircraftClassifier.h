#pragma once
/*
Purpose: Decide whether an aircraft is airline, military or general-aviation
traffic from its transponder address and callsign.

No Arduino dependency, so it can be unit-tested on a host compiler.

Order matters.  Military is tested first because military callsigns are shaped
exactly like airline ones — "RCH123" is three letters then a digit — so an
airline-pattern test run first would colour every USAF transport as airline
traffic.  Whatever is left after that and has no airline-shaped callsign is GA,
which includes aircraft broadcasting no callsign at all.

Military detection uses two signals:
  1. the 24-bit address, against a table of known military blocks, and
  2. the callsign, against a short list of military operator designators.
Neither list is exhaustive; see AircraftClassifier.cpp for what is covered and
how well each entry is sourced.
*/

#include <stdint.h>
#include "models/FlightCategory.h"

// icao24 is the six-hex-digit transponder address as the data sources give it
// ("43c6a2"); callsign is the trimmed, upper-case callsign.  Either may be empty.
FlightCategory classifyAircraft(const char *icao24, const char *callsign);

// True for ICAO airline-style flight numbers: a 2–3 letter operator code
// immediately followed by a digit ("BAW117", "EZY48AB").  Registrations such
// as GBIZG or N1234X do not match.
bool isAirlineCallsign(const char *callsign);

// Exposed separately so each signal can be tested on its own.
bool isMilitaryAddress(uint32_t icao24);
bool isMilitaryCallsign(const char *callsign);
bool parseIcao24(const char *hex, uint32_t &out);
