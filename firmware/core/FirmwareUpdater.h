/*
Purpose: What this firmware image is, and whether the bootloader still owes it a
verdict.  Phase 0 of docs/OTA-PLAN.md: no downloading yet, only the identity and
rollback plumbing that every later phase stands on.

THE BOOTLOADER GETS THE LAST WORD.  CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE is on in
this framework build, so an image installed over the air boots PENDING_VERIFY and
is reverted on its next restart unless it declares itself healthy.  Until now
nothing here ever saw that state: Arduino's initArduino() marks every pending image
valid before setup() runs, unless the weak verifyRollbackLater() hook says
otherwise.  FirmwareUpdater.cpp overrides it, which means:

  - a cable-flashed image is unaffected (it is never pending), and
  - an OTA image is judged by main.cpp, using utils/ProvingWindow.h, and by
    markRunningImageValid() below, which is only called once the device has shown
    it can do its job.

Pattern from chaim354/TheFlightWall_OSS (core/FirmwareUpdater.*).
*/
#pragma once

#include <Arduino.h>

namespace FirmwareUpdater
{
    /** Commit count at build time; strictly increasing along main. 0 if unknown. */
    unsigned runningBuild();

    /** Short git hash, with "-dirty" if the tree had uncommitted tracked changes. */
    const char *runningVersion();

    /** True when built from uncommitted changes; such an image must not be published. */
    bool runningDirty();

    /** The PlatformIO environment this image was built for, e.g. "esp32dev". */
    const char *buildTarget();

    /** Label of the partition we are running from ("app0" / "app1"). */
    const char *runningPartition();

    /** Bootloader's view of the running image: "valid", "pending_verify", "new",
     *  "invalid", "aborted", "undefined" (what a cable flash leaves) or "unknown". */
    const char *imageState();

    /** True while the running image still owes the bootloader a verdict. */
    bool awaitingValidation();

    /**
     * Tell the bootloader the running image works, cancelling the rollback it
     * would otherwise perform on the next restart.  Call it only once the device
     * has PROVED it can do its job (WiFi up and a fetch succeeded), not merely
     * because it reached setup(): an image that starts, drives the panel and then
     * cannot reach the network is exactly the failure rollback exists for.
     * A no-op when the image is not pending verification.
     */
    void markRunningImageValid();

    /**
     * Give up on the running image: mark it invalid and restart into the previous
     * one.  Does not return, unless there is no valid image to go back to, in
     * which case it keeps this one by marking it valid.
     */
    void rollBack();

    /** Why the CPU last reset, e.g. "poweron", "panic", "brownout", "task_wdt". */
    const char *resetReason();
}
