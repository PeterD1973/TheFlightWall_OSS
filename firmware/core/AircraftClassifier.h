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

Military detection uses three signals, in this order of trust:
  1. tar1090's database flag, when tar1090 is the data source — a maintained
     database, so it covers every country with no table of ours to get wrong,
  2. the 24-bit address, against a table of known military blocks, and
  3. the callsign, against a short list of military operator designators.
Any one of them is enough.  The flag is primary but cannot be the only signal:
tar1090 omits it for an aircraft with no database entry, which is
indistinguishable from "in the database and not military", and OpenSky does not
provide it at all.  The two tables are therefore what catches military aircraft
the flag does not, and what the OpenSky fallback has to rely on alone.  They
are deliberately short; see AircraftClassifier.cpp for what is covered and how
well each entry is sourced.
*/

#include <stdint.h>
#include "models/FlightCategory.h"

// icao24 is the six-hex-digit transponder address as the data sources give it
// ("43c6a2"); callsign is the trimmed, upper-case callsign.  Either may be empty.
// dbFlags is tar1090's database flag word, or -1 when the data did not come
// from tar1090 (see StateVector::db_flags).
FlightCategory classifyAircraft(const char *icao24, const char *callsign,
                                int dbFlags = -1);

// True for ICAO airline-style flight numbers: a 2–3 letter operator code
// immediately followed by a digit ("BAW117", "EZY48AB").  Registrations such
// as GBIZG or N1234X do not match.
bool isAirlineCallsign(const char *callsign);

// Exposed separately so each signal can be tested on its own.
bool isMilitaryDbFlags(int dbFlags);
bool isMilitaryAddress(uint32_t icao24);
bool isMilitaryCallsign(const char *callsign);
bool parseIcao24(const char *hex, uint32_t &out);
