#pragma once
// Installer for the hunt task's dead team slot guard. See
// src/patches/hunt_slot_guard.cpp.

namespace BZROpenShim
{
    namespace HuntSlotGuard
    {
        // Fail-closed: a byte-guard mismatch leaves the engine stock. Safe to
        // call repeatedly.
        void InstallHuntSlotGuardIfPossible();
    }
}
