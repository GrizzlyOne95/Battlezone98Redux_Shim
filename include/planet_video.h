#pragma once
#include <cstdint>

namespace BZROpenShim
{
    // Called only for the custom-planet play(bool) CALL operand. Returns null
    // unless the original target and all required engine bindings agree.
    void* PrepareCustomPlanetVideoHook(uint32_t callAddress);

    // For a view whose movie is already loaded (UiViewLoadMovie): plays it
    // with the clip's .pvi loop (Docs/CUSTOM_PLANET_VIDEOS.md), without the
    // intro sound. False when the clip has no usable .pvi or a binding is
    // missing; the caller then plays it the stock way.
    bool PlayPlanetVideoLoopInView(void* view);
}
