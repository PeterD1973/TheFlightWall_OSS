/*
Purpose: Classify an aircraft as airline, military or general aviation.
See AircraftClassifier.h for the contract and the order of the tests.
*/
#include "core/AircraftClassifier.h"
#include <string.h>
#include <ctype.h>

namespace
{
    struct HexRange { uint32_t lo; uint32_t hi; };

    // Military blocks inside national 24-bit address allocations.
    //
    // This table is deliberately short.  ICAO allocates addresses to States
    // and each State then divides its own block, so there is no single
    // published list of military sub-ranges; every entry here is a claim that
    // has to be individually trustworthy, because a wrong one paints civil
    // aircraft as military.
    //
    // United States  ADF7C8–AFFFFF
    //   The US block is A00000–AFFFFF.  Civil registrations map onto it
    //   algorithmically, and the 915,399 valid N-numbers fill A00001–ADF7C7
    //   exactly (checked by enumerating the N-number rules).  The remainder
    //   cannot carry a civil registration and is the block the US uses for
    //   military and government aircraft.  The boundary is arithmetic; the
    //   attribution of the remainder is the widely used convention.
    //
    // United Kingdom  43C000–43CFFF
    //   The RAF and other MOD aircraft.  From established usage, NOT
    //   independently verified against a primary source.
    //
    // Other States' military blocks are left out on purpose: they are not
    // sourced well enough to risk a false positive.  To extend this, add a
    // range only with a source you can cite in the comment beside it.  Where
    // tar1090 is the data source its database flag already covers the other
    // States (see isMilitaryDbFlags), so this table matters most for the
    // OpenSky fallback and for aircraft tar1090's database does not know.
    const HexRange kMilitaryRanges[] = {
        { 0xADF7C8, 0xAFFFFF },   // United States
        { 0x43C000, 0x43CFFF },   // United Kingdom
    };

    // ICAO three-letter designators used as callsign prefixes by military
    // operators, each followed by a flight number ("RCH4501").  Matching
    // requires the digit, so a word that merely starts with one of these
    // ("PATRIOT", "RRRRR") does not match.
    //
    // NAG  NATO E-3A fleet — confirmed in FAA JO 7340.2.
    // The rest are from observed ADS-B usage and were not confirmed against a
    // published list:
    //   RCH US Air Force Air Mobility Command   RRR Royal Air Force
    //   CNV US Navy                             PAT US Army
    //   GAF German Air Force                    FAF French Air Force
    //   IAM Italian Air Force                   CFC Canadian Forces
    //   BAF Belgian Air Force
    //
    // United Kingdom MOD designators, from the UK list at
    // https://123atc.com/call-signs/united-kingdom (checked 2026-12-16).  Every
    // entry below is described there as an RAF, RN, Army or MOD unit.
    //   UAA UAD UAH UAI UAJ UAM UAO UAQ UAS UAU UAV UAW UAX UAY
    //       University Air Squadrons and Air Experience Flights.  These fly
    //       civil-registered Grob G115s on civil addresses (400xxx, 406xxx), and
    //       the database does not always flag them, so the callsign is the only
    //       signal that catches every one.  (UAM is not in adsbdb's airline list;
    //       it is here from the list above and from G-BYUF and G-BYXO.)
    //   AAC Army Air Corps        NVY Royal Navy            RFR Royal Air Force
    //   RRF, KRF, TKF  Royal and VIP flights in military aircraft
    //   SAK Red Arrows            DEV Red Devils (Army parachute team)
    //   SHF Support Helicopter Force      ISF International Stabilisation Assistance Force
    //   VGL RAF Gliding Squadron          VLL Valley SAR Training Unit
    //   AKG 84 Sqn Akrotiri       NOH 32 (TR) Sqn Northolt  WYT 2 Sqn No 1 EFTS
    //   RRS Boscombe Down formation       NWO Northwood HQ   STN St Athan MU
    //   BKH CBY CFN CWL KIN LEE LOP LOS MRH SYO SYS TOF VYT WAD WIT
    //       Flying Training Units named for their station
    //   KNY LCS PDK RIN SMZ THL UPV
    //       RAF and RNAS stations
    // These are mostly redundant for RAF aircraft, which sit on the 43Cxxx block
    // above, and matter for the civil-registered and foreign-registered ones.
    //
    // Left out because adsbdb gives the designator to a foreign airline as well:
    // GLS (RAF Gliding Squadron, but also Galaircervis, Ukraine), KRT (RAF
    // Kirknewton, but also Air Kokshetau) and SMX (RAF Swanton Morley, but also
    // the former Alitalia Express).  UAI has the same clash (Union Africaine des
    // Transports) but is kept, because a live UAI01, G-CGKG, is a Grob flagged
    // military by the database.
    //
    // Also left out on purpose, because the operator is civil or the aircraft are
    // contractor-owned and not clearly military: BDN (Boscombe Down DERA), BWY
    // (Fleet Requirements Air Direction Unit), WTN (Warton Military Flight Ops),
    // TEE (West Freugh), MET (Met Research Flight), ETP (Empire Test Pilots'
    // School), KRH (Royal flights in chartered civil aircraft), LPD, RRL.
    const char *const kMilitaryCallsignPrefixes[] = {
        "NAG", "RCH", "RRR", "CNV", "PAT", "GAF", "FAF", "IAM", "CFC", "BAF",
        // United Kingdom
        "UAA", "UAD", "UAH", "UAI", "UAJ", "UAM", "UAO", "UAQ", "UAS", "UAU",
        "UAV", "UAW", "UAX", "UAY",
        "AAC", "NVY", "RFR", "RRF", "KRF", "TKF", "SAK", "DEV", "SHF", "ISF",
        "VGL", "VLL", "AKG", "NOH", "WYT", "RRS", "NWO", "STN",
        "BKH", "CBY", "CFN", "CWL", "KIN", "LEE", "LOP", "LOS", "MRH", "SYO",
        "SYS", "TOF", "VYT", "WAD", "WIT",
        "KNY", "LCS", "PDK", "RIN", "SMZ", "THL", "UPV",
    };
}

bool parseIcao24(const char *hex, uint32_t &out)
{
    // Exactly six hex digits.  Sources mark non-ICAO addresses (TIS-B and
    // ADS-R relays) with a leading '~'; those fail here and so can never be
    // matched against a national block, which is correct since they are not
    // allocated addresses.
    if (hex == nullptr || strlen(hex) != 6)
        return false;

    uint32_t v = 0;
    for (int i = 0; i < 6; ++i)
    {
        const char c = hex[i];
        uint32_t d;
        if      (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a') + 10;
        else if (c >= 'A' && c <= 'F') d = (uint32_t)(c - 'A') + 10;
        else return false;
        v = (v << 4) | d;
    }
    out = v;
    return true;
}

bool isMilitaryDbFlags(int dbFlags)
{
    // Bit 0 is "military" in readsb's aircraft database flags (dbFlags & 1);
    // bit 1 is "interesting", which includes things that are not military, so
    // it must not be tested here.  -1 means the data did not come from tar1090.
    return dbFlags > 0 && (dbFlags & 1) != 0;
}

bool isMilitaryAddress(uint32_t icao24)
{
    for (const HexRange &r : kMilitaryRanges)
        if (icao24 >= r.lo && icao24 <= r.hi)
            return true;
    return false;
}

bool isMilitaryCallsign(const char *callsign)
{
    if (callsign == nullptr || strlen(callsign) < 4)
        return false;

    for (const char *prefix : kMilitaryCallsignPrefixes)
        if (strncmp(callsign, prefix, 3) == 0 && isdigit((unsigned char)callsign[3]))
            return true;
    return false;
}

bool isAirlineCallsign(const char *callsign)
{
    if (callsign == nullptr)
        return false;

    const size_t len = strlen(callsign);
    if (len < 3)
        return false;

    for (size_t i = 0; i < len; ++i)
    {
        if (isdigit((unsigned char)callsign[i]))
            return i >= 2 && i <= 3;
        if (i >= 3)
            break;
    }
    return false;
}

FlightCategory classifyAircraft(const char *icao24, const char *callsign, int dbFlags)
{
    if (isMilitaryDbFlags(dbFlags))
        return FLIGHT_CATEGORY_MILITARY;

    uint32_t address;
    if (parseIcao24(icao24, address) && isMilitaryAddress(address))
        return FLIGHT_CATEGORY_MILITARY;

    if (isMilitaryCallsign(callsign))
        return FLIGHT_CATEGORY_MILITARY;

    if (isAirlineCallsign(callsign))
        return FLIGHT_CATEGORY_AIRLINE;

    return FLIGHT_CATEGORY_GA;
}
