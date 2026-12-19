#pragma once
// BZ 1.5 terrain waves ([NormalView] Wave=N in a map's TRN), DX11 half.
//
// Redux terrain duplicates every vertex along each 20-unit cell edge (each
// cell has its own atlas UV), so the vertex shader cannot decide from its own
// tile whether a corner waves: the copy in the neighbouring cell disagrees and
// the terrain splits open. This module uploads a per-grid-corner weight
// (BuildLegacyWaveCornerMask, from the map's .mat) as an R8 texture and keeps
// it bound to vertex-shader slot t40, where the terrain vertex shader reads it
// by world position, so every copy of a corner moves the same amount.
//
// Render-only, so no multiplayer gate. Direct3D 11 only; on any other renderer
// or any failure nothing is bound and the terrain does not wave.
#include <cstdint>
#include <vector>

namespace BZROpenShim
{
    // Any thread: replaces the pending mask (cornersX by cornersZ, row 0 at
    // the TRN's MinZ). An empty mask clears it.
    void LegacyWaveMaskPublish(std::vector<uint8_t> mask, int cornersX, int cornersZ);
    // Frame start on the render thread: uploads a new mask and rebinds t40.
    void LegacyWaveMaskFrameStartedTick();
    // True once the current mask is uploaded and bound (Direct3D 11 only).
    bool LegacyWaveMaskBound();
}
