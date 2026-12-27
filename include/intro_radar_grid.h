#pragma once
#include <cstdint>

namespace BZROpenShim::IntroRadarGrid
{
    // Draws the terrain over the whole intro dash dish. grid: the block the stock
    // submitter gets. False: nothing drawn, use the stock submitter.
    bool Draw(const void* grid, uint32_t argb);
}
