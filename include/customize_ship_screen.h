#pragma once
// Customize Ship shell screen (Docs/SP_PLAYER_PAINT.md):
// Opened from OpenShim Options > Video > Effects > Paint.
// Lets the player preview and pick Stock, Solid colors, or camo patterns
// globally or per ship/pilot, with immediate save and live in-mission update.

namespace BZROpenShim::Hooks
{
    void InstallCustomizeShipScreenIfPossible();
}
