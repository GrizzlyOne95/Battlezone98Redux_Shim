// cheat_free_build_player_only.cpp
// BZR Open Shim - the bzfree cheat makes builds free for the player's team only
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Stock BuildScrapCost 0x004E1B90 and BuildPilotCost 0x004E1C10 return 0 for
// every team while bzfree is on. The AIP planner still debits the full cost
// from its private credit (FUN_0068ff30), and credit is only earned when team
// scrap actually rises (Team::AddScrap FUN_005e1010). An AI that no longer
// spends scrap sits at its cap, earns nothing, runs out of credit and stops
// building for good.
//
// Only the cheat-test call inside each function is redirected, so the entry
// detour UnitLoadouts puts on BuildScrapCost is not affected.

#include "cheat_free_build_player_only.h"

#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <cstdint>

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "cheats";
        // Both rows start at the local-team call: call (5), mov [ebp-n],eax (3),
        // then the cheat-test call.
        constexpr uint32_t kCheatCallOffset = 8;

        uint32_t g_FreeBuildCheatOn = 0;

#if defined(_M_IX86)
        // Entered in place of FUN_004E0150 from both cost functions.
        // eax = local team (just returned by FUN_00461430 and stored; the store
        // leaves it intact), [ebp+8] = team being charged (caller's frame).
        // Returns eax = 1 when the build is free; the caller tests eax and
        // relies on no other register.
        __declspec(naked) void FreeBuildForPlayerThunk()
        {
            __asm
            {
                cmp eax, dword ptr [ebp + 8]
                jne notPlayer
                jmp dword ptr [g_FreeBuildCheatOn]
            notPlayer:
                xor eax, eax
                ret
            }
        }
#endif
    }

    void InitializeCheatFreeBuildPlayerOnly()
    {
#if defined(_M_IX86)
        uint32_t scrapRow = 0;
        uint32_t pilotRow = 0;
        const HookEngine::EngineRow rows[] = {
            { "FreeBuildCheatOn", &g_FreeBuildCheatOn },
            { "BuildScrapCostCheatTest", &scrapRow },
            { "BuildPilotCostCheatTest", &pilotRow },
        };
        if (!HookEngine::BindEngineRows("CheatFreeBuildPlayerOnly", rows))
        {
            LogShimA(LogLevel::Warn, kComponent, "[CheatFreeBuild] stands down: engine rows did not bind");
            return;
        }
        const uintptr_t thunk = reinterpret_cast<uintptr_t>(&FreeBuildForPlayerThunk);
        const uint32_t scrapCall = scrapRow + kCheatCallOffset;
        const uint32_t pilotCall = pilotRow + kCheatCallOffset;
        const bool scrap = Hooks::RedirectCallTarget(scrapCall, g_FreeBuildCheatOn, thunk);
        const bool pilot = scrap && Hooks::RedirectCallTarget(pilotCall, g_FreeBuildCheatOn, thunk);
        if (!pilot)
        {
            // Both or neither.
            if (scrap)
                Hooks::RedirectCallTarget(scrapCall, thunk, g_FreeBuildCheatOn);
            LogShimA(LogLevel::Warn, kComponent, "[CheatFreeBuild] stands down: call redirect failed");
            return;
        }
        LogShimA(LogLevel::Info, kComponent,
                 "[CheatFreeBuild] installed: bzfree is free for the player's team only (0x%08X, 0x%08X)",
                 scrapCall, pilotCall);
#endif
    }
}
