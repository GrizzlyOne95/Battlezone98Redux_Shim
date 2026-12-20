#pragma once
// Installer for the FollowTask null-weapon guard (#1648). See
// src/patches/follow_task_weapon_guard.cpp.

namespace BZROpenShim
{
    namespace FollowTaskWeapon
    {
        // FollowTask's close-follow fire block reads the task's weapon without
        // a null check. Fail-closed: a byte-guard mismatch leaves the engine
        // stock. Safe to call repeatedly.
        void InstallFollowTaskWeaponGuardIfPossible();
    }
}
