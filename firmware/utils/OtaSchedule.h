#pragma once
/*
Purpose: WHEN the wall checks for an update by itself, and whether it may install one now.
Arduino-free, with the clock and the random numbers passed in, so the rules are tested on
the host (test/test_otaschedule).  Phase 4 of docs/OTA-PLAN.md.

What the rules are:

  - The first check comes about 10 minutes after boot, plus up to 2 minutes of random
    spread so a street of walls that lost power together does not knock on the host
    together.  A new image that is still on probation checks sooner (about 90 s), because a
    signature-verified manifest is the proof it can reach the network at all, and the flight
    fetch cannot give that proof while the screen is off at night.
  - After a check that got a genuine manifest, the next is `interval` hours later, give or
    take 10 %.
  - After a check that could not get one (network, memory, host down, a signature that does
    not verify) the wall backs off: 15 min, 30, 60, then 2 h, until one works.  Never later
    than the normal interval, never sooner than 15 min.  Not being on WiFi, or being busy,
    is not a failure: the check is simply tried again in a minute.
  - Whether a firmware update may be INSTALLED is a separate question from whether one is
    on offer: with "when quiet" it waits for a moment nobody is watching (the night window,
    or no flight on show).

Times are milliseconds from a free-running 32-bit counter (millis()); wrap-around is handled
by comparing differences.  `rnd` is any 32-bit random number (esp_random()).
*/

#include <stdint.h>

#include "utils/SourceBackoff.h"

namespace OtaSchedule
{
    constexpr uint32_t kMs               = 1;
    constexpr uint32_t kSecond           = 1000 * kMs;
    constexpr uint32_t kMinute           = 60 * kSecond;
    constexpr uint32_t kHour             = 60 * kMinute;

    constexpr uint32_t kFirstCheckMs     = 10 * kMinute;   // after boot, a proven image
    constexpr uint32_t kFirstSpreadMs    = 2 * kMinute;    // plus up to this much
    constexpr uint32_t kProbationCheckMs = 90 * kSecond;   // after boot, an image on probation
    constexpr uint32_t kProbationSpreadMs = 30 * kSecond;
    constexpr uint32_t kProbationRetryMs = 2 * kMinute;    // a failed check while on probation
    constexpr uint32_t kBusyRetryMs      = 1 * kMinute;    // not on WiFi, busy: not a failure
    constexpr uint32_t kFailFirstMs      = 15 * kMinute;   // first back-off after a failure
    constexpr uint32_t kFailMaxMs        = 2 * kHour;

    constexpr uint16_t kMinIntervalHours = 1;
    constexpr uint16_t kMaxIntervalHours = 168;
    constexpr uint16_t kDefaultIntervalHours = 12;

    /** What the wall may do on its own. */
    enum Auto : uint8_t
    {
        AutoOff = 0,     // never contacts the host by itself; only the buttons do
        AutoCheck = 1,   // checks, and says what is on offer; installs nothing
        AutoData = 2,    // ... and installs the lookup tables and logos
        AutoAll = 3,     // ... and the firmware too (each in its install window)
    };
    constexpr uint8_t kAutoMax = AutoAll;
    constexpr uint8_t kDefaultAuto = AutoCheck;

    /** When an automatic firmware install is allowed to start. */
    enum When : uint8_t
    {
        WhenAny = 0,     // as soon as it is on offer
        WhenQuiet = 1,   // only while nobody is watching: night window, or no flight on show
    };
    constexpr uint8_t kWhenMax = WhenQuiet;
    constexpr uint8_t kDefaultWhen = WhenQuiet;

    inline uint16_t clampInterval(long hours)
    {
        if (hours < kMinIntervalHours) return kMinIntervalHours;
        if (hours > kMaxIntervalHours) return kMaxIntervalHours;
        return (uint16_t)hours;
    }

    inline uint8_t clampAuto(long v)  { return (v < 0 || v > kAutoMax) ? kDefaultAuto : (uint8_t)v; }
    inline uint8_t clampWhen(long v)  { return (v < 0 || v > kWhenMax) ? kDefaultWhen : (uint8_t)v; }

    /** `intervalHours` hours, scaled by 0.9 .. 1.1 according to `rnd`. */
    inline uint32_t jitteredInterval(uint16_t intervalHours, uint32_t rnd)
    {
        const uint64_t base = (uint64_t)clampInterval(intervalHours) * kHour;
        // permille in [900, 1100): 900 + rnd % 200
        const uint64_t permille = 900 + (rnd % 200);
        return (uint32_t)(base * permille / 1000);
    }

    /** Is an automatic install of this kind allowed at all? */
    inline bool mayInstallData(uint8_t autoMode)     { return autoMode >= AutoData; }
    inline bool mayInstallFirmware(uint8_t autoMode) { return autoMode >= AutoAll; }

    /**
     * May a firmware install start right now?  `nightActive` is the night window (with the
     * screen off or dimmed); `flightsOnShow` is whether anything is being drawn for a
     * viewer.  An install blanks the panel for about a minute and restarts the wall.
     */
    inline bool installWindowOpen(uint8_t when, bool nightActive, bool flightsOnShow)
    {
        if (when == WhenAny)
            return true;
        return nightActive || !flightsOnShow;
    }

    /** The timer: when is the next automatic check due? */
    class Timer
    {
    public:
        /** At boot.  `onProbation`: the running image has not proved itself yet. */
        void start(uint32_t nowMs, bool onProbation, uint32_t rnd)
        {
            _failures = 0;
            _backoff.recordSuccess();
            _probation = onProbation;
            _dueMs = nowMs + (onProbation ? kProbationCheckMs + rnd % kProbationSpreadMs
                                          : kFirstCheckMs + rnd % kFirstSpreadMs);
        }

        /** The running image has proved itself some other way (a flight fetch answered). */
        void proven() { _probation = false; }

        bool due(uint32_t nowMs) const { return (int32_t)(nowMs - _dueMs) >= 0; }

        /** Milliseconds until the next check, 0 if due. */
        uint32_t untilDue(uint32_t nowMs) const { return due(nowMs) ? 0 : (uint32_t)(_dueMs - nowMs); }

        uint8_t failures() const { return _failures; }

        /** A check got a genuine, signature-verified manifest. */
        void verified(uint32_t nowMs, uint16_t intervalHours, uint32_t rnd)
        {
            _failures = 0;
            _probation = false;
            _backoff.recordSuccess();
            _dueMs = nowMs + jitteredInterval(intervalHours, rnd);
        }

        /** A check could not get a genuine manifest: network, memory, host, a bad signature. */
        void failed(uint32_t nowMs, uint16_t intervalHours, uint32_t rnd)
        {
            if (_failures < 255)
                ++_failures;
            if (_probation)
            {
                // The image's life depends on this one: keep trying every couple of minutes,
                // the deadline in ProvingWindow.h is what ends it.
                _dueMs = nowMs + kProbationRetryMs;
                return;
            }
            const uint32_t wait = _backoff.recordRefused(nowMs);
            const uint32_t cap = jitteredInterval(intervalHours, rnd);
            _dueMs = nowMs + (wait < cap ? wait : cap);
        }

        /** Could not even try (no WiFi, something else is running): try again soon, no penalty. */
        void deferred(uint32_t nowMs, uint32_t retryMs = kBusyRetryMs) { _dueMs = nowMs + retryMs; }

        /** A check was done by hand: start the clock from here. */
        void restartAfterManual(uint32_t nowMs, uint16_t intervalHours, uint32_t rnd)
        {
            verified(nowMs, intervalHours, rnd);
        }

    private:
        SourceBackoff _backoff{kFailFirstMs, kFailMaxMs};
        uint32_t _dueMs = 0;
        uint8_t  _failures = 0;
        bool     _probation = false;
    };
}
