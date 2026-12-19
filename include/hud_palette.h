#pragma once
#include <cstdint>
namespace BZROpenShim::HudPalette
{
    bool ReloadConfig();
    const char* UnavailableReason();
    void Tick();
    // Single owner for the cockpit ammo CALLs shared by tint and idle fade.
    bool BindAmmoDrawAdapters();
    bool InstallAmmoDrawAdapters();
    bool BindRadarDrawAdapters();
    bool InstallRadarDrawAdapters();
    // Hull colour with the configured palette applied; `stock` when unset.
    // For a feature that draws the hull meter itself (Legacy 1.5 HUD).
    uint32_t HullColor(float ratio, uint32_t stock);
}
