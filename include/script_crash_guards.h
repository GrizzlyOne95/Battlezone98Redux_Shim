// script_crash_guards.h -- installers for src/patches/script_crash_guards.cpp.
#pragma once

#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        bool IsScriptCrashGuardPatchName(const char* name);
        // Call for each guard whose patch was written. SetAIControl is only queued
        // once every hook the queue needs is in place.
        void NoteScriptCrashGuardInstalled(const char* name);
        // The detour for one of the REL32 guards, or 0 to leave the stock call.
        // originalTarget is what the stock call at `site` reaches.
        uint32_t PrepareScriptCrashGuard(const char* name, uint32_t site, void* originalTarget);
    }
}
