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
        constexpr int kMaxInstallAttempts = 5;
        int g_installAttempts = 0;
        uint64_t g_nextFlush = 0;
        volatile LONG g_pendingFired = 0;
        volatile LONG g_pendingHit = 0;
        volatile LONG g_pendingSnipes = 0;
        TeamAllied g_allied = nullptr;
        // Snipe seam (optional: accuracy runs without it).
        uint32_t g_snipeCall = 0;
        uint32_t g_shellLocalPin = 0;
        bool g_snipeInstalled = false;
        // DistributedObject::IsRemote, the stock target of the snipe call.
        uintptr_t g_isRemote = 0;
        constexpr size_t kGameObjectPilot = 0xEC; // non-zero while a pilot is aboard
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
        // The previous value is saved and put back, so a nested Simulate
        // leaves the outer round named. Stack at the inner push: [esp] =
        // saved value, [esp+4] = our return address, [esp+8] = dt.
        __declspec(naked) void SimulateCallThunk()
        {
            __asm
            {
                push dword ptr [g_currentOrdnance]
                mov dword ptr [g_currentOrdnance], ecx
                push dword ptr [esp + 8]
                call dword ptr [edx + 10h]
                pop dword ptr [g_currentOrdnance]
                ret 4
            }
        }

        bool AlliedTeam(int team) noexcept
        {
            const TeamAllied allied = g_allied;
            return allied && team > 0 && team < 16 && allied(team);
        }

        // SniperShell::Hit after its snipe vcall (vtable+0x78, ExplodePilot)
        // returned: victimDo is the victim's distributedObject (complete
        // GameObject + 0x18), shell the SniperShell (Hit's `this`).
        void __cdecl NoteSnipe(const uint8_t* victimDo, uintptr_t shell) noexcept
        {
            if (!g_active || !victimDo) return;
            const ShotRecord* shot = g_ledger.Find(shell);
            if (!shot) return; // not one of the player's rounds
            int victimTeam = -1;
            __try
            {
                const uint8_t* const victim = victimDo - 0x18;
                // The vcall's effect is not re-checked by Hit: require the
                // pilot to be gone.
                if (*reinterpret_cast<const uintptr_t*>(victim + kGameObjectPilot) != 0) return;
                victimTeam = *reinterpret_cast<const int*>(victim + ObjectLayout::kGameObjectActualTeam);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return; }
            const Credit credit = ClassifyVictim(victimTeam, shot->team, AlliedTeam(victimTeam));
            if (credit == Credit::Credited) InterlockedIncrement(&g_pendingSnipes);
            Log(L"[CAREER] Sniper snipe by recorded shot ord=%p victimTeam=%d credit=%d\n",
                reinterpret_cast<void*>(shell), victimTeam, static_cast<int>(credit));
        }

        // Replaces `call DistributedObject::IsRemote` at 0x005D6FA3 in
        // SniperShell::Hit, reached only after a successful snipe. ECX =
        // victim distributedObject; Hit keeps the shell at [ebp-0xA0] (row
        // SniperShellHitShellLocal). The stock call is tail-jumped with ECX
        // intact, so the caller still gets IsRemote's AL.
        __declspec(naked) void SnipeIsRemoteThunk()
        {
            __asm
            {
                push ecx
                push dword ptr [ebp - 0xA0]
                push ecx
                call NoteSnipe
                add esp, 8
                pop ecx
                jmp dword ptr [g_isRemote]
            }
        }

        // Optional seam: a failure leaves snipes unrecorded, accuracy runs on.
        // Retried with the main seams' budget; the rows still match until
        // the redirect lands, so a retry binds again cleanly.
        int g_snipeAttempts = 0;
        void InstallSnipe()
        {
            if (g_snipeInstalled || g_snipeAttempts >= kMaxInstallAttempts) return;
            ++g_snipeAttempts;
            const HookEngine::EngineRow rows[] = {
                {"CareerAccuracySnipeRemoteCall", &g_snipeCall},
                {"SniperShellHitShellLocal", &g_shellLocalPin},
            };
            if (!HookEngine::BindEngineRows("Career sniper kills", rows)) return;
            const uint32_t isRemote = ResolveRel32Target(reinterpret_cast<uint8_t*>(g_snipeCall));
            if (!isRemote) return;
            g_isRemote = isRemote;
            if (!RedirectCallTarget(g_snipeCall, isRemote, reinterpret_cast<uintptr_t>(&SnipeIsRemoteThunk))) return;
            g_snipeInstalled = true;
            Log(L"[CAREER] Sniper kill seam installed (call 0x%08X, IsRemote 0x%08X)\n", g_snipeCall, isRemote);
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
            // Resolved quietly: the expected mismatch is not worth a WARN.
            uint32_t spray = 0;
            const HookEngine::EngineAddressStatus sprayStatus =
                HookEngine::ResolveEngineAddress("CareerAccuracySprayPayloadBuild", spray);
            if ((sprayStatus == HookEngine::EngineAddressStatus::Bound) && spray &&
                ResolveRel32Target(reinterpret_cast<uint8_t*>(spray)) == g_factoryAddr)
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
            InstallSnipe();
            Log(L"[CAREER] Accuracy seams installed (factory 0x%08X, simulate call 0x%08X)\n",
                g_factoryAddr, g_simulateCall);
            return true;
        }

        void Flush(bool sessionEnd)
        {
            const LONG fired = InterlockedExchange(&g_pendingFired, 0);
            const LONG hit = InterlockedExchange(&g_pendingHit, 0);
            const LONG snipes = InterlockedExchange(&g_pendingSnipes, 0);
            // Called even with nothing pending: it pins (or releases) the
            // mission key the per-mission figures go under.
            RecordCareerAccuracy(fired, hit, snipes, sessionEnd);
            if (fired <= 0 && hit <= 0 && snipes <= 0) return;
            Log(L"[CAREER] Accuracy flushed fired=%ld hit=%ld snipes=%ld\n", fired, hit, snipes);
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
            // A few retries cover Steam pages that are still settling; a
            // stale patches.json or a changed site fails every time, so the
            // feature then stands down for the process with one log line.
            if (!g_installed && g_installAttempts < kMaxInstallAttempts && now >= g_nextInstall)
            {
                g_nextInstall = now + 2000;
                g_installed = Install();
                if (!g_installed && ++g_installAttempts == kMaxInstallAttempts)
                    Log(L"[CAREER] Accuracy seams unavailable after %d attempts; accuracy is not recorded\n",
                        kMaxInstallAttempts);
            }
            else if (g_installed && !g_snipeInstalled && now >= g_nextInstall)
            {
                g_nextInstall = now + 2000;
                InstallSnipe();
            }
            g_active = g_installed;
        }
        if (now >= g_nextFlush)
        {
            g_nextFlush = now + kFlushIntervalMs;
            Flush(false);
        }
    }

    void SetTeamRelation(TeamAllied allied) noexcept { g_allied = allied; }

    void NoteDamage(const void* object, const void* damage) noexcept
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
        const bool related = AlliedTeam(victimTeam);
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
        Flush(true);
        g_nextFlush = GetTickCount64() + kFlushIntervalMs;
    }
}
