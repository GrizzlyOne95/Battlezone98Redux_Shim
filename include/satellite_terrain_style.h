// satellite_terrain_style.h
// BZR Open Shim - satellite view terrain look ([Display] SatelliteTerrainStyle).
#pragma once

namespace BZROpenShim::SatelliteTerrain
{
    // Reads the key and, when it asks for a non-stock look, installs the
    // terrain-builder call redirect. Fails closed on any byte mismatch.
    void Initialize();
    // Re-reads the key (options menu apply); installs on first non-stock use.
    void ReloadConfig();
}
