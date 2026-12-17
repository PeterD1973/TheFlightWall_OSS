#pragma once
// Arduino-free pure helpers (host-testable). No String, no Arduino.h.
#include <cstdint>

// How long a freshly installed (over-the-air) image gets to prove itself before
// it gives up and lets the bootloader put the previous image back.
//
// WHY THIS EXISTS. Rollback is the only safety net a wall with no cable in it
// has: an image that boots but cannot get online can only be replaced by
// another over-the-air image, which it cannot receive. The bootloader reverts
// an unproven image only when the device REBOOTS, and the failure that most
// needs reverting is one that sits there without rebooting (stuck joining WiFi,
// say). So an unproven image restarts itself on a deadline, and that restart is
// what hands the bootloader its chance.
//
// The cost is a false rollback: a good image that was merely unlucky with the
// WiFi join goes back to the old one and the update is offered again at the
// next poll. That is cheap next to a wall someone has to climb a ladder to fix.
//
// Pattern from chaim354/TheFlightWall_OSS (utils/ProvingWindow.h); see
// docs/OTA-PLAN.md section 2.

/** Not on WiFi: the new image could not even join the network. */
static const unsigned long kProveOfflineMs = 3UL * 60UL * 1000UL;

/**
 * On WiFi but unproven: nothing has shown the image can do its job yet. Long
 * enough for several fetch cycles, and for the screen-off night window in which
 * fetching is suppressed (the update channel check also proves the image once
 * phase 4 adds it; see FirmwareUpdater.h).
 */
static const unsigned long kProveOnlineMs = 15UL * 60UL * 1000UL;

/**
 * Should the running image give up and restart into the previous one?
 *
 * `unproven` is true only for an over-the-air image that has not yet proved
 * itself; a cable-flashed image owes the bootloader nothing. `online` is the
 * CURRENT WiFi state, so an image that joins late gets the longer window.
 * `uptimeMs` is millis(), since boot, which is when the proving started.
 */
inline bool unprovenImageExpired(bool unproven, bool online, uint32_t uptimeMs)
{
    if (!unproven)
        return false;
    return uptimeMs >= (online ? kProveOnlineMs : kProveOfflineMs);
}
