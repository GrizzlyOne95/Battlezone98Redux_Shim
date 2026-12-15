// camera_shake.cpp
// BZR Open Shim - camera shake comfort setting ([Display] CameraShake, #1477).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// The view shakes in Redux for two different reasons, and the setting treats
// them differently. Statically traced against GOG Redux 2.2.301; nothing
// here was run in game.
//
// 1. The collision screen shake: a drawn effect, scaled directly.
//    When an entity flagged 0x10 at +0x14 (read as the player's) takes a hit
//    worth more than 20 in the shared collision step 0x008245F0, that step
//    calls 0x008244F0 with (worth - 20) / 2, which arms one global shake
//    (0x009467A4..B0). While it is armed, the world-submit routine calls
//        0x006176DB  call 0x00824250   (is a shake armed?)
//        0x006176E8  call 0x00824270   (cdecl CAMERA*)
//    and 0x00824270 decays the shake, builds a small random rotation whose
//    three angles are all (shake * [camera+0x24] / 320) times a noise
//    value, and multiplies it into the camera's inverse matrix
//    (+0x40..+0x7F). It reads and writes nothing else of the camera, and
//    the only other state it writes is the shake's own decay. The angles
//    are linear in [camera+0x24].
//    The call at 0x006176E8 is redirected to a thunk that runs the stock
//    routine on a copy of the camera's first 0x80 bytes with that factor
//    multiplied by 1 / 0.5 / 0, so the shake still decays exactly as stock,
//    and copies the resulting matrix back only when the factor is not zero.
//
// 2. Shakes that push the craft: steadied in the drawn view only.
//    The cockpit and chase cameras sit on the player's craft, and three
//    things rock the craft itself:
//  - an earthquake (EarthQuake::Simulate adds random velocity and turn rate
//    to every craft while its strength is above zero);
//  - a ground wave (SeismicWave::Simulate, ordnance class "seismic"): the
//    Thumper's, and the ring of them a Day Wrecker's blast sends out;
//  - an explosion whose ODF has omegaShake (Explosion::Simulate); in the
//    stock data that is the ground-shake blast xgndshk, the engine's global
//    xplGround, which two Explode routines add when something big blows up.
// All of that is simulation state (Docs/CAMERA_COMFORT_RESEARCH.md), so this
// setting never touches it. Instead it changes which way the frame is drawn
// from, and puts the camera back before anything else can read it.
//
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
// So the first call is redirected to a thunk that, while a shake is reported
// in single player in one of those two views, saves the bytes SetCameraMatrix
// owns, calls SetCameraMatrix with a steadied rotation (same position), and
// draws. The second call is redirected to a thunk that draws and then puts
// the saved bytes back, so the simulation, AI, mission scripts, audio and the
// next frame's view callback all see the stock camera. The steadying itself
// is include/camera_shake_policy.h (host tested).
//
// When such a shake is running:
//  - the earthquake is read straight from its strength float;
//  - the other two have no flag to read, so one call inside each is
//    redirected to a thunk that looks at whose craft is being pushed, notes
//    the time if it is the player's, and then makes the stock call with the
//    stock argument and returns its result untouched:
//        Explosion::Simulate    0x004CA6C7  call 0x0045C490 (ecx = the object
//                                           about to be shaken; returns its
//                                           motion record, object+0x114)
//        SeismicWave::Simulate  0x005D06D7  call 0x0045C490 (same, in the
//                                           branch that writes the turn rate)
//    The thunks write nothing but this file's own "shake until" tick.
//
// Single player only: shake weapons disturb aim on purpose, so a steadier
// view in a network game would be an advantage, and not every reader of the
// camera record inside the two draw calls has been traced.
#include "camera_shake.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "camera_shake_policy.h"
#include "engine_globals.h"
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

        // The trigger sites: where the call sits in each guarded row.
        constexpr size_t kBlastCallOffset = 0x3;     // after mov ecx,[ebp-0x3C]
        constexpr size_t kWaveCallOffset = 0x6;      // after mov ecx,[ebp-0x258]

        // The collision screen shake: where its call sits in the guarded
        // row, and the only camera bytes the stock routine reads or writes.
        constexpr size_t kImpactShakeCallOffset = 0xD;      // after push ecx
        constexpr size_t kImpactShakeAmplitudeOffset = 0x24; // float, read only
        constexpr size_t kImpactShakeMatrixOffset = 0x40;    // the inverse matrix
        constexpr size_t kImpactShakeMatrixBytes = 0x40;
        constexpr size_t kImpactShakeCameraBytes = 0x80;     // covers both

        // The two byte ranges of the camera record that SetCameraMatrix writes.
        constexpr size_t kCameraInverseOffset = 0x40;  // inverse MAT_3D, then the bounding sphere
        constexpr size_t kCameraInverseBytes = 0x60;   // +0x40..+0x9F
        constexpr size_t kCameraPositionOffset = 0x160; // position, then four frustum corners
        constexpr size_t kCameraPositionBytes = 0x78;  // +0x160..+0x1D7

        // The same bytes as the four things SetCameraMatrix computes, so a
        // restore can be decided for each on its own.
        struct CameraPart
        {
            size_t offset; // in the camera record
            size_t bytes;
            bool inverseRange; // which saved copy holds it
            size_t savedOffset;
        };
        constexpr CameraPart kCameraParts[] = {
            { 0x40, 0x40, true, 0x00 },   // inverse matrix
            { 0x80, 0x20, true, 0x40 },   // bounding sphere
            { 0x160, 0x18, false, 0x00 }, // position
            { 0x178, 0x60, false, 0x18 }, // four frustum corners
        };

        // What reported the shake, for the log.
        constexpr unsigned kSourceQuake = 1u;
        constexpr unsigned kSourceBlast = 2u;
        constexpr unsigned kSourceWave = 4u;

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
        // thiscall with no stack arguments, called as fastcall with edx unused.
        using FnMotionRecord = void*(__fastcall*)(void* object, void* unused);
        using FnImpactShake = void(__cdecl*)(void* camera);

        volatile LONG g_Mode = CameraShakePolicy::kModeStock;
        int g_LoggedMode = -1;
        int g_BindState = 0; // 0 untried, 1 bound + both calls redirected, -1 failed
        FnRenderWorld g_RenderWorld = nullptr;
        FnFrameRender g_FrameRender = nullptr;
        FnSetCameraMatrix g_SetCameraMatrix = nullptr;
        const volatile float* g_QuakeScale = nullptr;
        const volatile uint32_t* g_ViewMode = nullptr;
        FnMotionRecord g_MotionRecord = nullptr;
        FnImpactShake g_ImpactShake = nullptr;
        void* const volatile* g_UserObjectSlot = nullptr;

        // Shakes reported by the trigger thunks. The simulation and the draw
        // run on the same thread (the frame function calls both), so these
        // need no lock.
        CameraShakePolicy::ShakeHold g_Hold;
        unsigned g_ReportedSources = 0; // since the last drawn frame

        CameraShakePolicy::State g_State;
        LARGE_INTEGER g_LastFrameTicks = {};
        double g_SecondsPerTick = 0.0;

        // The frame in flight: what the stock camera held, and what was drawn.
        uint8_t* g_AppliedCamera = nullptr;
        uint8_t g_StockInverse[kCameraInverseBytes];
        uint8_t g_StockPosition[kCameraPositionBytes];
        uint8_t g_DrawnInverse[kCameraInverseBytes];
        uint8_t g_DrawnPosition[kCameraPositionBytes];

        // One log pair per shake, so a live test can be read from the log.
        bool g_Steadying = false;
        unsigned g_SteadiedFrames = 0;
        unsigned g_RunSources = 0;
        unsigned g_RunForeignWrites = 0;
        double g_WorstCorrection = 0.0;
        bool g_ForeignWriteLogged = false;
        bool g_BadBasisLogged = false;
        int g_ImpactShakeLoggedMode = -1;

        const char* SourceNames(unsigned sources, char* buffer, size_t size)
        {
            _snprintf_s(buffer, size, _TRUNCATE, "%s%s%s",
                        (sources & kSourceQuake) ? " quake" : "",
                        (sources & kSourceBlast) ? " explosion" : "",
                        (sources & kSourceWave) ? " wave" : "");
            return buffer[0] ? buffer + 1 : "none";
        }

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
            char names[32];
            LogShimA(LogLevel::Info, kComponent,
                     "[CAMSHAKE] steadying ended: %u frames drawn steadied, largest correction %.2f degrees, "
                     "sources %s, %u camera parts left as another writer set them",
                     g_SteadiedFrames, g_WorstCorrection * (180.0 / 3.14159265358979323846),
                     SourceNames(g_RunSources, names, sizeof(names)), g_RunForeignWrites);
        }

        // Puts back what the stock camera held. Each of the four things
        // SetCameraMatrix computes is judged on its own: a part something
        // else wrote while the record was borrowed keeps that writer's
        // values, and every part still holding what was drawn goes back to
        // stock, so the steadied view can never outlive the draw.
        void RestoreCamera()
        {
            uint8_t* camera = g_AppliedCamera;
            if (!camera)
                return;
            g_AppliedCamera = nullptr;
            unsigned foreign = 0;
            for (const CameraPart& part : kCameraParts)
            {
                const uint8_t* drawn = (part.inverseRange ? g_DrawnInverse : g_DrawnPosition) + part.savedOffset;
                const uint8_t* stock = (part.inverseRange ? g_StockInverse : g_StockPosition) + part.savedOffset;
                if (std::memcmp(camera + part.offset, drawn, part.bytes) == 0)
                    std::memcpy(camera + part.offset, stock, part.bytes);
                else
                    ++foreign;
            }
            if (foreign == 0)
                return;
            g_RunForeignWrites += foreign;
            if (!g_ForeignWriteLogged)
            {
                g_ForeignWriteLogged = true;
                LogShimA(LogLevel::Warn, kComponent,
                         "[CAMSHAKE] %u of 4 parts of the camera record changed during the draw; those keep "
                         "the new values, the rest are back to stock (logged once)",
                         foreign);
            }
        }

        void SteadyCamera(void* cameraPtr)
        {
            const int mode = static_cast<int>(g_Mode);
            const double dt = FrameSeconds();
            const bool quake = *g_QuakeScale > 0.0f;
            const bool held = CameraShakePolicy::ShakeHeld(g_Hold, GetTickCount());
            const bool shakeActive = quake || held;
            const unsigned sources = g_ReportedSources | (quake ? kSourceQuake : 0u);
            g_ReportedSources = 0;
            // Cheap exits first: Stock, or no shake and nothing fading out.
            if (mode == CameraShakePolicy::kModeStock || (!shakeActive && !(g_State.gate > 0.0)))
            {
                g_State = CameraShakePolicy::State{};
                NoteSteadyingEnded();
                g_RunSources = 0;
                return;
            }
            // Reports arrive a frame or more before the first steadied one.
            g_RunSources |= sources;
            const bool eligible = CameraShakePolicy::IsSteadiedViewMode(*g_ViewMode) &&
                                  Hooks::IsSinglePlayerSession();

            uint8_t* camera = static_cast<uint8_t*>(cameraPtr);
            float inverse[9];
            double position[3];
            std::memcpy(inverse, camera + kCameraInverseOffset, sizeof(inverse));
            std::memcpy(position, camera + kCameraPositionOffset, sizeof(position));
            CameraShakePolicy::Basis raw;
            CameraShakePolicy::BasisFromInverse(inverse, raw);
            CameraShakePolicy::Quat rawQuat = { 1, 0, 0, 0 };
            if (!CameraShakePolicy::BasisToQuat(raw, rawQuat))
            {
                if (!g_BadBasisLogged)
                {
                    g_BadBasisLogged = true;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[CAMSHAKE] the camera record's rotation is not one this can steady (not "
                             "orthonormal); such frames are drawn stock (logged once)");
                }
            }
            CameraShakePolicy::Basis drawn;
            if (!CameraShakePolicy::Step(g_State, mode, eligible, shakeActive, dt, raw, drawn))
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

            if (!g_Steadying)
            {
                g_Steadying = true;
                g_SteadiedFrames = 0;
                g_RunForeignWrites = 0;
                g_WorstCorrection = 0.0;
                char names[32];
                LogShimA(LogLevel::Info, kComponent,
                         "[CAMSHAKE] steadying started: mode %d, sources %s, quake strength %.3f, view mode %u",
                         mode, SourceNames(g_RunSources, names, sizeof(names)),
                         static_cast<double>(*g_QuakeScale), static_cast<unsigned>(*g_ViewMode));
            }
            CameraShakePolicy::Quat drawnQuat;
            if (CameraShakePolicy::BasisToQuat(drawn, drawnQuat))
            {
                const double correction = CameraShakePolicy::AngleBetween(rawQuat, drawnQuat);
                if (correction > g_WorstCorrection)
                    g_WorstCorrection = correction;
            }
            ++g_SteadiedFrames;
        }

        uint32_t Rel32Target(uint32_t call)
        {
            return call + 5 + *reinterpret_cast<const int32_t*>(static_cast<uintptr_t>(call) + 1);
        }

        void __cdecl RenderWorldThunk(void* camera)
        {
            // A draw that never reached the second thunk must not leave a
            // borrowed camera behind.
            RestoreCamera();
            if (g_BindState > 0 && camera)
                SteadyCamera(camera);
            __try
            {
                g_RenderWorld(camera);
            }
            __finally
            {
                // On the normal path the second thunk restores, after the
                // frame render has read the steadied record.
                if (AbnormalTermination())
                    RestoreCamera();
            }
        }

        void __cdecl FrameRenderThunk()
        {
            __try
            {
                g_FrameRender();
            }
            __finally
            {
                RestoreCamera();
            }
        }

        void ReportShake(unsigned source, unsigned holdMs)
        {
            CameraShakePolicy::MarkShake(g_Hold, GetTickCount(), holdMs);
            g_ReportedSources |= source;
        }

        // The object an explosion or a wave is about to shake arrives in ecx.
        void* __fastcall BlastMotionRecordThunk(void* object, void* /*unused*/)
        {
            if (static_cast<int>(g_Mode) != CameraShakePolicy::kModeStock && object && object == *g_UserObjectSlot)
                ReportShake(kSourceBlast, CameraShakePolicy::kPushHoldMs);
            return g_MotionRecord(object, nullptr);
        }

        void* __fastcall WaveMotionRecordThunk(void* object, void* /*unused*/)
        {
            if (static_cast<int>(g_Mode) != CameraShakePolicy::kModeStock && object && object == *g_UserObjectSlot)
                ReportShake(kSourceWave, CameraShakePolicy::kPushHoldMs);
            return g_MotionRecord(object, nullptr);
        }

        // The game's own collision screen shake, called from inside the
        // world submit while a shake is armed. The stock routine runs on a
        // copy of the bytes it uses, with its amplitude factor scaled, so
        // the shake decays exactly as stock whatever the setting.
        void __cdecl ImpactShakeThunk(void* cameraPtr)
        {
            const int mode = static_cast<int>(g_Mode);
            uint8_t* camera = static_cast<uint8_t*>(cameraPtr);
            if (mode == CameraShakePolicy::kModeStock || !cameraPtr || !Hooks::IsSinglePlayerSession())
            {
                g_ImpactShake(cameraPtr);
                // Only if the setting changed inside this very draw: keep
                // the restore's record of what was drawn in step.
                if (camera && g_AppliedCamera == camera)
                    std::memcpy(g_DrawnInverse, camera + kCameraInverseOffset, kImpactShakeMatrixBytes);
                return;
            }
            alignas(16) uint8_t scratch[kImpactShakeCameraBytes];
            std::memcpy(scratch, camera, sizeof(scratch));
            const float scale = CameraShakePolicy::ImpactShakeScale(mode);
            float amplitude;
            std::memcpy(&amplitude, scratch + kImpactShakeAmplitudeOffset, sizeof(amplitude));
            amplitude *= scale;
            std::memcpy(scratch + kImpactShakeAmplitudeOffset, &amplitude, sizeof(amplitude));
            g_ImpactShake(scratch);
            if (scale > 0.0f)
            {
                std::memcpy(camera + kImpactShakeMatrixOffset, scratch + kImpactShakeMatrixOffset,
                            kImpactShakeMatrixBytes);
                // If the view is being steadied this frame, this is part of
                // what is drawn, and the restore puts the stock matrix back.
                if (g_AppliedCamera == camera)
                    std::memcpy(g_DrawnInverse, camera + kCameraInverseOffset, kImpactShakeMatrixBytes);
            }
            if (g_ImpactShakeLoggedMode != mode)
            {
                g_ImpactShakeLoggedMode = mode;
                LogShimA(LogLevel::Info, kComponent,
                         "[CAMSHAKE] collision screen shake drawn at %d%% (mode %d; logged once per mode)",
                         static_cast<int>(scale * 100.0f), mode);
            }
        }

        // The collision screen shake's call. Apart from the steadying, so a
        // failure here leaves the rest working.
        void BindImpactShake()
        {
            uint32_t site = 0, routine = 0;
            const HookEngine::EngineRow rows[] = {
                { "CameraShakeImpactShakeCall", &site },
                { "CameraShakeImpactShake", &routine },
            };
            if (!HookEngine::BindEngineRows("Camera shake collision shake", rows))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[CAMSHAKE] the collision screen shake is not scaled on this game build");
                return;
            }
            const uint32_t call = site + kImpactShakeCallOffset;
            g_ImpactShake = reinterpret_cast<FnImpactShake>(static_cast<uintptr_t>(routine));
            const bool installed = Rel32Target(call) == routine &&
                                   Hooks::RedirectCallTarget(call, routine,
                                                             reinterpret_cast<uintptr_t>(&ImpactShakeThunk));
            LogShimA(installed ? LogLevel::Info : LogLevel::Warn, kComponent,
                     "[CAMSHAKE] collision screen shake call 0x%08X %s", call,
                     installed ? "installed" : "NOT installed");
        }

        // The two trigger sites. Without them the earthquake is still
        // steadied (its strength is read directly), so a failure here is
        // logged and the setting stays available.
        void BindTriggers()
        {
            uint32_t blastSite = 0, waveSite = 0, motionRecord = 0;
            const HookEngine::EngineRow rows[] = {
                { "CameraShakeBlastShakeTarget", &blastSite },
                { "CameraShakeWaveShakeTarget", &waveSite },
                { "CameraShakeMotionRecord", &motionRecord },
            };
            const uintptr_t userObjectSlot = EngineGlobals::UserObjectSlot();
            if (!HookEngine::BindEngineRows("Camera shake triggers", rows) || !userObjectSlot)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[CAMSHAKE] ground wave and explosion shakes are not steadied on this game build; "
                         "earthquakes still are");
                return;
            }
            const uint32_t blastCall = blastSite + kBlastCallOffset;
            const uint32_t waveCall = waveSite + kWaveCallOffset;
            if (Rel32Target(blastCall) != motionRecord || Rel32Target(waveCall) != motionRecord)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[CAMSHAKE] ground wave and explosion shakes are not steadied: the calls at 0x%08X and "
                         "0x%08X do not go to the stock target; earthquakes still are",
                         blastCall, waveCall);
                return;
            }
            g_UserObjectSlot = reinterpret_cast<void* const volatile*>(userObjectSlot);
            g_MotionRecord = reinterpret_cast<FnMotionRecord>(static_cast<uintptr_t>(motionRecord));
            const bool blast = Hooks::RedirectCallTarget(blastCall, motionRecord,
                                                         reinterpret_cast<uintptr_t>(&BlastMotionRecordThunk));
            const bool wave = Hooks::RedirectCallTarget(waveCall, motionRecord,
                                                        reinterpret_cast<uintptr_t>(&WaveMotionRecordThunk));
            LogShimA(blast && wave ? LogLevel::Info : LogLevel::Warn, kComponent,
                     "[CAMSHAKE] shake triggers: explosion 0x%08X %s, ground wave 0x%08X %s", blastCall,
                     blast ? "installed" : "NOT installed", waveCall, wave ? "installed" : "NOT installed");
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
                LogShimA(LogLevel::Warn, kComponent, "[CAMSHAKE] stands down: no high-resolution timer");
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
            const bool frameRedirected = Hooks::RedirectCallTarget(frameRenderCall, frameRender,
                                                                   reinterpret_cast<uintptr_t>(&FrameRenderThunk));
            if (!frameRedirected ||
                !Hooks::RedirectCallTarget(renderWorldCall, renderWorld,
                                           reinterpret_cast<uintptr_t>(&RenderWorldThunk)))
            {
                // Put the first call back so a half-bound build is stock again.
                if (frameRedirected &&
                    !Hooks::RedirectCallTarget(frameRenderCall, reinterpret_cast<uintptr_t>(&FrameRenderThunk),
                                               frameRender))
                    LogShimA(LogLevel::Warn, kComponent,
                             "[CAMSHAKE] could not restore the draw call at 0x%08X (its thunk only draws)",
                             frameRenderCall);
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
            BindTriggers();
            BindImpactShake();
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
