#pragma once
/*
Purpose: Which internet source supplies aircraft positions when no local tar1090
receiver answers.

adsb.lol is the default: it needs no account or key.  OpenSky is the alternative for
anyone who prefers it and has credentials.  Whichever is chosen is tried first, and the
other is the fallback when the first fails — except that OpenSky cannot be used at all
without credentials (OpenSkyFetcher refuses to start), so it is never a fallback then.

Arduino-free so the rule can be unit-tested on a host compiler.
*/

#include <stdint.h>

// Stored as a uint8_t in RuntimeConfig (g_config.position_source), and as the value of
// the web page's select.  The numbering is deliberate: an earlier build had 0 =
// automatic, 1 = OpenSky, 2 = adsb.lol, and a value saved by it still means the right
// thing here — 0 and the retired 2 both fall to the adsb.lol default, 1 stays OpenSky.
enum PositionSource : uint8_t
{
    POSITION_SOURCE_ADSBLOL = 0,    // the default
    POSITION_SOURCE_OPENSKY = 1,
};

// Maps the saved setting to a concrete source.  Anything out of range is treated as
// the default, so a corrupt or retired value cannot leave the wall with no source.
inline PositionSource resolvePositionSource(uint8_t setting)
{
    return (setting == POSITION_SOURCE_OPENSKY) ? POSITION_SOURCE_OPENSKY
                                                : POSITION_SOURCE_ADSBLOL;
}
