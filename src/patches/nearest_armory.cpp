// nearest_armory.cpp
// BZR Open Shim - [Gameplay] NearestArmoryPods, default OFF. Repair and ammo
// pods come from the unit's nearest free Armory.
//
// Stock only knows the Armory in team slot 3. A team with a second one never
// gets a pod from it, however close it stands and however busy the first is.
// The option changes where stock looks, not what it does then: cost, wait and
// launch stay the engine's own.
//
//   * Four calls to Team::GetSlot(3): the player's Get Repair / Get Reload
//     orders, and the start of the repair and reload tasks AI units use.
//   * Two reads of the target's team slot, later in those tasks: stock sends
//     the pod order only when it is 3 and otherwise walks the unit to the
//     target as if it were a depot.
//   * RtsAutoResupply asks NearestServiceArmory() for its direct pods.
//
// Choice: the nearest deployed Armory of the team that has no order and passes
// the engine's own "can launch this pod" test; else the nearest deployed one
// (the caller waits for it, or drops it, as stock does); else slot 3. With one
// Armory the answer is always the stock one. In co-op an Armory another
// machine owns is never picked, since only its owner can command it.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "coop_gameplay_gate.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"

#include <Windows.h>
#include <cstddef>
#include <cstdint>

namespace BZROpenShim::Hooks
{
    namespace
    {
        constexpr int kArmorySlot = 3;
        constexpr size_t kOwnershipOffset = 0x80;
        constexpr uint8_t kRemoteCopy = 2;
        constexpr size_t kCommandOffset = 0xCC;
        constexpr size_t kPosXOffset = 0x108;
        constexpr size_t kPosZOffset = 0x110;
        constexpr size_t kTeamPtrOffset = 0x17C;
        constexpr size_t kTeamSlotOffset = 0x178;
        constexpr size_t kArmoryStateOffset = 0x228;
        constexpr int kArmoryDeployed = 2;
        constexpr size_t kMaxListed = 8192; // a larger list is not believed

        using FnCanLaunch = bool(__thiscall*)(void* armory);

        uint32_t g_ArmoryVtable = 0;
        uint32_t g_CanRepair = 0;
        uint32_t g_CanReload = 0;
        uint32_t g_ObjectList = 0;

        enum class Install { NotTried, Ready, Failed };
        Install g_Install = Install::NotTried;
        bool g_ConfigRead = false;
        bool g_Enabled = false;
        volatile bool g_Active = false;
        LONG g_LogBudget = 40;

        template <typename T>
        T Field(const void* obj, size_t offset)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(obj) + offset);
        }

        void* Choose(void* team, void* unit, void* stock, bool repair)
        {
            void* best = nullptr;
            __try
            {
                const uint8_t* const vec = *reinterpret_cast<uint8_t* const*>(static_cast<uintptr_t>(g_ObjectList));
                if (!vec || !unit || !team)
                    return stock;
                void* const* const first = Field<void* const*>(vec, 0);
                void* const* const last = Field<void* const*>(vec, 4);
                if (!first || last < first || static_cast<size_t>(last - first) > kMaxListed)
                    return stock;
                const FnCanLaunch canLaunch = reinterpret_cast<FnCanLaunch>(
                    static_cast<uintptr_t>(repair ? g_CanRepair : g_CanReload));
                const float ux = Field<float>(unit, kPosXOffset);
                const float uz = Field<float>(unit, kPosZOffset);
                bool bestFree = false;
                float bestD2 = 0.0f;
                for (void* const* it = first; it != last; ++it)
                {
                    void* const obj = *it;
                    if (!obj || Field<uint32_t>(obj, 0) != g_ArmoryVtable ||
                        Field<void*>(obj, kTeamPtrOffset) != team ||
                        Field<uint8_t>(obj, kOwnershipOffset) == kRemoteCopy ||
                        Field<int>(obj, kArmoryStateOffset) != kArmoryDeployed)
                        continue;
                    const bool free = Field<int>(obj, kCommandOffset) == 0 && canLaunch(obj);
                    const float dx = Field<float>(obj, kPosXOffset) - ux;
                    const float dz = Field<float>(obj, kPosZOffset) - uz;
                    const float d2 = dx * dx + dz * dz;
                    if (!best || (free && !bestFree) || (free == bestFree && d2 < bestD2))
                    {
                        best = obj;
                        bestFree = free;
                        bestD2 = d2;
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return stock;
            }
            if (!best)
                return stock;
            if (best != stock && InterlockedDecrement(&g_LogBudget) >= 0)
                Log(L"[ARMORY] %hs pod for 0x%08X: armory 0x%08X instead of 0x%08X\n", repair ? "repair" : "ammo",
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(unit)),
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(best)),
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(stock)));
            return best;
        }

        // process = the unit's running task; its unit is at +0x34.
        void* __cdecl LookupRepair(void* team, void* process)
        {
            return NearestServiceArmory(team, Field<void*>(process, 0x34), Field<void*>(team, kArmorySlot * 4), true);
        }

        void* __cdecl LookupReload(void* team, void* process)
        {
            return NearestServiceArmory(team, Field<void*>(process, 0x34), Field<void*>(team, kArmorySlot * 4), false);
        }

        // Stand in for Team::GetSlot at the four sites. Entry, read from the
        // code before each call: ecx = Team*, [esp+4] = 3 (callee pops it),
        // ebp = the caller's frame, which keeps the task at [ebp-0x10] (repair
        // and reload tasks) or [ebp-4] (the player's orders). Result in eax;
        // the callers reload ecx and edx.
#define OPENSHIM_ARMORY_LOOKUP(name, slot, target)                                                                     \
        __declspec(naked) void name()                                                                                  \
        {                                                                                                              \
            __asm mov eax, [ebp - slot]                                                                                \
            __asm push eax                                                                                             \
            __asm push ecx                                                                                             \
            __asm call target                                                                                          \
            __asm add esp, 8                                                                                           \
            __asm ret 4                                                                                                \
        }
        OPENSHIM_ARMORY_LOOKUP(TaskRepairLookup, 0x10, LookupRepair)
        OPENSHIM_ARMORY_LOOKUP(TaskReloadLookup, 0x10, LookupReload)
        OPENSHIM_ARMORY_LOOKUP(OrderRepairLookup, 4, LookupRepair)
        OPENSHIM_ARMORY_LOOKUP(OrderReloadLookup, 4, LookupReload)
#undef OPENSHIM_ARMORY_LOOKUP

        // Stands in for the target's team slot getter (thiscall, no arguments).
        int __fastcall TargetSlot(void* target)
        {
            if (g_Active && Field<uint32_t>(target, 0) == g_ArmoryVtable)
                return kArmorySlot;
            return Field<int>(target, kTeamSlotOffset);
        }

        bool InstallCalls()
        {
            uint32_t getSlot = 0, slotOf = 0;
            uint32_t at[6] = {};
            const HookEngine::EngineRow rows[] = {
                { "ArmoryVtable", &g_ArmoryVtable },
                { "ArmoryCanLaunchRepair", &g_CanRepair },
                { "ArmoryCanLaunchReload", &g_CanReload },
                { "TeamGetSlot", &getSlot },
                { "HudFadeGetMaxPilots", &slotOf }, // the shared [this+0x178] getter
                { "RepairTaskTargetSlotCall", &at[0] },
                { "ReloadTaskTargetSlotCall", &at[1] },
                { "RepairTaskArmoryCall", &at[2] },
                { "ReloadTaskArmoryCall", &at[3] },
                { "RepairOrderArmoryCall", &at[4] },
                { "ReloadOrderArmoryCall", &at[5] },
            };
            if (!HookEngine::BindEngineRows("Nearest armory pods", rows) ||
                !VtableTypeNameMatches(g_ArmoryVtable, ".?AVArmory@@"))
                return false;
            g_ObjectList = HookEngine::ResolveNamedAddress("GameObject::objectList");
            if (!g_ObjectList)
                return false;
            const uintptr_t to[6] = {
                reinterpret_cast<uintptr_t>(&TargetSlot),        reinterpret_cast<uintptr_t>(&TargetSlot),
                reinterpret_cast<uintptr_t>(&TaskRepairLookup),  reinterpret_cast<uintptr_t>(&TaskReloadLookup),
                reinterpret_cast<uintptr_t>(&OrderRepairLookup), reinterpret_cast<uintptr_t>(&OrderReloadLookup),
            };
            for (int i = 0; i < 6; ++i)
            {
                if (RedirectCallTarget(at[i], i < 2 ? slotOf : getSlot, to[i]))
                    continue;
                while (--i >= 0)
                    RedirectCallTarget(at[i], to[i], i < 2 ? slotOf : getSlot);
                return false;
            }
            return true;
        }
    }

    void* NearestServiceArmory(void* team, void* unit, void* stock, bool repair)
    {
        return g_Active ? Choose(team, unit, stock, repair) : stock;
    }

    void ResetNearestArmory()
    {
        bool value = false;
        g_Enabled = TryGetUserConfigBool("Gameplay", "NearestArmoryPods", value) && value;
        g_ConfigRead = true;
        g_LogBudget = 40;
    }

    // The calls are redirected the first time the option is wanted and then
    // stay; while inactive they return what stock returns.
    void RefreshNearestArmory()
    {
        if (!g_ConfigRead)
            ResetNearestArmory();
        const bool want = g_Enabled && CoopGameplay::LocalAllowed();
        if (want && g_Install == Install::NotTried)
        {
            g_Install = InstallCalls() ? Install::Ready : Install::Failed;
            if (g_Install == Install::Failed)
            {
                Log(L"[ARMORY] the code is not as expected; pods stay stock\n");
                MarkOptionHookFailed("NearestArmoryPods",
                                     "Unavailable: nearest armory pods did not hook on this game build (see openshim.log).");
            }
        }
        const bool active = want && g_Install == Install::Ready;
        if (active != g_Active)
        {
            g_Active = active;
            Log(L"[ARMORY] nearest armory pods %hs\n", active ? "on" : "off (stock)");
        }
    }
}
