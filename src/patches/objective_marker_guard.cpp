// objective_marker_guard.cpp -- the objective marker list stays inside its 32 slots.
//
// GameObject::SetObjective (0x0049F300, GOG Redux 2.2.301; every Lua
// SetObjectiveOn, native mission and save load goes through it) appends to a
// 32-pointer array without a limit, and the array's own count sits right
// behind the last slot. The 33rd marker therefore overwrites the count with a
// pointer, and the crosshair's target search (0x005BC640) then walks off the
// end. Seen in a crash dump on 2026-12-16: index 32, object pointer = a real
// object + 1 (the count was incremented after being overwritten).
//
// The append site checks the count first. A full list skips the append and
// leaves the object's marked flag (+0x189) clear, so a later call can mark it
// once a slot is free. Markers already shown are never dropped.

#include "objective_marker_guard_install.h"

#include "bzr_options_ui.h"
#include "env_switch_table.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace ObjectiveMarker
    {
        namespace
        {
            constexpr const char* kComponent = "OBJMARKER";
            constexpr uint32_t kSlots = 32;
            constexpr uint32_t kSiteLength = 5; // mov eax,[count]

            std::atomic<bool> g_Done{ false };
            volatile long g_LogBudget = 8;
            uint32_t g_Count = 0;  // address of the count, read from the site
            uint32_t g_Append = 0; // rest of the stock append
            uint32_t g_Return = 0; // stock epilogue, past the flag write

            void __cdecl LogFull()
            {
                if (InterlockedDecrement(&g_LogBudget) >= 0)
                    LogShimA(LogLevel::Warn, kComponent,
                             "marker list full (%u objects): SetObjectiveOn ignored; stock would corrupt memory",
                             kSlots);
            }

            __declspec(naked) void AppendThunk()
            {
                __asm
                {
                    mov eax, dword ptr [g_Count]
                    mov eax, dword ptr [eax]
                    cmp eax, 32
                    jae list_full
                    jmp dword ptr [g_Append]
                list_full:
                    call LogFull
                    jmp dword ptr [g_Return]
                }
            }

            bool IsEnabled()
            {
                bool enabled = true;
                static const EnvSwitches::EnvSwitch rows[] = {
                    { &enabled, EnvSwitches::Kind::KillSwitch, "OPENSHIM_DISABLE_OBJECTIVE_CAP_GUARD",
                      "BZR_DISABLE_OBJECTIVE_CAP_GUARD" },
                };
                EnvSwitches::Apply(rows, EnvFlagEnabled);
                return enabled;
            }
        }

        void InstallObjectiveMarkerGuardIfPossible()
        {
            if (g_Done.exchange(true))
                return;
            if (!IsEnabled())
            {
                LogShimA(LogLevel::Info, kComponent, "disabled ([Fixes] ObjectiveCapGuard = 0)");
                return;
            }
            uint32_t site = 0, list = 0, epilogue = 0;
            const HookEngine::EngineRow rows[] = {
                { "ObjectiveMarkerAppend", &site },
                { "ObjectiveMarkerList", &list },
                { "ObjectiveMarkerReturn", &epilogue },
            };
            if (!HookEngine::BindEngineRows("Objective marker guard", rows))
            {
                LogShimA(LogLevel::Warn, kComponent, "a site failed its guard; leaving stock");
                return;
            }
            g_Count = list + kSlots * sizeof(uint32_t);
            g_Append = site + kSiteLength;
            g_Return = epilogue;

            uint8_t patch[kSiteLength] = { 0xE9 };
            const int32_t rel =
                static_cast<int32_t>(reinterpret_cast<uintptr_t>(&AppendThunk) - (site + kSiteLength));
            std::memcpy(patch + 1, &rel, sizeof(rel));
            const bool ok = HookEngine::WriteMemory(site, patch, sizeof(patch));
            LogShimA(ok ? LogLevel::Info : LogLevel::Warn, kComponent, "site 0x%08X %s (%u slots)", site,
                     ok ? "installed" : "could not be written", kSlots);
        }
    }
}
