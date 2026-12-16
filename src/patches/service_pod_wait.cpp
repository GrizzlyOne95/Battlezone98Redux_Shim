// service_pod_wait.cpp
// BZR Open Shim - [Fixes] PodWaitFix: no SitSpinTask spin while a unit waits
// for an Armory pod; the unit is free while the pod is in the air and is
// driven onto it when it lands.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Rules and evidence: include/service_pod_wait_policy.h. Engine contract (GOG
// Redux 2.2.301, SHA256 8D71F56C...; rows in scripts/patches.json):
//   * SitSpinTask vtable (row SitSpinTaskVtable, RTTI .?AVSitSpinTask@@),
//     slot 12 (+0x30) = SitSpinTask::DoState (row SitSpinTaskDoState,
//     0x00608790), thiscall, no stack args, ret. It is the only vtable that
//     holds that function (checked by scripts/audit_vtable_hooks.py), and the
//     only task that DoState runs: UnitTask base DoState (0x00602420), then
//     controls = *(craft +0x230); controls+0xC4 (steer) = 0.5f;
//     controls+0xD4 (throttle) = 0, with craft = task +0x10.
//   * The task's owner process is craft +0xFC (GameObject::aiProcess, same
//     offset as lua_getindependence_guard.cpp / rts_placement.cpp).
//     UnitProcess: +0x1C state, +0x20 next state (UnitProcess::Execute
//     0x005FA6E0), +0x34 owner craft, +0x38 current task, +0x3C target
//     handle (InitRepair 0x005FBCE0 stores the Armory's handle there;
//     DoRepair 0x005FC040 clears it once armory->SetCommand(10, unit) has
//     been made, then searches for 'RKIT'; DoReload 0x005FC5F0 the same
//     with 11 and 'AMMO').
//     Both pass 30.0f, which the search compares with a squared distance, so
//     the stock pickup radius is 5.5 m.
//   * FindNearestObjectBySig (row, 0x00462D50): GameObject* cdecl(GameObject*
//     center, uint32 classSig, int team (-1 = any), float radius); DoRepair
//     calls it at 0x005FC0A9 with ('RKIT', -1, 30.0f) and cleans 0x10.
//   * GameObject current order: +0xAC what, +0xB0 who (handle); pending
//     order: +0xCC what (row GameObjectSetCommandWhere's identity note).
// Orders are issued from the frame thread outside the render-queue walk
// (Hooks::RunDeferredSceneMutations, as RTS Commands do), on game time: a
// paused game issues nothing and runs no timeout down. Only the local
// player's team is released; other teams just stop spinning.
// The hook writes the slot only while the feature is active and the slot
// still holds the stock function; otherwise it leaves the slot alone.

#include "service_pod_wait.h"
#include "service_pod_wait_policy.h"

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "coop_gameplay_gate.h"
#include "hook_engine.h"
#include "openshim_events.h"
#include "patcher.h"
#include "scene_mutation_drain.h"
#include "shim_log.h"

#include <Windows.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = ServicePodWaitPolicy;

        constexpr size_t kSitSpinDoStateSlot = 0x30 / sizeof(void*);
        constexpr size_t kTaskOwnerOffset = 0x10;
        constexpr size_t kObjectControlsOffset = 0x230;
        constexpr size_t kControlsSteerOffset = 0xC4;
        constexpr size_t kControlsThrottleOffset = 0xD4;
        constexpr size_t kObjectProcessOffset = 0xFC;
        constexpr size_t kProcessStateOffset = 0x1C;
        constexpr size_t kProcessNextStateOffset = 0x20;
        constexpr size_t kProcessOwnerOffset = 0x34;
        constexpr size_t kProcessTaskOffset = 0x38;
        constexpr size_t kProcessTargetOffset = 0x3C;
        constexpr size_t kObjectCurWhatOffset = 0xAC;
        constexpr size_t kObjectCurWhoOffset = 0xB0;
        constexpr size_t kObjectNextWhatOffset = 0xCC;
        constexpr size_t kObjectPosXOffset = 0x108;
        constexpr size_t kObjectPosYOffset = 0x10C;
        constexpr size_t kObjectPosZOffset = 0x110;
        // DistributedObject (+0x18) ownership byte at +0x68: 2 = a remote
        // copy owned by another machine (same as rts_commands.cpp).
        constexpr size_t kObjectOwnershipOffset = 0x18 + 0x68;
        constexpr uint8_t kRemoteCopyOwnership = 2;
        constexpr DWORD kTickMs = 250;

        using FnTaskDoState = void(__thiscall*)(void* task);
        using FnFindNearestBySig = void*(__cdecl*)(void* center, uint32_t sig, int team, float radius);
        using FnSetCommandWhere = void(__thiscall*)(void* obj, int what, const float* where, uint32_t paramLow,
                                                    uint32_t paramHigh);
        using FnSetCommandObj = void(__thiscall*)(void* obj, int what, void* target);
        using FnGameTime = float(__cdecl*)();

        uint32_t g_SitSpinVtable = 0;
        uint32_t g_SitSpinDoState = 0;
        FnFindNearestBySig g_FnFindNearest = nullptr;
        FnSetCommandWhere g_FnSetCommandWhere = nullptr;
        FnSetCommandObj g_FnSetCommandObj = nullptr;
        FnGameTime g_FnGameTime = nullptr;
        bool g_BindTried = false;
        bool g_Bound = false;

        bool g_Enabled = false;     // [Fixes] PodWaitFix
        bool g_ConfigRead = false;
        bool g_Active = false;      // enabled and allowed this session
        bool g_SlotHooked = false;
        DWORD g_LastTick = 0;
        float g_LastGameTime = -1.0f;
        long g_LogBudget = 200;
        bool g_EventsWired = false;
        volatile LONG g_ResetRequested = 0; // set by the session event sink

        Policy::PendingTable g_Pending;

        template <typename T>
        bool SafeRead(const void* base, size_t offset, T& out)
        {
            __try
            {
                out = *reinterpret_cast<const volatile T*>(static_cast<const uint8_t*>(base) + offset);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadPosition(const void* obj, float& x, float& y, float& z)
        {
            return SafeRead(obj, kObjectPosXOffset, x) && SafeRead(obj, kObjectPosYOffset, y) &&
                   SafeRead(obj, kObjectPosZOffset, z);
        }

        bool IsRemoteCopy(const void* obj)
        {
            uint8_t ownership = 0;
            return SafeRead(obj, kObjectOwnershipOffset, ownership) && ownership == kRemoteCopyOwnership;
        }

        uint32_t HandleOf(void* obj)
        {
            int handle = 0;
            return Hooks::TryGetGameObjectHandleValue(obj, handle) ? static_cast<uint32_t>(handle) : 0u;
        }

        void* ObjectOf(uint32_t handle)
        {
            return handle ? GameObjectFromHandleGog(static_cast<int>(handle)) : nullptr;
        }

        bool Bind()
        {
            if (g_BindTried)
                return g_Bound;
            g_BindTried = true;
            uint32_t find = 0;
            uint32_t where = 0;
            uint32_t who = 0;
            uint32_t gameTime = 0;
            const HookEngine::EngineRow rows[] = {
                { "SitSpinTaskVtable", &g_SitSpinVtable },
                { "SitSpinTaskDoState", &g_SitSpinDoState },
                { "FindNearestObjectBySig", &find },
                { "GameObjectSetCommandWhere", &where },
                { "GameObjectSetCommandObj", &who },
                { "GetGameTime", &gameTime },
            };
            if (!HookEngine::BindEngineRows("Pod wait fix", rows) || !g_SitSpinVtable || !g_SitSpinDoState ||
                !find || !where || !who || !gameTime)
            {
                Log(L"[PODWAIT] engine rows did not bind; the fix stands down\n");
                Hooks::MarkOptionHookFailed("PodWaitFix",
                                            "Unavailable: the pod wait fix did not hook on this game build (see openshim.log).");
                return false;
            }
            if (!Hooks::VtableTypeNameMatches(g_SitSpinVtable, ".?AVSitSpinTask@@"))
            {
                Log(L"[PODWAIT] SitSpinTask RTTI mismatch vtable=0x%08X; the fix stands down\n", g_SitSpinVtable);
                Hooks::MarkOptionHookFailed("PodWaitFix",
                                            "Unavailable: the pod wait fix did not hook on this game build (see openshim.log).");
                return false;
            }
            g_FnFindNearest = reinterpret_cast<FnFindNearestBySig>(find);
            g_FnSetCommandWhere = reinterpret_cast<FnSetCommandWhere>(where);
            g_FnSetCommandObj = reinterpret_cast<FnSetCommandObj>(who);
            g_FnGameTime = reinterpret_cast<FnGameTime>(gameTime);
            g_Bound = true;
            return true;
        }

        bool SafeGameTime(float& out)
        {
            __try
            {
                out = g_FnGameTime();
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return out >= 0.0f && std::isfinite(out);
        }

        // The local player's team; 0 when it cannot be read (then nothing is
        // released).
        int LocalPlayerTeam()
        {
            if (!g_BzrFn_GetPlayerHandle || !g_BzrFn_GetTeamNum)
                return 0;
            const int handle = g_BzrFn_GetPlayerHandle();
            // Handles carry the top bit, so test != 0, not > 0.
            return handle != 0 ? g_BzrFn_GetTeamNum(handle) : 0;
        }

        uint32_t LocalPlayerHandle()
        {
            if (!g_BzrFn_GetPlayerHandle)
                return 0;
            const int handle = g_BzrFn_GetPlayerHandle();
            return static_cast<uint32_t>(handle);
        }

        bool OnLocalPlayerTeam(void* craft)
        {
            const int playerTeam = LocalPlayerTeam();
            return playerTeam > 0 && Hooks::GetGameObjectActualTeam(craft) == playerTeam;
        }

        void* SafeFindNearest(void* center, uint32_t sig, float radius)
        {
            __try
            {
                // The engine compares this argument with the squared ground distance.
                return g_FnFindNearest(center, sig, -1, radius * radius);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        bool SafeGo(void* obj, const float (&pos)[3])
        {
            __try
            {
                // param 1, as RTS Commands' own go-to-position orders.
                g_FnSetCommandWhere(obj, Policy::kCmdGo, pos, 1u, 0u);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SafeSetCommandObj(void* obj, int what, void* target)
        {
            __try
            {
                g_FnSetCommandObj(obj, what, target);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void SetSteer(void* craft, float steer)
        {
            __try
            {
                uint8_t* const controls =
                    *reinterpret_cast<uint8_t* const*>(static_cast<uint8_t*>(craft) + kObjectControlsOffset);
                if (reinterpret_cast<uintptr_t>(controls) < 0x10000)
                    return;
                *reinterpret_cast<volatile float*>(controls + kControlsSteerOffset) = steer;
                *reinterpret_cast<volatile float*>(controls + kControlsThrottleOffset) = 0.0f;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        void NotePending(void* unit, uint32_t sig, int releasedWhat, int restoreWhat, uint32_t restoreWho)
        {
            const uint32_t handle = HandleOf(unit);
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
            float now = 0.0f;
            if (!handle || handle == LocalPlayerHandle() || !ReadPosition(unit, x, y, z) || !SafeGameTime(now))
                return;
            Policy::Pending& p = g_Pending.Upsert(handle);
            p.podSig = sig;
            p.landX = x;
            p.landY = y;
            p.landZ = z;
            p.since = now;
            p.goX = 0.0f;
            p.goZ = 0.0f;
            p.releasedWhat = releasedWhat;
            p.restoreWhat = Policy::IsRestorableOrder(restoreWhat) ? restoreWhat : 0;
            p.restoreWho = p.restoreWhat ? restoreWho : 0u;
            p.phase = Policy::Phase::Waiting;
        }

        // Game thread (the sim). Runs instead of SitSpinTask::DoState in its
        // vtable slot. __fastcall with an unused edx is the thiscall shape.
        void __fastcall HookSitSpinDoState(void* task, void* /*edx*/)
        {
            reinterpret_cast<FnTaskDoState>(g_SitSpinDoState)(task);
            if (!g_Active)
                return;
            void* craft = nullptr;
            void* process = nullptr;
            int state = 0;
            int nextState = 0;
            uint32_t target = 0;
            void* owner = nullptr;
            void* current = nullptr;
            const bool identityOk =
                SafeRead(task, kTaskOwnerOffset, craft) && craft && !IsRemoteCopy(craft) &&
                SafeRead(craft, kObjectProcessOffset, process) && process &&
                SafeRead(process, kProcessOwnerOffset, owner) && owner == craft &&
                SafeRead(process, kProcessTaskOffset, current) && current == task &&
                SafeRead(process, kProcessStateOffset, state) && SafeRead(process, kProcessNextStateOffset, nextState) &&
                SafeRead(process, kProcessTargetOffset, target);
            Policy::WaitAction action = Policy::DecideWaitAction(identityOk, state, nextState, target);
            if (action == Policy::WaitAction::Release)
                action = Policy::LimitRelease(action, OnLocalPlayerTeam(craft) && HandleOf(craft) != LocalPlayerHandle());
            if (action == Policy::WaitAction::Stock)
                return;
            SetSteer(craft, 0.0f);
            if (action != Policy::WaitAction::Release)
                return;
            int curWhat = 0;
            SafeRead(craft, kObjectCurWhatOffset, curWhat);
            __try
            {
                // The stock "done" step every service state uses.
                *reinterpret_cast<volatile int*>(static_cast<uint8_t*>(process) + kProcessNextStateOffset) =
                    Policy::kStateIdle;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return;
            }
            NotePending(craft, Policy::PodSigForState(state), curWhat, 0, 0u);
            if (InterlockedDecrement(&g_LogBudget) >= 0)
                Log(L"[PODWAIT] released handle=0x%08X kind=%hs (pod requested; unit free until it lands)\n",
                    HandleOf(craft), Policy::IsRepairState(state) ? "repair" : "reload");
        }

        bool SetSlot(bool hooked)
        {
            const uintptr_t slot = g_SitSpinVtable + kSitSpinDoStateSlot * sizeof(void*);
            void* current = nullptr;
            if (!SafeRead(reinterpret_cast<const void*>(slot), 0, current))
                return false;
            void* const stock = reinterpret_cast<void*>(static_cast<uintptr_t>(g_SitSpinDoState));
            void* const ours = reinterpret_cast<void*>(&HookSitSpinDoState);
            void* const wanted = hooked ? ours : stock;
            if (current == wanted)
                return true;
            if (current != stock && current != ours)
            {
                static bool logged = false;
                if (!logged)
                {
                    logged = true;
                    Log(L"[PODWAIT] SitSpinTask slot holds 0x%08X (not stock); left untouched\n",
                        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)));
                }
                return false;
            }
            return Hooks::WritePointerValue(slot, wanted);
        }

        void ReadConfig()
        {
            bool value = false;
            g_Enabled = TryGetUserConfigBool("Fixes", "PodWaitFix", value) && value;
            g_ConfigRead = true;
        }

        // Restores a kept Follow/Defend order after an auto-resupply pickup.
        void Restore(void* obj, const Policy::Pending& p)
        {
            if (!p.restoreWhat)
                return;
            void* const who = ObjectOf(p.restoreWho);
            if (!who)
                return;
            if (SafeSetCommandObj(obj, p.restoreWhat, who) && InterlockedDecrement(&g_LogBudget) >= 0)
                Log(L"[PODWAIT] restored order handle=0x%08X what=%d who=0x%08X\n", p.handle, p.restoreWhat,
                    p.restoreWho);
        }

        void __cdecl SessionEventSink(const OpenShimEvent& event, void*)
        {
            const auto type = static_cast<OpenShimEventType>(event.type);
            if (type == OpenShimEventType::SimSessionStarted || type == OpenShimEventType::SimSessionEnded)
                InterlockedExchange(&g_ResetRequested, 1);
        }

        void TickPending(float now)
        {
            for (int i = g_Pending.count - 1; i >= 0; --i)
            {
                Policy::Pending& p = g_Pending.entries[i];
                void* const obj = ObjectOf(p.handle);
                int curWhat = 0;
                int nextWhat = 0;
                if (!obj || !SafeRead(obj, kObjectCurWhatOffset, curWhat) ||
                    !SafeRead(obj, kObjectNextWhatOffset, nextWhat))
                {
                    g_Pending.RemoveAt(i);
                    continue;
                }
                uint32_t curWho = 0;
                SafeRead(obj, kObjectCurWhoOffset, curWho);
                const uint32_t releasedWho = Policy::IsRestorableOrder(p.releasedWhat) ? p.restoreWho : 0u;
                if (!Policy::OrderStillOurs(curWhat, curWho, nextWhat, p.releasedWhat, releasedWho))
                {
                    g_Pending.RemoveAt(i); // the player (or a script) gave a new order
                    continue;
                }
                float ux = 0.0f;
                float uy = 0.0f;
                float uz = 0.0f;
                if (!ReadPosition(obj, ux, uy, uz))
                    continue;
                if (Policy::Expired(p, now))
                {
                    // Give the kept order back only where the unit is at the
                    // pod spot: elsewhere the player moved it.
                    if (p.phase == Policy::Phase::Driving && Policy::ArrivedAt(ux, uz, p.goX, p.goZ))
                        Restore(obj, p);
                    g_Pending.RemoveAt(i);
                    continue;
                }
                void* const pod = SafeFindNearest(obj, p.podSig, Policy::kUnitSearchRadius);
                float px = 0.0f;
                float py = 0.0f;
                float pz = 0.0f;
                const bool podHere = pod && ReadPosition(pod, px, py, pz) &&
                                     Policy::PodMatchesLanding(px, pz, p.landX, p.landZ) &&
                                     Policy::PodLanded(py, p.landY);
                if (p.phase == Policy::Phase::Driving)
                {
                    // Picked up (the pod is gone) or arrived and went idle.
                    if (!podHere || Policy::IsIdleWhat(curWhat))
                    {
                        if (Policy::ArrivedAt(ux, uz, p.goX, p.goZ))
                            Restore(obj, p);
                        g_Pending.RemoveAt(i);
                    }
                    continue;
                }
                if (!podHere || !Policy::UnitCloseEnough(ux, uz, p.landX, p.landZ))
                    continue;
                const float target[3] = { px, py, pz };
                if (!SafeGo(obj, target))
                    continue;
                p.phase = Policy::Phase::Driving;
                p.releasedWhat = Policy::kCmdGo;
                p.goX = px;
                p.goZ = pz;
                p.since = now;
                if (InterlockedDecrement(&g_LogBudget) >= 0)
                    Log(L"[PODWAIT] pod landed handle=0x%08X -> drive onto it (%.0f m)\n", p.handle,
                        static_cast<double>(std::sqrt(Policy::DistSq2D(ux, uz, px, pz))));
            }
        }
    }

    namespace ServicePodWait
    {
        void Tick()
        {
            if (!Hooks::InsideRenderQueueHookWithDeferral())
                Run();
        }

        void Run() noexcept
        {
            if (InterlockedExchange(&g_ResetRequested, 0) != 0)
            {
                g_Pending.Clear();
                g_LastGameTime = -1.0f;
            }
            if (!g_Active)
                return;
            if (!g_EventsWired)
                g_EventsWired = SubscribeEvents(&SessionEventSink, nullptr);
            if (g_Pending.count == 0)
                return;
            const DWORD wall = GetTickCount();
            if (g_LastTick != 0 && wall - g_LastTick < kTickMs)
                return;
            g_LastTick = wall;
            float now = 0.0f;
            if (!SafeGameTime(now))
                return;
            const float last = g_LastGameTime;
            g_LastGameTime = now;
            if (last >= 0.0f && now == last)
                return; // paused: issue nothing, run no timeout down
            TickPending(now);
        }
    }

    namespace Hooks
    {
        void RefreshServicePodWaitState()
        {
            if (!g_ConfigRead)
                ReadConfig();
            const bool want = CoopGameplay::Sim(g_Enabled, CoopGameplay::PodWaitFix);
            const bool ready = want && Bind();
            const bool hooked = ready && SetSlot(true);
            if (!hooked && g_Bound)
                SetSlot(false);
            if (g_Active && !hooked)
                g_Pending.Clear();
            static int s_logged = -1;
            const int state = (g_Enabled ? 1 : 0) | (want ? 2 : 0) | (hooked ? 4 : 0);
            if (state != s_logged)
            {
                s_logged = state;
                Log(L"[PODWAIT] enabled=%d allowed=%d active=%d\n", g_Enabled ? 1 : 0, want ? 1 : 0, hooked ? 1 : 0);
            }
            g_SlotHooked = hooked;
            g_Active = hooked;
        }

        void ResetServicePodWait()
        {
            ReadConfig();
            g_Pending.Clear();
            g_LastTick = 0;
            g_LastGameTime = -1.0f;
            g_LogBudget = 200;
        }

        void NoteArmoryPodRequested(void* unit, bool repair, int keptWhat, uint32_t keptWho)
        {
            if (!g_Active || !unit || IsRemoteCopy(unit))
                return;
            // Only orders that survive a short detour: none, or a Follow /
            // Defend that is given back. A minelayer's lay order (or any
            // other) is not replaced; the pod just lands where it was asked.
            if (!Policy::IsIdleWhat(keptWhat) && !Policy::IsRestorableOrder(keptWhat))
                return;
            NotePending(unit, repair ? Policy::kSigRepairKit : Policy::kSigAmmo, keptWhat, keptWhat, keptWho);
        }

        void ReadServicePodWaitOrder(void* unit, int& what, uint32_t& who)
        {
            what = 0;
            who = 0;
            if (!unit || !SafeRead(unit, kObjectCurWhatOffset, what))
                what = 0;
            if (!SafeRead(unit, kObjectCurWhoOffset, who))
                who = 0;
        }
    }
}
