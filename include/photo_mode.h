#pragma once
// photo_mode.h
// BZR Open Shim - Offline / Single-Player Photo Mode
//
// Pauses the simulation (single-player only), detaches a smooth free-fly
// camera with adjustable speed/FOV/roll, suppresses stock HUD/cockpit on
// demand, and provides a toggleable controls bar and clean PNG capture.

namespace BZROpenShim::PhotoMode
{
    // Called once per gameplay frame from bzr_hooks.cpp. Lazily binds and
    // installs hooks when [Display] PhotoMode = 1 (or OPENSHIM_PHOTO_MODE=1).
    void Tick() noexcept;

    // Re-reads [Display] PhotoMode (and the OPENSHIM_PHOTO_MODE override).
    // The setting is cached; the Options page calls this after saving it.
    void ReloadConfig() noexcept;

    // Called on mission start/end/teardown so Photo Mode never leaks across
    // missions or into multiplayer.
    void ResetMission() noexcept;

    // True while Photo Mode is active.
    bool IsActive() noexcept;

    // True while Photo Mode is active and its game-HUD toggle is hidden.
    bool IsHudSuppressed() noexcept;
}
