// remote_building_health.cpp
// BZR Open Shim - keep current health right on other players' buildings (#1924)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// The update of a building owned by another machine carries only the health
// ratio. Stock stores the ratio and leaves current health at the full value the
// building was created with, so Lua GetCurHealth reports full health. The craft
// update (0x004AE3B0) computes current health from the ratio; buildings now do
// the same. Found and diagnosed in Battlezone 1.5 by GoombaBZ.
//
// Sites, GOG Redux 2.2.301, both `mov [ecx+0x1E8],eax` (6 bytes):
//   0x0047FAB7  Building::UnPackTempState (0x0047FAA0), the regular update
//   0x0047FB27  Building::UnPackPermState (0x0047FB10), the first one
// Entry contract, the same at both (read from the bytes before the site):
//   ecx  the object's DistributedObject part, object + 0x18 (from [ebp-4])
//   eax  the received ratio, a float's bits
// The next instructions reload ecx from [ebp-4] and xmm0 from memory, compare
// (so no flags are live), and never read eax or edx before writing them. No
// branch in either function lands inside the 6 bytes. Each site becomes
// `call thunk; nop`, and the thunk runs the replaced store first.
//
// Nothing is sent: only the local copy's current health changes. The owner's
// machine never takes this path for its own building.
//
// A repair depot (RepairDepot::Simulate 0x005B9540) heals the nearest friendly
// object whose current health is below the maximum, on every machine and only on
// that machine's copy. Stock never picks another player's building, because its
// current health reads full, and the owner's machine heals it. With the health
// corrected, the depot would heal that building (or the depot itself, if another
// player owns it) before this player's own unit. So its check (the call at
// 0x005B9720, thiscall, object in ecx, float in ST0) goes on seeing such a
// building as full, and depots repair in the same order as in stock.

#include "remote_building_health.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "remote_building_health_policy.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "bldhealth";
        constexpr uint32_t kSiteLength = 6;

        // From object + 0x18, so object + 0x204 and + 0x208.
        constexpr size_t kCurHealth = 0x1EC;
        constexpr size_t kMaxHealth = 0x1F0;
        // The DistributedObject part of an object: its vtable, and the byte that
        // DistributedObject::IsRemote (0x004B9830) compares with 2.
        constexpr size_t kDistributed = 0x18;
        constexpr size_t kOwnership = 0x68;
        constexpr uint8_t kRemote = 2;
        constexpr size_t kUnPackTempStateSlot = 0x40;

        std::atomic<bool> g_Done{ false };
        uint32_t g_BuildingUpdate = 0; // Building::UnPackTempState

        void __cdecl SetCurrentHealth(uint8_t* distributed, float ratio)
        {
            auto* const current = reinterpret_cast<float*>(distributed + kCurHealth);
            const float maxHealth = *reinterpret_cast<const float*>(distributed + kMaxHealth);
            *current = RemoteBuildingCurrentHealth(*current, ratio, maxHealth);
        }

        __declspec(naked) void StoreRatioThunk()
        {
            __asm
            {
                mov dword ptr [ecx + 0x1E8], eax    // the replaced store
                push eax                            // ratio
                push ecx                            // object + 0x18
                call SetCurrentHealth
                add esp, 8
                ret
            }
        }

        // The depot's read of current health. Only an object that takes its
        // updates through the hooked building function gets the stock answer.
        float __fastcall DepotCurrentHealth(const uint8_t* object)
        {
            const uint8_t* const distributed = object + kDistributed;
            if (distributed[kOwnership] == kRemote)
            {
                const auto* const vtable = *reinterpret_cast<const uint8_t* const*>(distributed);
                if (*reinterpret_cast<const uint32_t*>(vtable + kUnPackTempStateSlot) == g_BuildingUpdate)
                    return *reinterpret_cast<const float*>(distributed + kMaxHealth);
            }
            return *reinterpret_cast<const float*>(distributed + kCurHealth);
        }

        bool WriteCall(uint32_t site)
        {
            uint8_t patch[kSiteLength] = { 0xE8, 0, 0, 0, 0, 0x90 };
            const int32_t rel =
                static_cast<int32_t>(reinterpret_cast<uintptr_t>(&StoreRatioThunk) - (site + 5));
            std::memcpy(patch + 1, &rel, sizeof(rel));
            return HookEngine::WriteMemory(site, patch, sizeof(patch));
        }
    }

    void InitializeRemoteBuildingHealth()
    {
        if (g_Done.exchange(true))
            return;
        if (EnvFlagEnabled("OPENSHIM_DISABLE_REMOTE_BUILDING_HEALTH"))
        {
            LogShimA(LogLevel::Info, kComponent, "[RemoteBuildingHealth] disabled by environment");
            return;
        }

        uint32_t update = 0, first = 0, depotCall = 0, getHealth = 0;
        const HookEngine::EngineRow rows[] = {
            { "BuildingUpdateStoreHealthRatio", &update },
            { "BuildingFirstUpdateStoreHealthRatio", &first },
            { "BuildingUnPackTempState", &g_BuildingUpdate },
            { "RepairDepotCurrentHealthCall", &depotCall },
            { "HudFadeHealth", &getHealth }, // GameObject::GetCurHealth
        };
        if (!HookEngine::BindEngineRows("Remote building health", rows))
            return; // BindEngineRows logged which row failed

        // First, since on its own it changes nothing.
        if (!Hooks::RedirectCallTarget(depotCall, getHealth,
                                       reinterpret_cast<uintptr_t>(&DepotCurrentHealth)))
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[RemoteBuildingHealth] stands down: call at 0x%08X does not target 0x%08X",
                     depotCall, getHealth);
            return;
        }

        uint8_t stockStore[kSiteLength];
        std::memcpy(stockStore, reinterpret_cast<const void*>(static_cast<uintptr_t>(update)),
                    sizeof(stockStore));
        if (!WriteCall(update))
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[RemoteBuildingHealth] stands down: 0x%08X could not be written", update);
            return;
        }
        if (!WriteCall(first))
        {
            HookEngine::WriteMemory(update, stockStore, sizeof(stockStore));
            LogShimA(LogLevel::Warn, kComponent,
                     "[RemoteBuildingHealth] stands down: 0x%08X could not be written (0x%08X restored)",
                     first, update);
            return;
        }
        LogShimA(LogLevel::Info, kComponent, "[RemoteBuildingHealth] installed at 0x%08X and 0x%08X, depot check 0x%08X",
                 update, first, depotCall);
    }
}
