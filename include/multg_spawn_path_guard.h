#pragma once

#include <cstdint>

namespace BZROpenShim
{
    // REL32 target for the MultGMission "team%da" AiPath::Find call sites;
    // nullptr leaves the stock call. See src/patches/multg_spawn_path_guard.cpp.
    void* PrepareMultGPathFindHook(uint32_t callAddress);
}
