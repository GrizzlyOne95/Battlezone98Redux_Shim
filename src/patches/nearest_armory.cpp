// nearest_armory.cpp
// BZR Open Shim - [Gameplay] NearestArmoryPods, default OFF. Repair and ammo
// pods come from the unit's nearest free Armory.
//
// Stock only knows the Armory in team slot 3. A team with a second one never
// gets a pod from it, however close it stands and however busy the first is.
// The option changes where stock looks, not what it does then: cost, wait and
// launch stay the engine's own.
//
//   * Six calls to Team::GetSlot(3): the player's Get Repair / Get Reload
//     orders, and the start of the repair and reload tasks (Scavengers and
//     Tugs have a repair task of their own).
//   * Four reads of the target's team slot, later in those tasks: stock sends
//     the pod order only when it is 3 and otherwise walks the unit to the
//     target as if it were a depot.
//   * Seven calls to Team::GetSlot(3) in the units' order lists, which offer
//     Get Repair and Get Reload only while that Armory can launch a pod.
//   * RtsAutoResupply asks NearestServiceArmory() for its direct pods.
//
// Choice: the nearest deployed Armory of the team that has no order and passes
// the engine's own "can launch this pod" test; else the nearest deployed one
// (the caller waits for it, or drops it, as stock does); else slot 3. With one
// Armory, in slot 3, the answer is always the stock one. In co-op an Armory another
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

        bool IsServiceArmory(const void* obj, const void* team)
        {
            return obj && Field<uint32_t>(obj, 0) == g_ArmoryVtable && Field<void*>(obj, kTeamPtrOffset) == team &&
                   Field<uint8_t>(obj, kOwnershipOffset) != kRemoteCopy &&
                   Field<int>(obj, kArmoryStateOffset) == kArmoryDeployed;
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
                    if (!IsServiceArmory(obj, team))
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

        // The order list only asks whether some Armory can launch a repair pod.
        // It is built per unit, so slot 3 and the last answer's place in the
        // list are tried first, and "none" is kept for a moment.
        void* FindLaunchable(void* team, void* stock)
        {
            static size_t s_hint = 0;
            static void* s_noneTeam = nullptr;
            static DWORD s_noneTick = 0;
            __try
            {
                const FnCanLaunch canLaunch = reinterpret_cast<FnCanLaunch>(static_cast<uintptr_t>(g_CanRepair));
                if (!team || (stock && canLaunch(stock)))
                    return stock;
                const DWORD now = GetTickCount();
                if (team == s_noneTeam && now - s_noneTick < 250)
                    return stock;
                const uint8_t* const vec = *reinterpret_cast<uint8_t* const*>(static_cast<uintptr_t>(g_ObjectList));
                if (!vec)
                    return stock;
                void* const* const first = Field<void* const*>(vec, 0);
                void* const* const last = Field<void* const*>(vec, 4);
                if (!first || last < first || static_cast<size_t>(last - first) > kMaxListed)
                    return stock;
                const size_t count = static_cast<size_t>(last - first);
                if (s_hint < count && IsServiceArmory(first[s_hint], team) && canLaunch(first[s_hint]))
                    return first[s_hint];
                for (size_t i = 0; i < count; ++i)
                {
                    if (!IsServiceArmory(first[i], team) || !canLaunch(first[i]))
                        continue;
                    s_hint = i;
                    return first[i];
                }
                s_noneTeam = team;
                s_noneTick = now;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return stock;
        }

        // Stands in for Team::GetSlot(3) in the order lists: thiscall, one
        // stack argument popped here, as __fastcall does.
        void* __fastcall MenuLookup(void* team, void*, int slot)
        {
            void* const stock = Field<void*>(team, static_cast<size_t>(slot) * 4);
            return g_Active ? FindLaunchable(team, stock) : stock;
        }

        void* __cdecl LookupRepair(void* team, void* unit)
        {
            return NearestServiceArmory(team, unit, Field<void*>(team, kArmorySlot * 4), true);
        }

        void* __cdecl LookupReload(void* team, void* unit)
        {
            return NearestServiceArmory(team, unit, Field<void*>(team, kArmorySlot * 4), false);
        }

        // Stand in for Team::GetSlot at the six order and task sites. Entry,
        // read from the code before each call: ecx = Team*, [esp+4] = 3 (callee
        // pops it), ebp = the caller's frame, which keeps the task at
        // [ebp - frame]; the task keeps its unit at +unit. Result in eax; the
        // callers reload ecx and edx.
#define OPENSHIM_ARMORY_LOOKUP(name, frame, unit, target)                                                              \
        __declspec(naked) void name()                                                                                  \
        {                                                                                                              \
            __asm mov eax, [ebp - frame]                                                                               \
            __asm push dword ptr [eax + unit]                                                                          \
            __asm push ecx                                                                                             \
            __asm call target                                                                                          \
            __asm add esp, 8                                                                                           \
            __asm ret 4                                                                                                \
        }
        OPENSHIM_ARMORY_LOOKUP(TaskRepairLookup, 0x10, 0x34, LookupRepair)
        OPENSHIM_ARMORY_LOOKUP(TaskReloadLookup, 0x10, 0x34, LookupReload)
        OPENSHIM_ARMORY_LOOKUP(ScavengerTaskLookup, 0x10, 0x28, LookupRepair)
        OPENSHIM_ARMORY_LOOKUP(TugTaskLookup, 0x10, 0x20, LookupRepair)
        OPENSHIM_ARMORY_LOOKUP(OrderRepairLookup, 4, 0x34, LookupRepair)
        OPENSHIM_ARMORY_LOOKUP(OrderReloadLookup, 4, 0x34, LookupReload)
#undef OPENSHIM_ARMORY_LOOKUP

        // Stands in for the target's team slot getter (thiscall, no arguments).
        // Not tied to the option, so a task that already waits on another
        // Armory finishes when it is turned off. Stock in a network game that
        // is not co-op: a script's order can name such an Armory itself.
        int __fastcall TargetSlot(void* target)
        {
            if (Field<uint32_t>(target, 0) == g_ArmoryVtable && CoopGameplay::LocalAllowed())
                return kArmorySlot;
            return Field<int>(target, kTeamSlotOffset);
        }

        template <typename Fn>
        uintptr_t At(Fn* function)
        {
            return reinterpret_cast<uintptr_t>(function);
        }

        bool InstallCalls()
        {
            uint32_t getSlot = 0, slotOf = 0;
            struct Site
            {
                const char* row;
                bool targetSlot; // replaces the slot getter, not GetSlot
                uintptr_t to;
                uint32_t at;
            };
            Site sites[] = {
                { "RepairTaskTargetSlotCall", true, At(&TargetSlot), 0 },
                { "ReloadTaskTargetSlotCall", true, At(&TargetSlot), 0 },
                { "ScavengerRepairTaskTargetSlotCall", true, At(&TargetSlot), 0 },
                { "TugRepairTaskTargetSlotCall", true, At(&TargetSlot), 0 },
                { "RepairTaskArmoryCall", false, At(&TaskRepairLookup), 0 },
                { "ReloadTaskArmoryCall", false, At(&TaskReloadLookup), 0 },
                { "ScavengerRepairTaskArmoryCall", false, At(&ScavengerTaskLookup), 0 },
                { "TugRepairTaskArmoryCall", false, At(&TugTaskLookup), 0 },
                { "RepairOrderArmoryCall", false, At(&OrderRepairLookup), 0 },
                { "ReloadOrderArmoryCall", false, At(&OrderReloadLookup), 0 },
                { "HoverCraftMenuArmoryCall", false, At(&MenuLookup), 0 },
                { "ScavengerMenuArmoryCall", false, At(&MenuLookup), 0 },
                { "ApcMenuArmoryCall", false, At(&MenuLookup), 0 },
                { "HowitzerMenuArmoryCall", false, At(&MenuLookup), 0 },
                { "MinelayerMenuArmoryCall", false, At(&MenuLookup), 0 },
                { "TugMenuArmoryCall", false, At(&MenuLookup), 0 },
                { "TurretTankMenuArmoryCall", false, At(&MenuLookup), 0 },
            };
            constexpr int kSites = static_cast<int>(sizeof(sites) / sizeof(sites[0]));
            const HookEngine::EngineRow rows[] = {
                { "ArmoryVtable", &g_ArmoryVtable },
                { "ArmoryCanLaunchRepair", &g_CanRepair },
                { "ArmoryCanLaunchReload", &g_CanReload },
                { "TeamGetSlot", &getSlot },
                { "HudFadeGetMaxPilots", &slotOf }, // the shared [this+0x178] getter
            };
            for (Site& site : sites)
            {
                const HookEngine::EngineRow row[] = { { site.row, &site.at } };
                if (!HookEngine::BindEngineRows("Nearest armory pods", row))
                    return false;
            }
            if (!HookEngine::BindEngineRows("Nearest armory pods", rows) ||
                !VtableTypeNameMatches(g_ArmoryVtable, ".?AVArmory@@"))
                return false;
            g_ObjectList = HookEngine::ResolveNamedAddress("GameObject::objectList");
            if (!g_ObjectList)
                return false;
            for (int i = 0; i < kSites; ++i)
            {
                const uint32_t stock = sites[i].targetSlot ? slotOf : getSlot;
                if (RedirectCallTarget(sites[i].at, stock, sites[i].to))
                    continue;
                while (--i >= 0)
                    RedirectCallTarget(sites[i].at, sites[i].to,
                                       sites[i].targetSlot ? slotOf : getSlot);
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
    // stay; while inactive they return what stock returns, except TargetSlot.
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
