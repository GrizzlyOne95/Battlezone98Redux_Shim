// object_crash_guards.h -- installers for src/patches/object_crash_guards.cpp.
#pragma once

#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        bool IsObjectCrashGuardPatchName(const char* name);
        // The detour for one of the REL32 guards, or 0 to leave the stock call.
        // originalTarget is what the stock call at `site` reaches.
        uint32_t PrepareObjectCrashGuard(const char* name, uint32_t site, void* originalTarget);
    }
}
