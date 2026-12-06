// producer_start_build_hook.cpp
// The shared Producer::StartBuild detour (include/producer_start_build_hook.h).
#include "producer_start_build_hook.h"

#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "shim_log.h"
#include "techbuilding.h"

#include <windows.h>
#include <intrin.h>
#include <cstdint>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            // Producer::StartBuild(cls), thiscall, returns bool in AL (row
            // ProducerStartBuild pins the same bytes). The first 6 bytes
            // (push ebp; mov ebp,esp; sub esp,0x0C) are relocated.
            const uint8_t kStartBuildPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C };

            using FnStartBuild = unsigned(__fastcall*)(void* self, void* edx, void* buildClass);

            InlineDetour32 g_Detour;
            FnStartBuild g_Original = nullptr;
            bool g_Attempted = false;
            bool g_Installed = false;
            ProducerStartBuildObserver g_Observer = nullptr;

            unsigned __fastcall StartBuildHook(void* self, void* edx, void* buildClass)
            {
                const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
                // Refused before the stock code runs, so nothing is charged.
                // Every stock caller handles a 0 result or ignores it (the
                // rig's BuildGoto); AI callers are never refused here.
                if (TechBuildingRejectsStartBuild(self, buildClass))
                {
                    if (g_Observer)
                        g_Observer(self, buildClass, caller, 0);
                    return 0;
                }
                const unsigned result = g_Original(self, edx, buildClass);
                TechBuildingOnStartBuildResult(self, result);
                if (g_Observer)
                    g_Observer(self, buildClass, caller, result);
                return result;
            }
        }

        bool InstallProducerStartBuildHook()
        {
            if (g_Installed || g_Attempted)
                return g_Installed;

            uint32_t startBuild = 0;
            const HookEngine::EngineRow rows[] = {
                { "ProducerStartBuild", &startBuild },
            };
            // Rows that do not resolve yet (SteamStub still settling) leave a later caller free to retry.
            if (!HookEngine::BindEngineRows("Producer::StartBuild shared detour", rows))
                return false;
            g_Attempted = true;
            g_Installed = InstallInlineDetour32(g_Detour, startBuild, reinterpret_cast<void*>(&StartBuildHook),
                                                sizeof(kStartBuildPrologue), kStartBuildPrologue,
                                                sizeof(kStartBuildPrologue),
                                                reinterpret_cast<void* volatile*>(&g_Original));
            LogShimA(g_Installed ? LogLevel::Info : LogLevel::Warn, "STARTBUILD",
                "Producer::StartBuild shared detour %s at 0x%08X",
                g_Installed ? "installed" : "failed", static_cast<unsigned>(startBuild));
            return g_Installed;
        }

        void SetProducerStartBuildObserver(ProducerStartBuildObserver observer)
        {
            g_Observer = observer;
        }
    }
}
