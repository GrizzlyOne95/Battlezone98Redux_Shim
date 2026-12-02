// remote_object_smoothing.cpp
// BZR Open Shim - frame-rate-independent smoothing of remote objects (opt-in)
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// GameObject::Simulate (GOG 0x004DEEC0, void __cdecl(obj76*), plain `ret`),
// for a remote object in a network game:
//   1. saves the displayed transform obj76+0x20 as D0;
//   2. unless true_transform.posit_y (GO+0x58) is the -1.0 sentinel, copies
//      true_transform (GO+0x28) into obj76+0x20;
//   3. dead-reckons up to 5 physics sub-steps, stopping if obj76+0x14 & 0x200
//      (deleted), in which case it returns without the steps below;
//   4. stores the result P in true_transform;
//   5. displays D0 + 0.3 (P - D0) and slerp(D0, P, 0.5) - fixed per frame;
//   6. calls GameObject::UpdatePosition (0x004DB100).
// With [Network] RemoteSmoothingMs = tau > 0 this entry detour keeps steps
// 1-4 and recomputes step 5 with alpha = 1 - exp(-dt / tau), then repeats 6.
// Step 2 discards the display at the start of every frame, so the blend never
// feeds back into physics. A sentinel frame keeps the stock result.
// See reverse_engineering/notes/remote_object_smoothing_20261107.md.
//
// Remote pose hold (SDK OpenShimHoldRemotePose, EXU HoldRemotePose): a mission
// script on every peer can pin another player's remote object to a pose it
// computes itself. The detour is installed on every compatible build for this,
// whatever RemoteSmoothingMs says:
//   - object held this frame: run the step, then write the held pose to the
//     display transform (obj76+0x20, R:FUN_004deec0:78-92, 169-174) and to
//     true_transform (GO+0x28, R:FUN_004deec0:142-148), then UpdatePosition
//     (0x004DB100, R:FUN_004deec0:175). Writing true_transform makes the next
//     frame's dead reckoning start from the held pose (step 2).
//   - not held, RemoteSmoothingMs = 0: the original only.
//   - not held, smoothing on: as above.
// Holds live in a main-thread table (include/remote_pose_hold_policy.h): a
// hold lasts through the frame of the last call and the next, then expires;
// the mission reset seams clear it. Holds are keyed by GameObject* but store
// the handle too: the hook applies a hold only while the handle still resolves
// to that GameObject, so a new object allocated at a dead one's address within
// the grace frame is never moved. The NaN transform guard chains over this
// detour (nan_transform_guard.cpp); keep the 9-byte stock steal here.

#include "remote_object_smoothing.h"

#include "BZROpenShim.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "remote_pose_hold_policy.h"
#include "remote_smoothing_policy.h"
#include "shim_log.h"

#include <Windows.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "remotesmooth";

        constexpr uint32_t kObjFlagsOffset = 0x14;
        constexpr uint32_t kObjFlagDeleted = 0x200;
        constexpr uint32_t kObjTransformOffset = 0x20;
        constexpr uint32_t kGoTrueTransformOffset = 0x28;
        constexpr uint32_t kGoTruePositYOffset = 0x58;
        // DistributedObject at GO+0x18; its object_type byte at +0x68 is 2 for
        // a remote object (pinned by the DistributedObjectIsRemote row).
        constexpr uint32_t kGoObjectTypeOffset = 0x18 + 0x68;
        constexpr uint8_t kObjectTypeRemote = 2;
        constexpr double kInvalidPositY = -1.0;

        // push ebp; mov ebp,esp; sub esp,0x1A8 - no relative operands.
        constexpr uint8_t kPrologue[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xA8, 0x01, 0x00, 0x00};

        using SimulateFn = void(__cdecl*)(void* obj);
        using FromObj76Fn = void*(__cdecl*)(void* obj);
        using UpdatePositionFn = void(__thiscall*)(void* go);
        using TimeStepFn = float(__cdecl*)();
        using GameTimeFn = float(__cdecl*)();

        InlineDetour32 g_Detour;
        FromObj76Fn g_FromObj76 = nullptr;
        UpdatePositionFn g_UpdatePosition = nullptr;
        TimeStepFn g_TimeStep = nullptr;
        GameTimeFn g_GameTime = nullptr;
        uint32_t g_IsNetGameAddr = 0;
        double g_TauSeconds = 0.0;
        volatile LONG g_Faulted = 0;
        bool g_Installed = false;

        // Main thread only (Simulate and the Lua-driven SDK call).
        RemotePoseHold::Table g_Holds;
        uint32_t g_Blended = 0;
        uint32_t g_Snapped = 0;
        uint32_t g_Skipped = 0;
        uint32_t g_Held = 0;
        ULONGLONG g_LastReport = 0;

        template <typename T>
        T& At(uintptr_t address)
        {
            return *reinterpret_cast<T*>(address);
        }

        struct Pre
        {
            void* go = nullptr;
            RemoteSmoothing::Transform previous{};
        };

        // True when the stock remote path is about to run with a valid
        // true_transform, so its step 5 will execute unless the object dies.
        bool CapturePrevious(void* obj, Pre& pre)
        {
            __try
            {
                if (!At<uint8_t>(g_IsNetGameAddr)) return false;
                const auto o = reinterpret_cast<uintptr_t>(obj);
                if (At<uint32_t>(o + kObjFlagsOffset) & kObjFlagDeleted) return false;
                void* go = g_FromObj76(obj);
                if (!go) return false;
                const auto g = reinterpret_cast<uintptr_t>(go);
                if (At<uint8_t>(g + kGoObjectTypeOffset) != kObjectTypeRemote) return false;
                if (At<double>(g + kGoTruePositYOffset) == kInvalidPositY) return false;
                std::memcpy(&pre.previous, reinterpret_cast<const void*>(o + kObjTransformOffset),
                            sizeof(pre.previous));
                pre.go = go;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                InterlockedExchange(&g_Faulted, 1);
                return false;
            }
        }

        void ApplyBlend(void* obj, const Pre& pre)
        {
            __try
            {
                const auto o = reinterpret_cast<uintptr_t>(obj);
                if (At<uint32_t>(o + kObjFlagsOffset) & kObjFlagDeleted) return;
                const auto g = reinterpret_cast<uintptr_t>(pre.go);
                if (At<uint8_t>(g + kGoObjectTypeOffset) != kObjectTypeRemote) return;

                RemoteSmoothing::Transform target;
                std::memcpy(&target, reinterpret_cast<const void*>(g + kGoTrueTransformOffset), sizeof(target));
                RemoteSmoothing::Transform out;
                const RemoteSmoothing::Outcome outcome =
                    RemoteSmoothing::Blend(pre.previous, target, g_TimeStep(), g_TauSeconds, out);
                if (outcome == RemoteSmoothing::Outcome::Skipped)
                {
                    ++g_Skipped;
                    return;
                }
                std::memcpy(reinterpret_cast<void*>(o + kObjTransformOffset), &out, sizeof(out));
                g_UpdatePosition(pre.go);
                if (outcome == RemoteSmoothing::Outcome::Blended) ++g_Blended; else ++g_Snapped;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                InterlockedExchange(&g_Faulted, 1);
            }
        }

        // Writes `pose` as the display transform (obj76+0x20) and the
        // true_transform (GO+0x28) of a live remote object in a network game,
        // then reruns UpdatePosition. Each matrix keeps its own pad float.
        bool WritePose(void* obj, void* go, const RemoteSmoothing::Transform& pose)
        {
            constexpr size_t kPositOffset = offsetof(RemoteSmoothing::Transform, p);
            __try
            {
                const auto o = reinterpret_cast<uintptr_t>(obj);
                const auto g = reinterpret_cast<uintptr_t>(go);
                if (!At<uint8_t>(g_IsNetGameAddr)) return false;
                if (At<uint32_t>(o + kObjFlagsOffset) & kObjFlagDeleted) return false;
                if (At<uint8_t>(g + kGoObjectTypeOffset) != kObjectTypeRemote) return false;
                std::memcpy(reinterpret_cast<void*>(o + kObjTransformOffset), pose.m, sizeof(pose.m));
                std::memcpy(reinterpret_cast<void*>(o + kObjTransformOffset + kPositOffset), pose.p, sizeof(pose.p));
                std::memcpy(reinterpret_cast<void*>(g + kGoTrueTransformOffset), pose.m, sizeof(pose.m));
                std::memcpy(reinterpret_cast<void*>(g + kGoTrueTransformOffset + kPositOffset), pose.p,
                            sizeof(pose.p));
                g_UpdatePosition(go);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                InterlockedExchange(&g_Faulted, 1);
                return false;
            }
        }

        // The pose held for this object this frame, if any.
        bool LookupHold(void* obj, void*& go, RemoteSmoothing::Transform& pose)
        {
            __try
            {
                go = g_FromObj76(obj);
                if (!go) return false;
                uint32_t handle = 0;
                const RemoteSmoothing::Transform* held = g_Holds.Lookup(go, g_GameTime(), &handle);
                if (!held) return false;
                if (GameObjectFromHandleGog(static_cast<int>(handle)) != go)
                {
                    // The held object died and its slot now holds another.
                    g_Holds.Remove(go);
                    return false;
                }
                pose = *held;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                InterlockedExchange(&g_Faulted, 1);
                return false;
            }
        }

        void ReportCounters()
        {
            const ULONGLONG now = GetTickCount64();
            if (now - g_LastReport < 30000) return;
            g_LastReport = now;
            if (!g_Blended && !g_Snapped && !g_Skipped && !g_Held) return;
            LogShimA(LogLevel::Info, kComponent,
                     "[RemoteSmoothing] last 30 s: blended=%u snapped=%u skipped=%u held=%u",
                     g_Blended, g_Snapped, g_Skipped, g_Held);
            g_Blended = g_Snapped = g_Skipped = g_Held = 0;
        }

        void __cdecl SimulateHook(void* obj)
        {
            const auto original = reinterpret_cast<SimulateFn>(g_Detour.trampoline);
            if (g_Faulted || (g_TauSeconds <= 0.0 && g_Holds.Empty()))
            {
                original(obj);
                return;
            }
            if (!g_Holds.Empty())
            {
                void* go = nullptr;
                RemoteSmoothing::Transform pose;
                if (LookupHold(obj, go, pose))
                {
                    original(obj);
                    if (WritePose(obj, go, pose)) ++g_Held;
                    if (g_Faulted)
                        LogShimA(LogLevel::Warn, kComponent,
                                 "[RemoteSmoothing] fault reading an object; stock path from now on");
                    else
                        ReportCounters();
                    return;
                }
                if (g_TauSeconds <= 0.0 || g_Faulted)
                {
                    original(obj);
                    return;
                }
            }
            Pre pre;
            const bool armed = CapturePrevious(obj, pre);
            original(obj);
            if (armed) ApplyBlend(obj, pre);
            if (g_Faulted)
                LogShimA(LogLevel::Warn, kComponent, "[RemoteSmoothing] fault reading an object; stock blend from now on");
            else
                ReportCounters();
        }

        // [Network] RemoteSmoothingMs: 0 = stock, else the position time
        // constant in milliseconds, clamped to 0..300. An absent key means
        // kDefaultTauMs (a lag sweep with 150 ms delay: 50, 100 and 150 ms all
        // cut the worst remote jump ~2.5x alike; 50 lags least); an explicit value always wins.
        constexpr int kDefaultTauMs = 50;
        int ReadTauMs()
        {
            std::string text;
            if (!TryGetUserConfigString("Network", "RemoteSmoothingMs", text) || text.empty()) return kDefaultTauMs;
            char* end = nullptr;
            const long value = std::strtol(text.c_str(), &end, 10);
            if (end == text.c_str()) return 0;
            return RemoteSmoothing::ClampTauMs(static_cast<int>(value));
        }
    }

    void InitializeRemoteObjectSmoothing()
    {
        // Installed on every compatible build: the remote pose hold needs the
        // detour even with smoothing off (tau 0 then calls straight through
        // to the original unless the object is held).
        const int tauMs = ReadTauMs();
        if (!IsCompatibleGameVersion())
        {
            LogShimA(LogLevel::Warn, kComponent, "[RemoteSmoothing] stands down: unsupported game build");
            return;
        }

        uint32_t simulate = 0;
        // remoteCopy and isRemote are layout guards only: binding them proves
        // the offsets this file hard-codes still match the build. Keep them.
        uint32_t remoteCopy = 0;
        uint32_t isRemote = 0;
        uint32_t updatePosition = 0;
        uint32_t isNetGame = 0;
        uint32_t gameTime = 0;
        const HookEngine::EngineRow rows[] = {
            { "GameObjectSimulate", &simulate },
            { "GameObjectSimulateRemoteCopy", &remoteCopy },
            { "DistributedObjectIsRemote", &isRemote },
            { "GameObjectUpdatePosition", &updatePosition },
            { "IsNetGameFlag", &isNetGame },
            { "GetGameTime", &gameTime },
        };
        const uint32_t fromObj76 = HookEngine::ResolveNamedAddress("GameObject::FromObj76");
        const uint32_t timeStep = HookEngine::ResolveNamedAddress("TimeStep");
        if (!fromObj76 || !timeStep || !HookEngine::BindEngineRows("RemoteSmoothing", rows))
        {
            LogShimA(LogLevel::Warn, kComponent, "[RemoteSmoothing] stands down: an address did not resolve");
            return;
        }

        g_FromObj76 = reinterpret_cast<FromObj76Fn>(static_cast<uintptr_t>(fromObj76));
        g_TimeStep = reinterpret_cast<TimeStepFn>(static_cast<uintptr_t>(timeStep));
        g_GameTime = reinterpret_cast<GameTimeFn>(static_cast<uintptr_t>(gameTime));
        g_UpdatePosition = reinterpret_cast<UpdatePositionFn>(static_cast<uintptr_t>(updatePosition));
        g_IsNetGameAddr = isNetGame;
        g_TauSeconds = tauMs / 1000.0;

        if (!InstallInlineDetour32(g_Detour, simulate, reinterpret_cast<void*>(&SimulateHook),
                                   sizeof(kPrologue), kPrologue, sizeof(kPrologue)))
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[RemoteSmoothing] stands down: entry detour at 0x%08X failed", simulate);
            return;
        }
        g_Installed = true;
        if (tauMs > 0)
            LogShimA(LogLevel::Info, kComponent,
                     "[RemoteSmoothing] enabled: tau=%d ms (rotation %.0f ms), snap %.0f m, detour 0x%08X",
                     tauMs, tauMs / RemoteSmoothing::kRotationTauDivisor, RemoteSmoothing::kSnapDistance, simulate);
        else
            LogShimA(LogLevel::Info, kComponent,
                     "[RemoteSmoothing] smoothing off; detour 0x%08X installed for remote pose holds", simulate);
    }

    bool HoldRemotePose(uint32_t handle, const double (&pos)[3], const float (&rot)[9])
    {
        if (!g_Installed || g_Faulted || !handle) return false;
        RemoteSmoothing::Transform pose{};
        for (int i = 0; i < 9; ++i) pose.m[i] = rot[i];
        for (int i = 0; i < 3; ++i)
        {
            if (!std::isfinite(pos[i])) return false;
            pose.p[i] = pos[i];
        }
        if (!RemoteSmoothing::IsRotation(pose.m)) return false;

        void* go = GameObjectFromHandleGog(static_cast<int>(handle));
        if (!go) return false;
        void* obj = nullptr;
        if (!Hooks::TryGetGameObjectObj76(go, obj) || !obj) return false;
        float now = 0.0f;
        __try
        {
            const auto o = reinterpret_cast<uintptr_t>(obj);
            const auto g = reinterpret_cast<uintptr_t>(go);
            if (!At<uint8_t>(g_IsNetGameAddr)) return false;
            if (At<uint32_t>(o + kObjFlagsOffset) & kObjFlagDeleted) return false;
            if (At<uint8_t>(g + kGoObjectTypeOffset) != kObjectTypeRemote) return false;
            now = g_GameTime();
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            InterlockedExchange(&g_Faulted, 1);
            return false;
        }
        if (!g_Holds.Set(go, handle, pose, now)) return false;
        // Whether a script runs before or after this frame's Simulate is
        // UNVERIFIED, so the pose is written now as well as in the hook.
        return WritePose(obj, go, pose);
    }

    void ResetRemotePoseHolds()
    {
        g_Holds.Clear();
    }
}
