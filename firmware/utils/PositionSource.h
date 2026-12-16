#pragma once
/*
Purpose: Which internet source supplies aircraft positions when no local tar1090
receiver answers.

adsb.lol is the default: it needs no account or key.  OpenSky is the alternative for
anyone who prefers it and has credentials.  Whichever is chosen is tried first, and the
other is the fallback when the first fails — except that OpenSky cannot be used at all
without credentials (OpenSkyFetcher refuses to start), so it is never a fallback then.

Flightradar24 is a third choice, and unlike the others it is never a fallback: it is an
unofficial scrape that breaches FR24's Terms of Service (see FlightRadar24Fetcher.h), so it
runs only when it has been picked on purpose.  When it is the choice, adsb.lol backs it up.

Arduino-free so the rule can be unit-tested on a host compiler.
*/

#include <stdint.h>

// Stored as a uint8_t in RuntimeConfig (g_config.position_source), and as the value of
// the web page's select.  The numbering is deliberate: an earlier build had 0 =
// automatic, 1 = OpenSky, 2 = adsb.lol, and a value saved by it still means the right
// thing here — 0 and the retired 2 both fall to the adsb.lol default, 1 stays OpenSky.
// That is why Flightradar24 is 3 and not 2: a 2 left in storage must not switch a wall
// onto an unofficial scrape.
enum PositionSource : uint8_t
{
    POSITION_SOURCE_ADSBLOL       = 0,    // the default
    POSITION_SOURCE_OPENSKY       = 1,
    // 2 is retired (see above) and reads as adsb.lol
    POSITION_SOURCE_FLIGHTRADAR24 = 3,    // opt-in, unofficial
};

// Maps the saved setting to a concrete source.  Anything out of range is treated as
// the default, so a corrupt or retired value cannot leave the wall with no source.
inline PositionSource resolvePositionSource(uint8_t setting)
{
    switch (setting)
    {
        case POSITION_SOURCE_OPENSKY:       return POSITION_SOURCE_OPENSKY;
        case POSITION_SOURCE_FLIGHTRADAR24: return POSITION_SOURCE_FLIGHTRADAR24;
        default:                            return POSITION_SOURCE_ADSBLOL;
    }
}

// The source tried when `chosen` fails.  Flightradar24 is never anyone's fallback, and
// when it is the choice adsb.lol is the fallback: it needs nothing to work.
inline PositionSource fallbackPositionSource(PositionSource chosen)
{
    return (chosen == POSITION_SOURCE_ADSBLOL) ? POSITION_SOURCE_OPENSKY
                                               : POSITION_SOURCE_ADSBLOL;
}
