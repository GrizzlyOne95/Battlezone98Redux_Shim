// multg_spawn_path_guard.cpp
// BZR Open Shim - MultGMission (stock CTF mode, maps named "multG*") spawn
// path crash guard.
//
// Stock (GOG 2.2.301): MultGMission::Init 0x0056E340, MultGMission::Respawn
// 0x0056E6F0 and the round reset in MultGEvent::Execute 0x0056D9E0 each look
// up the team spawn path "team%da" with AiPath::Find 0x00460FC0 (cdecl, one
// name argument, caller pops) and read [path+8] (the point array: x, z) with
// no null check. A map without that path crashes when the mode starts, on
// every respawn and on every round reset. (Flag and powerup paths are safe:
// the build-at-path helper 0x005C8250 skips a missing path.)
//
// Hook: those three call sites (REL32, patches "MultG Team Path Find
// Init/Respawn/Reset") call FindTeamPath instead. A found path is returned
// unchanged. A missing one falls back to the first of team1a..team8a that
// exists, else to a fixed point at the map origin, and is logged (first 16
// fallbacks only). On in every session type: it only replaces a crash.

#include "multg_spawn_path_guard.h"

#include "hook_engine.h"
#include "patcher.h"

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace BZROpenShim
{
    namespace
    {
        using FnFind = void*(__cdecl*)(const char* name);

        FnFind g_Find = nullptr;
        volatile LONG g_Logs = 0;
        constexpr LONG kMaxLogs = 16;

        // Just enough of an AiPath for the three readers: [+8] -> {x, z}.
        struct FallbackPath
        {
            uint32_t unused[2];
            const float* points;
        };
        const float g_OriginPoint[2] = { 0.0f, 0.0f };
        FallbackPath g_OriginPath = { { 0, 0 }, g_OriginPoint };

        void* SafeFind(const char* name)
        {
            __try
            {
                return g_Find(name);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        void* __cdecl FindTeamPath(const char* name)
        {
            if (void* found = SafeFind(name))
                return found;
            char alt[8] = {};
            for (int team = 1; team <= 8; ++team)
            {
                std::snprintf(alt, sizeof(alt), "team%da", team);
                if (void* found = SafeFind(alt))
                {
                    if (InterlockedIncrement(&g_Logs) <= kMaxLogs)
                        Log(L"[MULTG] spawn path '%hs' missing; using '%hs' instead (stock would crash)\n",
                            name ? name : "(null)", alt);
                    return found;
                }
            }
            if (InterlockedIncrement(&g_Logs) <= kMaxLogs)
                Log(L"[MULTG] spawn path '%hs' missing and no teamNa path exists; spawning at the map origin "
                    L"(stock would crash)\n",
                    name ? name : "(null)");
            return &g_OriginPath;
        }
    }

    void* PrepareMultGPathFindHook(uint32_t callAddress)
    {
        void* original = HookEngine::ResolveRelCallTarget(callAddress);
        const uint32_t expected = HookEngine::ResolveNamedAddress("AiPath::Find");
        if (!original || expected == 0 || reinterpret_cast<uintptr_t>(original) != expected)
        {
            Log(L"[MULTG] path-find site 0x%08X calls %p, not AiPath::Find 0x%08X; leaving stock call\n",
                callAddress, original, expected);
            return nullptr;
        }
        g_Find = reinterpret_cast<FnFind>(original);
        return reinterpret_cast<void*>(&FindTeamPath);
    }
}
