#pragma once

#include <cstdint>

namespace BZROpenShim
{
    // REL32 target for the sky pass's cloud-layer draw call; nullptr leaves the
    // stock call. See src/patches/sky_cloud_order.cpp.
    void* PrepareSkyCloudOrderHook(uint32_t callAddress);
}
