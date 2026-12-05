// career_accuracy.cpp
// Career weapon accuracy (issue #1109). See include/career_accuracy.h and
// Docs/CAREER_ACCURACY.md for the seams and the counting rules.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#include "career_accuracy.h"
#include "career_accuracy_policy.h"
#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_object_layout.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"
#include "BZROpenShim.h"
#include "shim_log.h"

#include <Windows.h>
#include <intrin.h>

#if !defined(_MSC_VER) || !defined(_M_IX86)
#error Career accuracy seams require MSVC x86
#endif

namespace BZROpenShim::CareerAccuracy
{
    namespace
    {
        using namespace Hooks;
        using Factory = void*(__thiscall*)(void* ordnanceClass, void* matrix, void* ownerObj76);

        // Ordnance OBJ76 class_id at +0x84 (set by the ordnance factory and
        // ExplosionClass::Build); the ordnance OBJ76 keeps its Ordnance at +0x88.
        constexpr uint8_t kClassOrdnance = 0x33;
        constexpr uint8_t kClassExplosion = 0x34;
        constexpr size_t kObj76ClassId = 0x84;
        constexpr size_t kObj76Owner = 0x88;
        constexpr size_t kDamageValue = 0x0C; // DAMAGE {damager, source, flags, float value}
        constexpr uint64_t kFlushIntervalMs = 10000;

        ShotLedger<256> g_ledger;
        bool g_installed = false;
        bool g_active = false;
        int g_childDepth = 0;
        uint64_t g_nextInstall = 0;
        uint64_t g_nextFlush = 0;
        volatile LONG g_pendingFired = 0;
        volatile LONG g_pendingHit = 0;
        // A few decision lines per mission, then silence.
        volatile LONG g_shotLogBudget = 4;
        volatile LONG g_hitLogBudget = 4;

        uint32_t g_factoryAddr = 0;
        uint32_t g_simulateCall = 0;
        // Ordnance factory calls that build children, mines or network copies.
        uint32_t g_excludedCalls[4] = {};
        uintptr_t g_excludedReturns[5] = {};
        // Callers that may fire a weapon: the game image, and this module's
        // Cannon/MachineGun shot bridge. Other modules (EXU's Lua
        // BuildOrdnance) spawn rounds no trigger fired.
        uintptr_t g_exeBegin = 0, g_exeEnd = 0, g_selfBegin = 0, g_selfEnd = 0;
        InlineDetour32 g_factoryDetour;
        // Published by InstallInlineDetour32 before the jump is written.
        void* volatile g_factoryTrampoline = nullptr;
    }

    // Read by the thunk; the ordnance whose Simulate is running, else null.
    // Sim thread only.
    void* g_currentOrdnance = nullptr;

    namespace
    {
        // Replaces `mov eax,[edx+10h]; call eax` (5 bytes) in
        // Ordnance::SimulateAll: ECX = ordnance, EDX = its vtable, one float
        // stack argument, callee RET 4. EAX (the callee's result) is kept.
        __declspec(naked) void SimulateCallThunk()
        {
            __asm
            {
                mov dword ptr [g_currentOrdnance], ecx
                push dword ptr [esp + 4]
                call dword ptr [edx + 10h]
                mov dword ptr [g_currentOrdnance], 0
                ret 4
            }
        }

        bool IsExcludedCaller(uintptr_t returnAddress) noexcept
        {
            const bool fromExe = returnAddress >= g_exeBegin && returnAddress < g_exeEnd;
            const bool fromSelf = returnAddress >= g_selfBegin && returnAddress < g_selfEnd;
            if (!fromExe && !fromSelf) return true;
            for (uintptr_t excluded : g_excludedReturns)
                if (returnAddress == excluded) return true;
            return false;
        }

        bool ModuleRange(HMODULE module, uintptr_t& begin, uintptr_t& end) noexcept
        {
            if (!module) return false;
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
                reinterpret_cast<const uint8_t*>(module) + dos->e_lfanew);
            begin = reinterpret_cast<uintptr_t>(module);
            end = begin + nt->OptionalHeader.SizeOfImage;
            return true;
        }

        void NoteCreated(void* ordnance, void* ownerObj76, uintptr_t returnAddress) noexcept
        {
            if (!g_active || !ordnance) return;
            // Pooled: this pointer may have been one of the player's rounds.
            g_ledger.Forget(reinterpret_cast<uintptr_t>(ordnance));
            if (g_childDepth > 0 || !ownerObj76 || IsExcludedCaller(returnAddress)) return;
            int team = -1;
            __try
            {
                const int player = g_BzrFn_GetPlayerHandle();
                if (!player) return;
                void* const owner = g_BzrFn_ResolveObj76GameObject(ownerObj76);
                if (!owner || owner != GameObjectFromHandleGog(player)) return;
                team = *reinterpret_cast<const int*>(
                    static_cast<const uint8_t*>(owner) + ObjectLayout::kGameObjectActualTeam);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return; }
            g_ledger.Record(reinterpret_cast<uintptr_t>(ordnance), reinterpret_cast<uintptr_t>(ownerObj76), team);
            InterlockedIncrement(&g_pendingFired);
            if (InterlockedDecrement(&g_shotLogBudget) >= 0)
                Log(L"[CAREER] Accuracy shot recorded ord=%p caller=0x%08X team=%d\n",
                    ordnance, static_cast<unsigned>(returnAddress), team);
        }

        void* __fastcall FactoryHook(void* ordnanceClass, void*, void* matrix, void* ownerObj76)
        {
            const uintptr_t returnAddress = reinterpret_cast<uintptr_t>(_ReturnAddress());
            void* const ordnance = reinterpret_cast<Factory>(g_factoryTrampoline)(ordnanceClass, matrix, ownerObj76);
            NoteCreated(ordnance, ownerObj76, returnAddress);
            return ordnance;
        }

        bool Install()
        {
            // Bound once: the simulate-call row no longer matches after the
            // thunk is written. Retried until it binds (SteamStub pages).
            static bool bound = false;
            if (!bound) bound = [] {
                const HookEngine::EngineRow rows[] = {
                    {"CareerAccuracyOrdnanceFactory", &g_factoryAddr},
                    {"CareerAccuracySimulateCall", &g_simulateCall},
                    {"CareerAccuracyFlareMineBuild", &g_excludedCalls[0]},
                    {"CareerAccuracyReceiveBuild", &g_excludedCalls[1]},
                    {"CareerAccuracyPopperChildBuild", &g_excludedCalls[2]},
                    {"CareerAccuracyQuakeChildBuild", &g_excludedCalls[3]},
                };
                return HookEngine::BindEngineRows("Career accuracy", rows);
            }();
            if (!bound || !g_BzrFn_GetPlayerHandle || !g_BzrFn_ResolveObj76GameObject) return false;
            for (size_t i = 0; i < 4; ++i)
            {
                // Each excluded site must still call the factory itself.
                if (ResolveRel32Target(reinterpret_cast<uint8_t*>(g_excludedCalls[i])) != g_factoryAddr) return false;
                g_excludedReturns[i] = g_excludedCalls[i] + 5;
            }
            // SprayBuilding payload call 0x005DAB73. Optional: once the
            // splinter payload fix has redirected it the row no longer
            // matches, and that fix's bridge opens a ChildOrdnanceScope.
            if (const uint32_t spray = HookEngine::EngineAddress("CareerAccuracySprayPayloadBuild"))
                if (ResolveRel32Target(reinterpret_cast<uint8_t*>(spray)) == g_factoryAddr)
                    g_excludedReturns[4] = spray + 5;
            HMODULE self = nullptr;
            if (!ModuleRange(GetModuleHandleW(nullptr), g_exeBegin, g_exeEnd) ||
                !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(&ModuleRange), &self) ||
                !ModuleRange(self, g_selfBegin, g_selfEnd))
                return false;

            // The thunk goes in first: without the factory detour nothing is
            // recorded, so a thunk alone only costs one store per round.
            static const uint8_t kSimulateCall[] = {0x8B, 0x42, 0x10, 0xFF, 0xD0};
            HookEngine::CodePatchLock lock;
            const auto* site = reinterpret_cast<const uint8_t*>(g_simulateCall);
            if (site[0] != 0xE8 || ResolveRel32Target(const_cast<uint8_t*>(site)) !=
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&SimulateCallThunk)))
            {
                if (memcmp(site, kSimulateCall, sizeof(kSimulateCall)) != 0) return false;
                uint8_t call[5] = {0xE8};
                const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&SimulateCallThunk)) -
                    static_cast<int32_t>(g_simulateCall + 5);
                memcpy(call + 1, &rel, sizeof(rel));
                if (!HookEngine::WriteMemory(g_simulateCall, call, sizeof(call))) return false;
            }
            static const uint8_t kFactoryPrologue[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10};
            if (!InstallInlineDetour32(g_factoryDetour, g_factoryAddr, reinterpret_cast<void*>(&FactoryHook),
                    sizeof(kFactoryPrologue), kFactoryPrologue, sizeof(kFactoryPrologue), &g_factoryTrampoline))
                return false;
            Log(L"[CAREER] Accuracy seams installed (factory 0x%08X, simulate call 0x%08X)\n",
                g_factoryAddr, g_simulateCall);
            return true;
        }

        void Flush()
        {
            const LONG fired = InterlockedExchange(&g_pendingFired, 0);
            const LONG hit = InterlockedExchange(&g_pendingHit, 0);
            if (fired <= 0 && hit <= 0) return;
            RecordCareerAccuracy(fired, hit);
            Log(L"[CAREER] Accuracy flushed fired=%ld hit=%ld\n", fired, hit);
        }
    }

    bool WantsDamage() noexcept
    {
        return IsCareerStatsTrackingEnabled() && IsCompatibleGameVersion();
    }

    void Tick()
    {
        const uint64_t now = GetTickCount64();
        if (!WantsDamage())
        {
            g_active = false;
        }
        else
        {
            if (!g_installed && now >= g_nextInstall)
            {
                g_nextInstall = now + 1000;
                g_installed = Install();
            }
            g_active = g_installed;
        }
        if (now >= g_nextFlush)
        {
            g_nextFlush = now + kFlushIntervalMs;
            Flush();
        }
    }

    void NoteDamage(const void* object, const void* damage, TeamAllied allied) noexcept
    {
        if (!g_active || !object || !damage) return;
        uintptr_t ordnance = 0, damager = 0;
        int victimTeam = -1;
        __try
        {
            const auto* fields = static_cast<const uint8_t* const*>(damage);
            const uint8_t* const source = fields[1];
            damager = reinterpret_cast<uintptr_t>(fields[0]);
            if (!damager || !source || reinterpret_cast<uintptr_t>(source) == damager) return; // collision
            if (!(*reinterpret_cast<const float*>(static_cast<const uint8_t*>(damage) + kDamageValue) > 0.0f)) return;
            const uint8_t classId = source[kObj76ClassId];
            if (classId == kClassOrdnance)
            {
                ordnance = *reinterpret_cast<const uintptr_t*>(source + kObj76Owner);
                if (!g_ledger.Contains(ordnance)) ordnance = reinterpret_cast<uintptr_t>(g_currentOrdnance);
            }
            else if (classId == kClassExplosion)
            {
                // A splash is applied inside the round's own Simulate/Hit.
                ordnance = reinterpret_cast<uintptr_t>(g_currentOrdnance);
            }
            if (!g_ledger.Contains(ordnance)) return;
            victimTeam = *reinterpret_cast<const int*>(
                static_cast<const uint8_t*>(object) + ObjectLayout::kGameObjectActualTeam);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return; }
        const bool related = allied && victimTeam > 0 && victimTeam < 16 && allied(victimTeam);
        const Credit credit = g_ledger.TryCredit(ordnance, damager, victimTeam, related);
        if (credit == Credit::Credited) InterlockedIncrement(&g_pendingHit);
        if (InterlockedDecrement(&g_hitLogBudget) >= 0)
            Log(L"[CAREER] Accuracy damage from recorded shot ord=%p victimTeam=%d via=%ls credit=%d\n",
                reinterpret_cast<void*>(ordnance), victimTeam,
                ordnance == reinterpret_cast<uintptr_t>(g_currentOrdnance) ? L"simulate" : L"source", static_cast<int>(credit));
    }

    ChildOrdnanceScope::ChildOrdnanceScope() noexcept { ++g_childDepth; }
    ChildOrdnanceScope::~ChildOrdnanceScope() { --g_childDepth; }

    void ResetMission() noexcept
    {
        g_ledger.Clear();
        g_currentOrdnance = nullptr;
        InterlockedExchange(&g_shotLogBudget, 4);
        InterlockedExchange(&g_hitLogBudget, 4);
    }

    void FlushToCareer()
    {
        Flush();
        g_nextFlush = GetTickCount64() + kFlushIntervalMs;
    }
}
