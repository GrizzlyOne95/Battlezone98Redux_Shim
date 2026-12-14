// camera_shake.cpp
// BZR Open Shim - camera shake comfort setting ([Display] CameraShake, #1477).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Redux has no cosmetic camera shake to scale. A quake shakes the view because
// EarthQuake::Simulate adds random velocity and turn rate to every craft, and
// the cockpit and chase cameras sit on the player's craft. That is simulation
// state (Docs/CAMERA_COMFORT_RESEARCH.md), so this setting never touches it.
// Instead it changes which way the frame is drawn from, and puts the camera
// back before anything else can read it.
//
// Statically traced against GOG Redux 2.2.301 (nothing here was run in game):
//  - The frame function 0x00618130 runs the simulation and the view callback
//    (which writes the main camera record 0x008EAAE0 through SetCameraMatrix
//    0x00689090), then the audio update (which reads the camera position),
//    and only then, at 0x0061822D:
//        call GetCameraRecord 0x00439E60 ; push eax
//        call 0x006175C0   (cdecl CAMERA*: submits the world)      0x00618233
//        add esp,4
//        call 0x00682540   (cdecl void: the Ogre frame render)     0x0061823B
//  - SetCameraMatrix(CAMERA*, const MAT_3D*) writes exactly: the position
//    (+0x160), four frustum corners (+0x178..+0x1D7), their bounding sphere
//    (+0x80..+0x9F) and the inverse matrix (+0x40..+0x7F, via 0x008203F0:
//    rotation transposed, position negated and rotated).
//  - The quake is one global EarthQuake object; its strength is the float at
//    +0x28 and Simulate does nothing unless it is above zero.
//  - View mode [0x008EAAD8]: 0 cockpit / first person, 1 chase.
//
// So the first call is redirected to a thunk that, when a quake is running in
// single player in one of those two views, saves the bytes SetCameraMatrix
// owns, calls SetCameraMatrix with a steadied rotation (same position), and
// draws. The second call is redirected to a thunk that draws and then puts
// the saved bytes back, so the simulation, AI, mission scripts, audio and the
// next frame's view callback all see the stock camera. The steadying itself
// is include/camera_shake_policy.h (host tested).
//
// Single player only: quake weapons disturb aim on purpose, so a steadier
// view in a network game would be an advantage, and not every reader of the
// camera record inside the two draw calls has been traced.
#include "camera_shake.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "camera_shake_policy.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace BZROpenShim::CameraShake
{
    namespace
    {
        constexpr const char* kComponent = "camshake";
        constexpr const char* kIniKey = "CameraShake";
        constexpr const char* kUnavailable =
            "Unavailable: Camera Shake did not hook on this game build (see openshim.log).";

        constexpr size_t kRenderWorldCallOffset = 0x15; // E8 rel32 -> submit world
        constexpr size_t kFrameRenderCallOffset = 0x1D; // E8 rel32 -> Ogre frame render
        constexpr size_t kQuakeObjectOperandOffset = 0xF; // mov ecx, offset earthQuake
        constexpr size_t kQuakeScaleOffset = 0x28;

        // The two byte ranges of the camera record that SetCameraMatrix writes.
        constexpr size_t kCameraInverseOffset = 0x40;  // inverse MAT_3D, then the bounding sphere
        constexpr size_t kCameraInverseBytes = 0x60;   // +0x40..+0x9F
        constexpr size_t kCameraPositionOffset = 0x160; // position, then four frustum corners
        constexpr size_t kCameraPositionBytes = 0x78;  // +0x160..+0x1D7

        // The engine's MAT_3D: three basis rows, then a double position.
        struct EngineMatrix
        {
            float right[3];
            float up[3];
            float front[3];
            float pad;
            double position[3];
        };
        static_assert(sizeof(EngineMatrix) == 0x40, "MAT_3D is 0x40 bytes");
        static_assert(offsetof(EngineMatrix, position) == 0x28, "MAT_3D position is at +0x28");

        using FnRenderWorld = void(__cdecl*)(void* camera);
        using FnFrameRender = void(__cdecl*)();
        using FnSetCameraMatrix = void(__cdecl*)(void* camera, const EngineMatrix* matrix);

        volatile LONG g_Mode = CameraShakePolicy::kModeStock;
        int g_LoggedMode = -1;
        int g_BindState = 0; // 0 untried, 1 bound + both calls redirected, -1 failed
        FnRenderWorld g_RenderWorld = nullptr;
        FnFrameRender g_FrameRender = nullptr;
        FnSetCameraMatrix g_SetCameraMatrix = nullptr;
        const volatile float* g_QuakeScale = nullptr;
        const volatile uint32_t* g_ViewMode = nullptr;

        CameraShakePolicy::State g_State;
        LARGE_INTEGER g_LastFrameTicks = {};
        double g_SecondsPerTick = 0.0;

        // The frame in flight: what the stock camera held, and what was drawn.
        uint8_t* g_AppliedCamera = nullptr;
        uint8_t g_StockInverse[kCameraInverseBytes];
        uint8_t g_StockPosition[kCameraPositionBytes];
        uint8_t g_DrawnInverse[kCameraInverseBytes];
        uint8_t g_DrawnPosition[kCameraPositionBytes];

        // One log pair per quake, so a live test can be read from the log.
        bool g_Steadying = false;
        unsigned g_SteadiedFrames = 0;
        double g_WorstCorrection = 0.0;
        bool g_ForeignWriteLogged = false;

        double FrameSeconds()
        {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            const double dt = g_LastFrameTicks.QuadPart != 0
                ? static_cast<double>(now.QuadPart - g_LastFrameTicks.QuadPart) * g_SecondsPerTick
                : 0.0;
            g_LastFrameTicks = now;
            return dt;
        }

        void NoteSteadyingEnded()
        {
            if (!g_Steadying)
                return;
            g_Steadying = false;
            LogShimA(LogLevel::Info, kComponent,
                     "[CAMSHAKE] steadying ended: %u frames drawn steadied, largest correction %.2f degrees",
                     g_SteadiedFrames, g_WorstCorrection * (180.0 / 3.14159265358979323846));
        }

        // Puts back what the stock camera held, unless something else wrote
        // the record while it was borrowed: then that writer's values stand.
        void RestoreCamera()
        {
            uint8_t* camera = g_AppliedCamera;
            if (!camera)
                return;
            g_AppliedCamera = nullptr;
            if (std::memcmp(camera + kCameraInverseOffset, g_DrawnInverse, kCameraInverseBytes) != 0 ||
                std::memcmp(camera + kCameraPositionOffset, g_DrawnPosition, kCameraPositionBytes) != 0)
            {
                if (!g_ForeignWriteLogged)
                {
                    g_ForeignWriteLogged = true;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[CAMSHAKE] the camera record changed during the draw; leaving the new values "
                             "in place (logged once)");
                }
                return;
            }
            std::memcpy(camera + kCameraInverseOffset, g_StockInverse, kCameraInverseBytes);
            std::memcpy(camera + kCameraPositionOffset, g_StockPosition, kCameraPositionBytes);
        }

        void SteadyCamera(void* cameraPtr)
        {
            const int mode = static_cast<int>(g_Mode);
            const double dt = FrameSeconds();
            const bool quake = *g_QuakeScale > 0.0f;
            // Cheap exits first: Stock, or no quake and nothing fading out.
            if (mode == CameraShakePolicy::kModeStock || (!quake && !(g_State.gate > 0.0)))
            {
                g_State = CameraShakePolicy::State{};
                NoteSteadyingEnded();
                return;
            }
            const bool eligible = CameraShakePolicy::IsSteadiedViewMode(*g_ViewMode) &&
                                  Hooks::IsSinglePlayerSession();

            uint8_t* camera = static_cast<uint8_t*>(cameraPtr);
            float inverse[9];
            double position[3];
            std::memcpy(inverse, camera + kCameraInverseOffset, sizeof(inverse));
            std::memcpy(position, camera + kCameraPositionOffset, sizeof(position));
            // The record keeps the inverse; its rotation is the transpose.
            const CameraShakePolicy::Basis raw = {
                { inverse[0], inverse[3], inverse[6] },
                { inverse[1], inverse[4], inverse[7] },
                { inverse[2], inverse[5], inverse[8] },
            };
            CameraShakePolicy::Basis drawn;
            if (!CameraShakePolicy::Step(g_State, mode, eligible, quake, dt, raw, drawn))
            {
                if (!(g_State.gate > 0.0))
                    NoteSteadyingEnded();
                return;
            }

            EngineMatrix matrix;
            std::memcpy(matrix.right, drawn.right, sizeof(matrix.right));
            std::memcpy(matrix.up, drawn.up, sizeof(matrix.up));
            std::memcpy(matrix.front, drawn.front, sizeof(matrix.front));
            matrix.pad = 0.0f;
            std::memcpy(matrix.position, position, sizeof(matrix.position));

            std::memcpy(g_StockInverse, camera + kCameraInverseOffset, kCameraInverseBytes);
            std::memcpy(g_StockPosition, camera + kCameraPositionOffset, kCameraPositionBytes);
            g_SetCameraMatrix(camera, &matrix);
            std::memcpy(g_DrawnInverse, camera + kCameraInverseOffset, kCameraInverseBytes);
            std::memcpy(g_DrawnPosition, camera + kCameraPositionOffset, kCameraPositionBytes);
            g_AppliedCamera = camera;

            CameraShakePolicy::Quat rawQuat, drawnQuat;
            if (CameraShakePolicy::BasisToQuat(raw, rawQuat) && CameraShakePolicy::BasisToQuat(drawn, drawnQuat))
            {
                const double correction = CameraShakePolicy::AngleBetween(rawQuat, drawnQuat);
                if (!g_Steadying)
                {
                    g_Steadying = true;
                    g_SteadiedFrames = 0;
                    g_WorstCorrection = 0.0;
                    LogShimA(LogLevel::Info, kComponent,
                             "[CAMSHAKE] steadying started: mode %d, quake strength %.3f, view mode %u",
                             mode, static_cast<double>(*g_QuakeScale), static_cast<unsigned>(*g_ViewMode));
                }
                if (correction > g_WorstCorrection)
                    g_WorstCorrection = correction;
            }
            ++g_SteadiedFrames;
        }

        void __cdecl RenderWorldThunk(void* camera)
        {
            // A draw that never reached the second thunk (an exception caught
            // above it) must not leave a borrowed camera behind.
            RestoreCamera();
            if (g_BindState > 0 && camera)
                SteadyCamera(camera);
            g_RenderWorld(camera);
        }

        void __cdecl FrameRenderThunk()
        {
            g_FrameRender();
            RestoreCamera();
        }

        uint32_t Rel32Target(uint32_t call)
        {
            return call + 5 + *reinterpret_cast<const int32_t*>(static_cast<uintptr_t>(call) + 1);
        }

        bool Bind()
        {
            if (g_BindState != 0)
                return g_BindState > 0;
            g_BindState = -1;
            uint32_t calls = 0, renderWorld = 0, frameRender = 0, setMatrix = 0, quakeWrapper = 0, viewMode = 0;
            const HookEngine::EngineRow rows[] = {
                { "CameraShakeFrameDrawCalls", &calls },
                { "CameraShakeRenderWorld", &renderWorld },
                { "CameraShakeFrameRender", &frameRender },
                { "CameraShakeSetCameraMatrix", &setMatrix },
                { "CameraShakeScriptStartQuake", &quakeWrapper },
                { "CameraShakeViewMode", &viewMode },
            };
            if (!HookEngine::BindEngineRows("Camera shake", rows))
            {
                Hooks::MarkOptionHookFailed(kIniKey, kUnavailable);
                return false;
            }
            const uint32_t renderWorldCall = calls + kRenderWorldCallOffset;
            const uint32_t frameRenderCall = calls + kFrameRenderCallOffset;
            if (Rel32Target(renderWorldCall) != renderWorld || Rel32Target(frameRenderCall) != frameRender)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[CAMSHAKE] stands down: the frame's draw calls go to 0x%08X and 0x%08X, not the "
                         "stock 0x%08X and 0x%08X",
                         Rel32Target(renderWorldCall), Rel32Target(frameRenderCall), renderWorld, frameRender);
                Hooks::MarkOptionHookFailed(kIniKey, kUnavailable);
                return false;
            }
            LARGE_INTEGER frequency;
            if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
            {
                Hooks::MarkOptionHookFailed(kIniKey, kUnavailable);
                return false;
            }
            g_SecondsPerTick = 1.0 / static_cast<double>(frequency.QuadPart);
            g_RenderWorld = reinterpret_cast<FnRenderWorld>(static_cast<uintptr_t>(renderWorld));
            g_FrameRender = reinterpret_cast<FnFrameRender>(static_cast<uintptr_t>(frameRender));
            g_SetCameraMatrix = reinterpret_cast<FnSetCameraMatrix>(static_cast<uintptr_t>(setMatrix));
            const uint32_t quakeObject =
                *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(quakeWrapper) + kQuakeObjectOperandOffset);
            g_QuakeScale = reinterpret_cast<const volatile float*>(static_cast<uintptr_t>(quakeObject) + kQuakeScaleOffset);
            g_ViewMode = reinterpret_cast<const volatile uint32_t*>(static_cast<uintptr_t>(viewMode));

            // The restore side goes in first: alone it only draws. The steady
            // side acts only once both are in (g_BindState).
            if (!Hooks::RedirectCallTarget(frameRenderCall, frameRender,
                                           reinterpret_cast<uintptr_t>(&FrameRenderThunk)) ||
                !Hooks::RedirectCallTarget(renderWorldCall, renderWorld,
                                           reinterpret_cast<uintptr_t>(&RenderWorldThunk)))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[CAMSHAKE] stands down: draw calls at 0x%08X / 0x%08X not redirected",
                         renderWorldCall, frameRenderCall);
                Hooks::MarkOptionHookFailed(kIniKey, kUnavailable);
                return false;
            }
            g_BindState = 1;
            LogShimA(LogLevel::Info, kComponent,
                     "[CAMSHAKE] installed: draw calls 0x%08X and 0x%08X, SetCameraMatrix 0x%08X, quake "
                     "strength at 0x%08X, view mode at 0x%08X",
                     renderWorldCall, frameRenderCall, setMatrix,
                     static_cast<uint32_t>(quakeObject + kQuakeScaleOffset), viewMode);
            return true;
        }

        int ReadMode()
        {
            std::string value;
            if (!TryGetUserConfigString("Display", kIniKey, value))
                return CameraShakePolicy::kModeStock;
            int mode = CameraShakePolicy::kModeStock;
            if (!CameraShakePolicy::ParseMode(value.c_str(), mode))
            {
                LogShimA(LogLevel::Warn, kComponent, "[CAMSHAKE] unrecognised CameraShake=%s; using Stock",
                         value.c_str());
                return CameraShakePolicy::kModeStock;
            }
            return mode;
        }

        void Apply(int mode)
        {
            if (mode != CameraShakePolicy::kModeStock && !Bind())
                mode = CameraShakePolicy::kModeStock;
            InterlockedExchange(&g_Mode, mode);
            if (mode != g_LoggedMode)
            {
                g_LoggedMode = mode;
                LogShimA(LogLevel::Info, kComponent, "[CAMSHAKE] mode %d (%s)", mode,
                         mode == CameraShakePolicy::kModeOff ? "off"
                         : mode == CameraShakePolicy::kModeReduced ? "reduced" : "stock");
            }
        }
    }

    void Initialize()
    {
        Apply(ReadMode());
    }

    void ReloadConfig()
    {
        Apply(ReadMode());
    }
}
