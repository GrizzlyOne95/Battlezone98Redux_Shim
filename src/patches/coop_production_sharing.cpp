// Mission-scoped co-op resource sharing. When every human player opts in,
// teams 1-4 share the Team1 Team pointer, so stock scrap/pilot setters,
// spend checks and HUD reads operate on one pool.

#include "bzr_hooks.h"
#include "coop_production_sharing_policy.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "game_state.h"
#include "bzr_hooks_internal.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstring>
#include <cstdarg>

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = CoopProductionSharingPolicy;
        using namespace Hooks;
        constexpr const char* kLogComponent = "coopprod";

        void LogCoop(const wchar_t* fmt, ...)
        {
            va_list args;
            va_start(args, fmt);
            LogShimVW(LogLevel::Info, kLogComponent, fmt, args);
            va_end(args);
        }

        std::atomic<bool> g_MissionAllowsNetwork{ false };
        bool g_ConfigBound = false;
        uint32_t g_TeamPointerTable = 0;
        bool g_Applied = false;
        uint32_t g_OriginalPointers[Policy::kHumanTeamMax + 1] = {};

        bool ReadTeamPointer(int team, uint32_t& pointer)
        {
            if (!g_ConfigBound || team < 1 || team > Policy::kHumanTeamMax)
                return false;
            __try
            {
                pointer = *reinterpret_cast<const uint32_t*>(g_TeamPointerTable + team * sizeof(uint32_t));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool BindTeamPointerTable()
        {
            if (g_ConfigBound)
                return true;
            const HookEngine::EngineRow rows[] = {
                { "TeamPointerTable", &g_TeamPointerTable },
            };
            g_ConfigBound = HookEngine::BindEngineRows("Co-op production sharing", rows);
            if (!g_ConfigBound)
                LogCoop(L"[COOPPROD] team pointer table unavailable; sharing stays off\n");
            return g_ConfigBound;
        }

        void Apply()
        {
            if (g_Applied || !BindTeamPointerTable())
                return;
            uint32_t team1 = 0;
            if (!ReadTeamPointer(1, team1) || team1 == 0)
                return;

            __try
            {
                for (int team = 1; team <= Policy::kHumanTeamMax; ++team)
                {
                    uint32_t& slot = *reinterpret_cast<uint32_t*>(g_TeamPointerTable + team * sizeof(uint32_t));
                    g_OriginalPointers[team] = slot;
                    slot = team1;
                }
                g_Applied = true;
                LogCoop(L"[COOPPROD] human teams 1-4 share the Team1 pool\n");
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                g_Applied = false;
                LogCoop(L"[COOPPROD] failed to alias human team pointers; sharing stays off\n");
            }
        }

        void Restore()
        {
            if (!g_Applied || !g_ConfigBound)
                return;
            __try
            {
                for (int team = 1; team <= Policy::kHumanTeamMax; ++team)
                {
                    uint32_t& slot = *reinterpret_cast<uint32_t*>(g_TeamPointerTable + team * sizeof(uint32_t));
                    slot = g_OriginalPointers[team];
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                LogCoop(L"[COOPPROD] restore fault; team pointers left unchanged\n");
                return;
            }
            g_Applied = false;
            std::memset(g_OriginalPointers, 0, sizeof(g_OriginalPointers));
            LogCoop(L"[COOPPROD] restored separate human team pools\n");
        }

        void Refresh()
        {
            const bool want = g_MissionAllowsNetwork.load(std::memory_order_acquire) &&
                              !IsSinglePlayerSession();
            if (want)
                Apply();
            else
                Restore();
        }
    }

    void TickCoopProductionSharing()
    {
        if (g_MissionAllowsNetwork.load(std::memory_order_acquire))
            Refresh();
    }

    bool SetCoopProductionSharingNetworkAllowed(bool allowed)
    {
        if (!allowed)
        {
            g_MissionAllowsNetwork.store(false, std::memory_order_release);
            Restore();
            return true;
        }
        if (!BindTeamPointerTable())
            return false;
        g_MissionAllowsNetwork.store(true, std::memory_order_release);
        Refresh();
        return g_Applied;
    }

    void ResetCoopProductionSharing()
    {
        g_MissionAllowsNetwork.store(false, std::memory_order_release);
        Restore();
    }
}
