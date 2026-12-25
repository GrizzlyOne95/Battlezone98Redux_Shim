// photo_mode.cpp
// BZR Open Shim - Offline / Single-Player Photo Mode
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Architecture (verified against GOG 2.2.301):
//   - Strictly single-player / offline only (IsNetGameFlag == 0).
//   - Pauses simulation cleanly via stock PauseToggle (0x00821050), which
//     freezes physics, AI, timers, music, and 3D audio while GameLoop::Frame
//     continues pumping PausedFrame (0x00617F50) -> FrameRenderOgre (0x00682540).
//   - Four rel32 call redirects (no stolen bytes, fail-closed):
//       1. PhotoModeUserInputCall (0x00618301 -> 0x006210A0): skipped while
//          active so DirectInput/mouse/keys never bleed into the player's craft.
//       2. PhotoModePausedKeyCheckCall (0x00617F59 -> 0x00821020): skipped
//          while active so Alt+P cannot unpause out from under Photo Mode.
//       3. PhotoModePausedOverlayCall (0x00617F6E -> 0x00617800): drives the
//          free camera, suppresses "<<< PAUSED >>>", draws optional controls
//          bar, and renders the frozen scene.
//       4. PhotoModeRenderSceneHudCall (0x0061770D -> 0x00617600): when game
//          HUD is hidden in Photo Mode, runs only UpdateCockpitNode (0x00681610)
//          so the 3D cockpit stays hidden while skipping all 2D HUD, reticles,
//          world markers, FPS counter, objectives, and chat/message boxes.
//          It still draws the world-space sprite layer (queue/layer 0x32:
//          lens flares, weapon bolts) so HUD-off shots keep the effects.
//   - Opt-in via [Display] PhotoMode = 1 in openshim.ini (default 0) or
//     OPENSHIM_PHOTO_MODE=1. Off installs nothing. The setting is cached and
//     re-read by ReloadConfig() when the Options page saves it.
//   - Input: the engine clears a held key or mouse button only when its
//     release is delivered, so releases of anything the game saw pressed
//     before Photo Mode started pass through; presses made inside Photo Mode
//     stay hidden from the game until released (PhotoModePolicy::RouteKey /
//     RouteButtons).
//   - Fail-safe: the exit keys are serviced on the paused render path. Tick()
//     also exits Photo Mode if the game is no longer paused, so the keyboard
//     can never stay captured outside the paused path.

#include "photo_mode.h"
#include "photo_mode_policy.h"
#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "game_state.h"
#include "hook_engine.h"
#include "hud_visibility.h"
#include "iat_patch.h"
#include "intro_cockpit.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace BZROpenShim::PhotoMode
{
    namespace
    {
        namespace Policy = PhotoModePolicy;

        constexpr const char* kComponent = "photomode";
        constexpr const char* kIniKey = "PhotoMode";
        constexpr const char* kUnavailableReason =
            "Unavailable: Photo Mode did not hook on this game build (see openshim.log).";
        constexpr size_t kCameraRecordBytes = 0x1D8;
        constexpr size_t kCameraInvMatOffset = 0x40;
        constexpr size_t kCameraTanHalfFovYOffset = 0x28;
        constexpr size_t kCameraZoomOffset = 0x30;
        constexpr size_t kCameraPosOffset = 0x160;
        constexpr int kViewModeFreeEye = 6;
        constexpr int kPauseStatePaused = Policy::kPauseStatePaused;

        using FnVoid = void(__cdecl*)();
        using FnGetCamera = void*(__cdecl*)();
        using FnCameraArg = void(__cdecl*)(void* cam);
        using FnRenderHudPass = void(__cdecl*)(void* cam, void* userObject, int isThirdPerson);
        using FnUpdateCockpit = void(__cdecl*)(void* userObject);
        using FnRenderQueueGet = uint32_t(__cdecl*)();
        using FnRenderQueueSet = void(__cdecl*)(uint32_t group);
        using FnRenderObjectLayer = void(__cdecl*)(int layer);
        using FnSetCameraMatrix = void(__cdecl*)(void* cam, const void* mat3d);
        using FnSetCameraZoom = void(__cdecl*)(void* cam, float zoom);
        using FnTerrainFindFloor = float(__cdecl*)(double x, double z);
        using FnHudFadeText = void(__cdecl*)(void*, int, int, float*, float*, const char*, void*,
                                             uint32_t, int, int, int, int);
        using FnUiTextMeasure = void(__cdecl*)(void*, const char*, float*, float*);
        using FnHudFillRect = void(__cdecl*)(void*, int, int, int, int, uint32_t, int);
        using PFN_PeekMessageA = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
        using FnOgreWriteContentsToFile = void(__thiscall*)(void* renderTarget, const std::string& filename);

        struct Addresses
        {
            uint32_t userInputCall = 0;
            uint32_t userInputUpdate = 0;
            uint32_t pausedKeyCheckCall = 0;
            uint32_t pauseKeyCheck = 0;
            uint32_t pausedOverlayCall = 0;
            uint32_t pausedOverlayRender = 0;
            uint32_t renderSceneHudCall = 0;
            uint32_t renderHudPass = 0;
            uint32_t updateCockpitNode = 0;
            uint32_t renderQueueGet = 0;
            uint32_t renderQueueSet = 0;
            uint32_t renderObjectLayer = 0;
            uint32_t renderWorld = 0;
            uint32_t frameRenderOgre = 0;
            uint32_t pauseToggle = 0;
            uint32_t setCameraMatrix = 0;
            uint32_t setCameraZoom = 0;
            uint32_t terrainFindFloor = 0;
            uint32_t getCameraRecord = 0;
            uint32_t pauseStateFlag = 0;
            uint32_t viewModeKind = 0;
            uint32_t viewFirstPersonFlag = 0;
            uint32_t viewShowCockpitFlag = 0;
            uint32_t hudDisplayInterfaceFlag = 0;
            uint32_t isNetGameFlag = 0;
            uint32_t simLoopRunning = 0;
            uint32_t inputEditModeFlag = 0;
            uint32_t ogreContextPtr = 0;
            // Optional HUD drawing primitives (for toggleable controls bar).
            uint32_t hudFadeText = 0;
            uint32_t uiTextMeasure = 0;
            uint32_t hudFillRect = 0;
            uint32_t hudViewportWidth = 0;
            uint32_t hudViewportHeight = 0;
            uint32_t hudSpriteZ = 0;
            uint32_t hudTextStyle = 0;
            uint32_t hudPaneBuffer = 0;
        };

        Addresses g_addr;
        int g_installState = 0; // 0 = not tried, 1 = installed, -1 = failed
        bool g_overlayPrimitivesBound = false;

        std::atomic<bool> g_active{ false };
        std::atomic<bool> g_hudSuppressed{ false };
        std::atomic<bool> g_toggleRequested{ false };
        std::atomic<bool> g_exitRequested{ false };
        // Cached [Display] PhotoMode (or OPENSHIM_PHOTO_MODE): -1 = not read yet.
        std::atomic<int> g_featureEnabled{ -1 };

        // Frame-thread state (only touched on the main/frame thread).
        Policy::KeyLatch g_toggleLatch;
        Policy::HiddenKeys g_hiddenKeys;
        // The stock raw-input and legacy mouse paths are mutually exclusive in
        // the engine but Windows posts both kinds of message, so each gets its
        // own record of which presses were kept from the game.
        Policy::HiddenButtons g_hiddenButtons;
        Policy::HiddenButtons g_hiddenRawButtons;
        Policy::CameraState g_cam;
        uint8_t g_savedCamera[kCameraRecordBytes] = {};
        int g_savedViewMode = 0;
        int g_savedFirstPerson = 0;
        int g_savedShowCockpit = 0;
        int g_savedShowHud = 1;
        bool g_savedWasAlreadyPaused = false;
        bool g_cursorHidden = false;

        // Input accumulators from WndProc/PeekMessageA (same main thread).
        float g_mouseDx = 0.0f;
        float g_mouseDy = 0.0f;
        bool g_sawRawMouseThisFrame = false;
        bool g_rightMouseDown = false;
        // Frames left before a pending P capture. The controls bar and toast
        // are hidden for the whole countdown: HUD pane text drawn on one frame
        // can still be on screen a frame later, so capturing on the first
        // overlay-free frame still picked up the bar.
        int g_screenshotFramesLeft = 0;
        constexpr int kScreenshotOverlayFreeFrames = 3;
        ULONGLONG g_toastExpireMs = 0;
        char g_toastText[160] = {};

        LARGE_INTEGER g_qpcFreq = {};
        LARGE_INTEGER g_lastFrameQpc = {};

        HWND g_window = nullptr;
        WNDPROC g_prevWndProc = nullptr;
        bool g_subclassAttempted = false;
        bool g_peekAttempted = false;
        PFN_PeekMessageA g_realPeekMessageA = nullptr;

        FnOgreWriteContentsToFile g_ogreWriteContents = nullptr;
        bool g_ogreWriteResolved = false;

        // Reads the environment override and openshim.ini. This touches the
        // disk, so it runs once and again only from ReloadConfig().
        bool ReadFeatureEnabledFromConfig() noexcept
        {
            char envBuf[16] = {};
            const DWORD envLen = GetEnvironmentVariableA("OPENSHIM_PHOTO_MODE", envBuf, sizeof(envBuf));
            if (envLen > 0 && envLen < sizeof(envBuf))
                return envBuf[0] == '1' || envBuf[0] == 't' || envBuf[0] == 'T';

            bool enabled = false;
            TryGetUserConfigBool("Display", kIniKey, enabled);
            return enabled;
        }

        // Called every rendered frame and on toggle-key presses: must stay a
        // plain cached read.
        bool IsFeatureEnabled() noexcept
        {
            int state = g_featureEnabled.load(std::memory_order_acquire);
            if (state < 0)
            {
                state = ReadFeatureEnabledFromConfig() ? 1 : 0;
                g_featureEnabled.store(state, std::memory_order_release);
            }
            return state != 0;
        }

        template <typename T>
        bool SafeRead(uint32_t addr, T& out) noexcept
        {
            if (!addr)
                return false;
            __try
            {
                out = *reinterpret_cast<const volatile T*>(static_cast<uintptr_t>(addr));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        template <typename T>
        void SafeWrite(uint32_t addr, T value) noexcept
        {
            if (!addr)
                return;
            __try
            {
                *reinterpret_cast<volatile T*>(static_cast<uintptr_t>(addr)) = value;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool ReadIsNetGame() noexcept
        {
            uint8_t flag = 1;
            return !SafeRead(g_addr.isNetGameFlag, flag) || flag != 0;
        }

        bool ReadSimRunning() noexcept
        {
            uint32_t running = 0;
            return SafeRead(g_addr.simLoopRunning, running) && running != 0;
        }

        bool ReadEditModeActive() noexcept
        {
            uint32_t edit = 0;
            return SafeRead(g_addr.inputEditModeFlag, edit) && edit != 0;
        }

        Policy::EntryGate ReadEntryGate() noexcept
        {
            Policy::EntryGate gate;
            gate.featureEnabled = IsFeatureEnabled();
            gate.isNetGame = ReadIsNetGame();
            gate.simRunning = ReadSimRunning();
            gate.pauseMenuOpen = IsPauseMenuOpen();
            gate.textEditorFocused = HudVisibility::TextEditorFocused();
            gate.editModeActive = ReadEditModeActive();
            return gate;
        }

        void SetCursorHidden(bool hide) noexcept
        {
            if (hide && !g_cursorHidden)
            {
                ShowCursor(FALSE);
                g_cursorHidden = true;
            }
            else if (!hide && g_cursorHidden)
            {
                ShowCursor(TRUE);
                g_cursorHidden = false;
            }
        }

        void CenterCursorInWindow() noexcept
        {
            if (!g_window || GetForegroundWindow() != g_window)
                return;
            RECT rc{};
            if (!GetClientRect(g_window, &rc))
                return;
            POINT center{ (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
            if (ClientToScreen(g_window, &center))
                SetCursorPos(center.x, center.y);
        }

        void PollFallbackCursorDelta() noexcept
        {
            if (!g_window || GetForegroundWindow() != g_window)
            {
                SetCursorHidden(false);
                return;
            }
            SetCursorHidden(true);

            RECT rc{};
            if (!GetClientRect(g_window, &rc))
                return;
            POINT center{ (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
            if (!ClientToScreen(g_window, &center))
                return;

            if (!g_sawRawMouseThisFrame)
            {
                POINT pt{};
                if (GetCursorPos(&pt))
                {
                    g_mouseDx += static_cast<float>(pt.x - center.x);
                    g_mouseDy += static_cast<float>(pt.y - center.y);
                }
            }
            SetCursorPos(center.x, center.y);
        }

        void ResolveOgreWriteContents() noexcept
        {
            if (g_ogreWriteResolved)
                return;
            g_ogreWriteResolved = true;
            HMODULE ogreMod = GetModuleHandleA("OgreMain.dll");
            if (!ogreMod)
                return;
            FARPROC proc = GetProcAddress(
                ogreMod,
                "?writeContentsToFile@RenderTarget@Ogre@@QAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
            if (proc)
                g_ogreWriteContents = reinterpret_cast<FnOgreWriteContentsToFile>(proc);
        }

        void* ReadOgreRenderWindowPtr(uint32_t ogreContextPtr) noexcept
        {
            void* ogreCtx = nullptr;
            if (!SafeRead(ogreContextPtr, ogreCtx) || !ogreCtx)
                return nullptr;
            __try
            {
                return *reinterpret_cast<void* const*>(
                    static_cast<const uint8_t*>(ogreCtx) + 0x0C);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        void CaptureCleanScreenshot() noexcept
        {
            ResolveOgreWriteContents();
            if (!g_ogreWriteContents || !g_addr.ogreContextPtr)
            {
                std::snprintf(g_toastText, sizeof(g_toastText),
                              "Screenshot unavailable (use Steam F12 or PrintScreen)");
                g_toastExpireMs = GetTickCount64() + 2500;
                return;
            }

            void* renderWindow = ReadOgreRenderWindowPtr(g_addr.ogreContextPtr);
            if (!renderWindow)
                return;

            char exePath[MAX_PATH] = {};
            if (GetModuleFileNameA(nullptr, exePath, MAX_PATH) == 0)
                return;
            char* lastSlash = std::strrchr(exePath, '\\');
            if (lastSlash)
                *lastSlash = '\0';

            char dirPath[MAX_PATH] = {};
            std::snprintf(dirPath, sizeof(dirPath), "%s\\screenshots", exePath);
            CreateDirectoryA(dirPath, nullptr);

            SYSTEMTIME st{};
            GetLocalTime(&st);
            char fileName[64] = {};
            std::snprintf(fileName, sizeof(fileName), "bzr_photo_%04u%02u%02u_%02u%02u%02u_%03u.png",
                          st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
            char fullPath[MAX_PATH] = {};
            std::snprintf(fullPath, sizeof(fullPath), "%s\\%s", dirPath, fileName);

            bool ok = false;
            try
            {
                const std::string pathStr(fullPath);
                g_ogreWriteContents(renderWindow, pathStr);
                ok = true;
            }
            catch (...)
            {
                ok = false;
            }

            if (ok)
            {
                std::snprintf(g_toastText, sizeof(g_toastText), "Saved screenshots\\%s", fileName);
                LogShimA(LogLevel::Info, kComponent, "[PHOTO] Saved screenshot %s", fullPath);
            }
            else
            {
                std::snprintf(g_toastText, sizeof(g_toastText), "Screenshot capture failed");
            }
            g_toastExpireMs = GetTickCount64() + 2500;
        }

        bool EnterPhotoMode() noexcept
        {
            if (g_active.load(std::memory_order_acquire))
                return true;

            if (!Policy::CanEnter(ReadEntryGate()))
                return false;

            void* cam = nullptr;
            __try
            {
                cam = reinterpret_cast<FnGetCamera>(static_cast<uintptr_t>(g_addr.getCameraRecord))();
                if (!cam)
                    return false;
                std::memcpy(g_savedCamera, cam, kCameraRecordBytes);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }

            int pauseState = 0;
            if (!SafeRead(g_addr.pauseStateFlag, pauseState))
                return false;
            if (!Policy::PauseStateAllowsEntry(pauseState))
            {
                LogShimA(LogLevel::Info, kComponent,
                         "[PHOTO] Not entering: game state %d is neither running nor paused", pauseState);
                return false;
            }
            SafeRead(g_addr.viewModeKind, g_savedViewMode);
            SafeRead(g_addr.viewFirstPersonFlag, g_savedFirstPerson);
            SafeRead(g_addr.viewShowCockpitFlag, g_savedShowCockpit);
            SafeRead(g_addr.hudDisplayInterfaceFlag, g_savedShowHud);
            g_savedWasAlreadyPaused = (pauseState == kPauseStatePaused);

            // Extract initial pose & lens from saved CAMERA record.
            const auto* invMat = reinterpret_cast<const float*>(g_savedCamera + kCameraInvMatOffset);
            const auto* pos = reinterpret_cast<const double*>(g_savedCamera + kCameraPosOffset);
            const float tanHalfFovY = *reinterpret_cast<const float*>(g_savedCamera + kCameraTanHalfFovYOffset);
            const float zoom = *reinterpret_cast<const float*>(g_savedCamera + kCameraZoomOffset);
            Policy::InitFromCameraRecord(g_cam, invMat, pos, tanHalfFovY, zoom);

            // Pause simulation using stock PauseToggle so audio, music, and
            // game clock pause cleanly alongside physics/AI.
            if (!g_savedWasAlreadyPaused)
            {
                __try
                {
                    reinterpret_cast<FnVoid>(static_cast<uintptr_t>(g_addr.pauseToggle))();
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }

                // Photo Mode is driven from the paused frame path. If the
                // toggle did not leave the game paused, nothing would service
                // the camera or the exit keys, so do not take the keyboard.
                int pausedNow = 0;
                if (!SafeRead(g_addr.pauseStateFlag, pausedNow) || pausedNow != kPauseStatePaused)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[PHOTO] Not entering: stock pause toggle left game state %d (was %d)",
                             pausedNow, pauseState);
                    return false;
                }
            }

            SafeWrite(g_addr.viewModeKind, kViewModeFreeEye);
            SafeWrite(g_addr.viewFirstPersonFlag, 0);
            SafeWrite(g_addr.viewShowCockpitFlag, 0);
            IntroCockpit::Suspend();
            SafeWrite(g_addr.hudDisplayInterfaceFlag, g_cam.hudVisible ? 1 : 0);

            g_mouseDx = 0.0f;
            g_mouseDy = 0.0f;
            g_sawRawMouseThisFrame = false;
            g_rightMouseDown = false;
            // Any button held right now was pressed where the game could see
            // it, so its release belongs to the game.
            g_hiddenButtons.mask = 0;
            g_hiddenRawButtons.mask = 0;
            g_screenshotFramesLeft = 0;
            g_toastExpireMs = 0;
            g_toastText[0] = '\0';
            QueryPerformanceFrequency(&g_qpcFreq);
            QueryPerformanceCounter(&g_lastFrameQpc);

            g_hudSuppressed.store(!g_cam.hudVisible, std::memory_order_release);
            g_active.store(true, std::memory_order_release);

            SetCursorHidden(true);
            CenterCursorInWindow();

            LogShimA(LogLevel::Info, kComponent,
                     "[PHOTO] Entered offline Photo Mode at (%.1f, %.1f, %.1f) yaw=%.1f deg",
                     g_cam.x, g_cam.y, g_cam.z, g_cam.yaw * (180.0 / Policy::kPi));
            return true;
        }

        void ExitPhotoMode(const char* reason) noexcept
        {
            if (!g_active.load(std::memory_order_acquire))
                return;

            g_active.store(false, std::memory_order_release);
            g_hudSuppressed.store(false, std::memory_order_release);
            g_exitRequested.store(false, std::memory_order_release);
            g_screenshotFramesLeft = 0;
            g_rightMouseDown = false;
            SetCursorHidden(false);

            __try
            {
                void* cam = reinterpret_cast<FnGetCamera>(static_cast<uintptr_t>(g_addr.getCameraRecord))();
                if (cam)
                    std::memcpy(cam, g_savedCamera, kCameraRecordBytes);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }

            SafeWrite(g_addr.viewModeKind, g_savedViewMode);
            SafeWrite(g_addr.viewFirstPersonFlag, g_savedFirstPerson);
            SafeWrite(g_addr.viewShowCockpitFlag, g_savedShowCockpit);
            SafeWrite(g_addr.hudDisplayInterfaceFlag, g_savedShowHud);

            int pauseState = 1;
            if (!g_savedWasAlreadyPaused &&
                SafeRead(g_addr.pauseStateFlag, pauseState) &&
                pauseState == kPauseStatePaused)
            {
                __try
                {
                    reinterpret_cast<FnVoid>(static_cast<uintptr_t>(g_addr.pauseToggle))();
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            LogShimA(LogLevel::Info, kComponent, "[PHOTO] Exited Photo Mode (%s)", reason ? reason : "user");
        }

        void DrawControlsOverlay() noexcept
        {
            if (!g_overlayPrimitivesBound)
                return;

            void* pane = nullptr;
            void* style = nullptr;
            int viewW = 0;
            int viewH = 0;
            if (!SafeRead(g_addr.hudPaneBuffer, pane) || !pane ||
                !SafeRead(g_addr.hudTextStyle, style) || !style ||
                !SafeRead(g_addr.hudViewportWidth, viewW) || viewW <= 0 ||
                !SafeRead(g_addr.hudViewportHeight, viewH) || viewH <= 0)
            {
                return;
            }

            const auto textFn = reinterpret_cast<FnHudFadeText>(static_cast<uintptr_t>(g_addr.hudFadeText));
            const auto measureFn = reinterpret_cast<FnUiTextMeasure>(static_cast<uintptr_t>(g_addr.uiTextMeasure));
            const auto fillFn = reinterpret_cast<FnHudFillRect>(static_cast<uintptr_t>(g_addr.hudFillRect));
            auto* spriteZ = reinterpret_cast<float*>(static_cast<uintptr_t>(g_addr.hudSpriteZ));

            char statusLine[160] = {};
            const float fovDeg = Policy::VerticalFovDegrees(g_cam);
            const float rollDeg = static_cast<float>(g_cam.roll * (180.0 / Policy::kPi));
            std::snprintf(
                statusLine, sizeof(statusLine),
                "PHOTO MODE  |  FOV %.0f deg  |  Speed %.0f m/s  |  Roll %.0f deg  |  HUD: %s  |  Floor: %s",
                fovDeg, g_cam.speed, rollDeg,
                g_cam.hudVisible ? "ON" : "OFF",
                g_cam.floorClamp ? "CLAMP" : "FREE");

            const char* helpLine =
                "WASD Fly  |  Q/E Down/Up  |  Mouse Look  |  Shift/Ctrl Fast/Slow  |  Wheel Speed  |  RMB+Wheel or -/= FOV  |  Z/X Roll  |  R Reset  |  H HUD  |  F Floor  |  Tab Bar  |  P Shot  |  Esc Exit";
            // The same help split in two, for windows too narrow for one row.
            const char* helpLineTop =
                "WASD Fly  |  Q/E Down/Up  |  Mouse Look  |  Shift/Ctrl Fast/Slow  |  Wheel Speed  |  RMB+Wheel or -/= FOV";
            const char* helpLineBottom =
                "Z/X Roll  |  R Reset  |  H HUD  |  F Floor  |  Tab Bar  |  P Shot  |  Esc Exit";

            const bool showToast = (g_toastText[0] != '\0') && (GetTickCount64() < g_toastExpireMs);

            __try
            {
                auto drawBar = [&](int yBottom, const char* line, uint32_t textArgb) -> int {
                    float tw = 0.0f;
                    float th = 0.0f;
                    measureFn(style, line, &tw, &th);
                    const int padX = 12;
                    const int padY = 5;
                    const int boxW = static_cast<int>(tw) + padX * 2;
                    const int boxH = (th > 1.0f ? static_cast<int>(th) : 14) + padY * 2;
                    const int x1 = (viewW - boxW) / 2;
                    const int y2 = yBottom;
                    const int y1 = y2 - boxH;
                    const int x2 = x1 + boxW;

                    const float savedZ = *spriteZ;
                    *spriteZ = savedZ + 0.01f;
                    fillFn(pane, x1, y1, x2, y2, 0xB80A0E14u, 0);
                    *spriteZ = savedZ;

                    auto* styleColor = static_cast<uint32_t*>(style);
                    const uint32_t savedColor = *styleColor;
                    float edgeX = 0.0f;
                    float edgeY = 0.0f;
                    textFn(pane, viewW / 2, y1 + padY, &edgeX, &edgeY, line, style,
                           textArgb, -1, 0, 1, 0);
                    *styleColor = savedColor;
                    return y1;
                };

                int y = viewH - 14;
                float helpW = 0.0f;
                float helpH = 0.0f;
                measureFn(style, helpLine, &helpW, &helpH);
                if (static_cast<int>(helpW) + 24 + 16 > viewW)
                {
                    y = drawBar(y, helpLineBottom, 0xFFD8E4F0u) - 4;
                    y = drawBar(y, helpLineTop, 0xFFD8E4F0u) - 4;
                }
                else
                {
                    y = drawBar(y, helpLine, 0xFFD8E4F0u) - 4;
                }
                y = drawBar(y, statusLine, 0xFF7CE8FFu) - 6;
                if (showToast)
                    drawBar(y, g_toastText, 0xFF98FF98u);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // --- Redirected engine call sites ------------------------------------

        void __cdecl UserInputUpdateHook()
        {
            if (g_active.load(std::memory_order_acquire))
                return;
            reinterpret_cast<FnVoid>(static_cast<uintptr_t>(g_addr.userInputUpdate))();
        }

        void __cdecl PauseKeyCheckHook()
        {
            if (g_active.load(std::memory_order_acquire))
                return;
            reinterpret_cast<FnVoid>(static_cast<uintptr_t>(g_addr.pauseKeyCheck))();
        }

        // Render-queue group and render-object layer the stock HUD pass uses
        // for world-space 2D sprites/FX (RenderHudPass 0x00617600: push 0x32).
        constexpr uint32_t kWorldSpriteLayer = 0x32;

        void __cdecl RenderHudPassHook(void* cam, void* userObject, int isThirdPerson)
        {
            if (g_active.load(std::memory_order_acquire) && !g_cam.hudVisible)
            {
                // Keep 3D cockpit visibility synced (hidden because ViewShowCockpitFlag == 0),
                // but skip all 2D HUD, reticles, target brackets, objectives, FPS, and chat.
                if (userObject)
                    reinterpret_cast<FnUpdateCockpit>(static_cast<uintptr_t>(g_addr.updateCockpitNode))(userObject);
                // The stock pass also draws the world-space sprite layer (lens
                // flares, weapon bolts, other 2D effects placed in the world) on
                // render queue 0x32. Draw that layer alone so a clean shot keeps
                // the effects, then restore the caller's queue as the stock pass does.
                const auto queueGet = reinterpret_cast<FnRenderQueueGet>(static_cast<uintptr_t>(g_addr.renderQueueGet));
                const auto queueSet = reinterpret_cast<FnRenderQueueSet>(static_cast<uintptr_t>(g_addr.renderQueueSet));
                const uint32_t savedQueue = queueGet() & 0xFFu;
                queueSet(kWorldSpriteLayer);
                reinterpret_cast<FnRenderObjectLayer>(static_cast<uintptr_t>(g_addr.renderObjectLayer))(
                    static_cast<int>(kWorldSpriteLayer));
                queueSet(savedQueue);
                return;
            }
            reinterpret_cast<FnRenderHudPass>(static_cast<uintptr_t>(g_addr.renderHudPass))(
                cam, userObject, isThirdPerson);
        }

        // After an exit on the paused path: if the player was already paused
        // before Photo Mode, the game is still paused and this frame is the
        // stock paused frame. If Photo Mode's own pause was released, the next
        // frame is a normal simulation frame and nothing is drawn here.
        void RenderStockPausedFrameIfStillPaused(void* cam)
        {
            int pauseState = 0;
            if (SafeRead(g_addr.pauseStateFlag, pauseState) && pauseState == kPauseStatePaused)
                reinterpret_cast<FnCameraArg>(static_cast<uintptr_t>(g_addr.pausedOverlayRender))(cam);
        }

        void __cdecl PausedOverlayRenderHook(void* cam)
        {
            if (!g_active.load(std::memory_order_acquire))
            {
                reinterpret_cast<FnCameraArg>(static_cast<uintptr_t>(g_addr.pausedOverlayRender))(cam);
                return;
            }

            if (g_exitRequested.exchange(false, std::memory_order_acq_rel) ||
                g_toggleRequested.exchange(false, std::memory_order_acq_rel))
            {
                ExitPhotoMode("hotkey");
                RenderStockPausedFrameIfStillPaused(cam);
                return;
            }

            if (!Policy::CanStayActive(ReadIsNetGame(), ReadSimRunning()))
            {
                ExitPhotoMode("session ended");
                RenderStockPausedFrameIfStillPaused(cam);
                return;
            }

            // Compute wall-clock dt for smooth camera motion while sim is frozen.
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            float dt = 0.016f;
            if (g_qpcFreq.QuadPart > 0 && now.QuadPart > g_lastFrameQpc.QuadPart)
            {
                dt = static_cast<float>(
                    static_cast<double>(now.QuadPart - g_lastFrameQpc.QuadPart) /
                    static_cast<double>(g_qpcFreq.QuadPart));
            }
            g_lastFrameQpc = now;

            PollFallbackCursorDelta();

            Policy::MoveInput input;
            const bool focused = (g_window != nullptr && GetForegroundWindow() == g_window);
            if (focused)
            {
                auto keyDown = [](int vk) noexcept { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
                if (keyDown('W') || keyDown(VK_UP)) input.forward += 1.0f;
                if (keyDown('S') || keyDown(VK_DOWN)) input.forward -= 1.0f;
                if (keyDown('D') || keyDown(VK_RIGHT)) input.strafe += 1.0f;
                if (keyDown('A') || keyDown(VK_LEFT)) input.strafe -= 1.0f;
                if (keyDown('E') || keyDown(VK_SPACE)) input.vertical += 1.0f;
                if (keyDown('Q') || keyDown('C')) input.vertical -= 1.0f;
                if (keyDown('X')) input.rollDir += 1.0f;
                if (keyDown('Z')) input.rollDir -= 1.0f;
                input.fast = keyDown(VK_SHIFT);
                input.slow = keyDown(VK_CONTROL) || keyDown(VK_MENU);
                input.mouseDx = g_mouseDx;
                input.mouseDy = g_mouseDy;
            }
            g_mouseDx = 0.0f;
            g_mouseDy = 0.0f;
            g_sawRawMouseThisFrame = false;

            double floorY = 0.0;
            bool hasFloor = false;
            if (g_cam.floorClamp && g_addr.terrainFindFloor)
            {
                __try
                {
                    floorY = static_cast<double>(
                        reinterpret_cast<FnTerrainFindFloor>(
                            static_cast<uintptr_t>(g_addr.terrainFindFloor))(g_cam.x, g_cam.z));
                    hasFloor = true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    hasFloor = false;
                }
            }

            Policy::StepCamera(g_cam, input, dt, hasFloor, floorY);

            // Apply updated lens and pose to BZR's CAMERA record.
            const Policy::Mat3D mat = Policy::BuildMat3D(g_cam);
            __try
            {
                reinterpret_cast<FnSetCameraZoom>(
                    static_cast<uintptr_t>(g_addr.setCameraZoom))(cam, g_cam.zoom);
                reinterpret_cast<FnSetCameraMatrix>(
                    static_cast<uintptr_t>(g_addr.setCameraMatrix))(cam, &mat);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }

            // Re-enforce view flags each frame.
            SafeWrite(g_addr.viewModeKind, kViewModeFreeEye);
            SafeWrite(g_addr.viewFirstPersonFlag, 0);
            SafeWrite(g_addr.viewShowCockpitFlag, 0);
            SafeWrite(g_addr.hudDisplayInterfaceFlag, g_cam.hudVisible ? 1 : 0);
            g_hudSuppressed.store(!g_cam.hudVisible, std::memory_order_release);

            // Render 3D scene (without "<<< PAUSED >>>").
            reinterpret_cast<FnCameraArg>(static_cast<uintptr_t>(g_addr.renderWorld))(cam);

            const bool shotPending = g_screenshotFramesLeft > 0;
            const bool takeShot = shotPending && --g_screenshotFramesLeft == 0;
            if (g_cam.controlsVisible && !shotPending)
                DrawControlsOverlay();

            reinterpret_cast<FnVoid>(static_cast<uintptr_t>(g_addr.frameRenderOgre))();

            if (takeShot)
                CaptureCleanScreenshot();
        }

        // --- Input interception (WndProc + PeekMessageA) ---------------------

        bool HandleKeyMessage(UINT msg, WPARAM wParam, LPARAM lParam) noexcept
        {
            if (msg != WM_KEYDOWN && msg != WM_KEYUP && msg != WM_SYSKEYDOWN && msg != WM_SYSKEYUP)
                return false;

            const bool active = g_active.load(std::memory_order_acquire);

            Policy::KeyMessage key;
            key.msg = msg;
            key.scanCode = static_cast<unsigned>((lParam >> 16) & 0xFF);
            key.extended = (lParam & (1 << 24)) != 0;
            key.autorepeat = (lParam & (1 << 30)) != 0;
            key.ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            key.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            key.alt = (GetKeyState(VK_MENU) & 0x8000) != 0;

            // The game-state reads behind the entry gate only matter for a
            // fresh Shift+F8 press, not for every key the player types.
            const bool isDown = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
            const bool freshChord = Policy::IsToggleChordKey(key) && isDown && !key.autorepeat &&
                                    key.shift && !key.ctrl && !key.alt;
            const bool canEnter = !active && freshChord && Policy::CanEnter(ReadEntryGate());
            const Policy::ToggleAction toggleAct =
                Policy::DecideToggle(key, active, canEnter, g_toggleLatch);
            if (toggleAct == Policy::ToggleAction::SwallowToggle)
            {
                if (active)
                    g_exitRequested.store(true, std::memory_order_release);
                else
                    g_toggleRequested.store(true, std::memory_order_release);
                return true;
            }
            if (toggleAct == Policy::ToggleAction::Swallow)
                return true;

            // Outside Photo Mode only keys that were pressed inside it are
            // still held back (their repeats and key-up), e.g. the Esc that
            // exited. Everything else is the game's.
            if (!active)
                return Policy::RouteKey(key, false, g_hiddenKeys) == Policy::InputRoute::Swallow;

            // While Photo Mode is active, let Steam F12 and PrintScreen pass through.
            if (wParam == VK_F12 || wParam == VK_SNAPSHOT)
                return false;

            // Let Alt+Tab / Alt+F4 pass through to Windows.
            if (key.alt && (wParam == VK_TAB || wParam == VK_F4))
                return false;

            // Swallow gameplay keys while in Photo Mode, but deliver the
            // key-up of any key the game saw go down before Photo Mode started
            // (the Shift of Shift+F8, held thrust or fire): the engine clears a
            // held key only when its release arrives.
            if (Policy::RouteKey(key, true, g_hiddenKeys) == Policy::InputRoute::Pass)
                return false;

            const bool freshDown = isDown && !key.autorepeat;
            if (freshDown)
            {
                switch (wParam)
                {
                case VK_ESCAPE:
                    g_exitRequested.store(true, std::memory_order_release);
                    break;
                case 'H':
                    g_cam.hudVisible = !g_cam.hudVisible;
                    g_hudSuppressed.store(!g_cam.hudVisible, std::memory_order_release);
                    break;
                case VK_TAB:
                case VK_F1:
                    g_cam.controlsVisible = !g_cam.controlsVisible;
                    break;
                case 'F':
                    g_cam.floorClamp = !g_cam.floorClamp;
                    break;
                case 'R':
                    Policy::ResetLens(g_cam);
                    break;
                case 'P':
                case VK_RETURN:
                    if (g_screenshotFramesLeft == 0)
                        g_screenshotFramesLeft = kScreenshotOverlayFreeFrames;
                    break;
                case VK_OEM_PLUS:
                case VK_ADD:
                    Policy::AdjustZoom(g_cam, 1.0f);
                    break;
                case VK_OEM_MINUS:
                case VK_SUBTRACT:
                    Policy::AdjustZoom(g_cam, -1.0f);
                    break;
                case VK_OEM_6: // ]
                    Policy::AdjustSpeed(g_cam, 1.0f);
                    break;
                case VK_OEM_4: // [
                    Policy::AdjustSpeed(g_cam, -1.0f);
                    break;
                default:
                    break;
                }
            }
            return true;
        }

        // One WM_xBUTTONDOWN/UP message. True when it must be dropped.
        bool HandleButtonMessage(unsigned button, bool down, bool active) noexcept
        {
            if (button == Policy::kButtonRight)
                g_rightMouseDown = active && down;
            return Policy::RouteButtons(down ? button : 0u, down ? 0u : button, active, true,
                                        g_hiddenButtons) == Policy::InputRoute::Swallow;
        }

        bool HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) noexcept
        {
            if (HandleKeyMessage(msg, wParam, lParam))
                return true;

            // Mouse buttons follow the same rule as keys, active or not: a
            // release the game is owed is delivered, and a press Photo Mode
            // took stays hidden until it is released.
            const bool active = g_active.load(std::memory_order_acquire);
            switch (msg)
            {
            case WM_LBUTTONDOWN: return HandleButtonMessage(Policy::kButtonLeft, true, active);
            case WM_LBUTTONUP:   return HandleButtonMessage(Policy::kButtonLeft, false, active);
            case WM_RBUTTONDOWN: return HandleButtonMessage(Policy::kButtonRight, true, active);
            case WM_RBUTTONUP:   return HandleButtonMessage(Policy::kButtonRight, false, active);
            case WM_MBUTTONDOWN: return HandleButtonMessage(Policy::kButtonMiddle, true, active);
            case WM_MBUTTONUP:   return HandleButtonMessage(Policy::kButtonMiddle, false, active);
            default:
                break;
            }

            if (!active)
                return false;

            switch (msg)
            {
            case WM_CHAR:
            case WM_SYSCHAR:
                return true;
            case WM_MOUSEWHEEL:
            {
                const float notches = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) /
                                      static_cast<float>(WHEEL_DELTA);
                if (g_rightMouseDown)
                    Policy::AdjustZoom(g_cam, notches);
                else
                    Policy::AdjustSpeed(g_cam, notches);
                return true;
            }
            case WM_INPUT:
            {
                RAWINPUT ri{};
                UINT size = sizeof(ri);
                if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT,
                                    &ri, &size, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1) ||
                    ri.header.dwType != RIM_TYPEMOUSE)
                {
                    return true;
                }

                // The stock raw path (ProcessMouseRawInput) reads button edges
                // from the same packet as motion. A packet that carries a
                // release the game is owed is delivered whole; its few counts
                // of motion are left to the game rather than counted twice.
                unsigned downMask = 0;
                unsigned upMask = 0;
                Policy::SplitRawButtonFlags(ri.data.mouse.usButtonFlags, downMask, upMask);
                if ((downMask | upMask) != 0 &&
                    Policy::RouteButtons(downMask, upMask, true, false, g_hiddenRawButtons) ==
                        Policy::InputRoute::Pass)
                {
                    return false;
                }

                if ((ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
                {
                    g_mouseDx += static_cast<float>(ri.data.mouse.lLastX);
                    g_mouseDy += static_cast<float>(ri.data.mouse.lLastY);
                    g_sawRawMouseThisFrame = true;
                }
                return true;
            }
            case WM_KILLFOCUS:
                g_rightMouseDown = false;
                SetCursorHidden(false);
                return false;
            default:
                return false;
            }
        }

        LRESULT CALLBACK PhotoModeWndProc(HWND h, UINT msg, WPARAM w, LPARAM l)
        {
            if (HandleMessage(msg, w, l))
            {
                // WM_INPUT must still reach DefWindowProc so the system can
                // release the raw input data.
                return msg == WM_INPUT ? DefWindowProcA(h, msg, w, l) : 0;
            }
            return g_prevWndProc ? CallWindowProcA(g_prevWndProc, h, msg, w, l)
                                 : DefWindowProcA(h, msg, w, l);
        }

        BOOL WINAPI PhotoModePeekMessageA(LPMSG msg, HWND hwnd, UINT minFilter, UINT maxFilter, UINT remove)
        {
            while (true)
            {
                const BOOL got = g_realPeekMessageA(msg, hwnd, minFilter, maxFilter, remove);
                if (!got || !msg)
                    return got;
                if ((remove & PM_REMOVE) == 0)
                    return got;
                if (g_window && msg->hwnd != g_window)
                    return got;
                if (!HandleMessage(msg->message, msg->wParam, msg->lParam))
                    return got;
                // Swallowed; loop to fetch next queued message.
                if (msg->message == WM_INPUT)
                    DefWindowProcA(msg->hwnd, msg->message, msg->wParam, msg->lParam);
            }
        }

        struct FindWindowCtx
        {
            HWND found = nullptr;
        };

        // Same rule as the other OpenShim key filters (hud_visibility.cpp,
        // quicksave.cpp): the game window is the main thread's window titled
        // "Battlezone 98 Redux". Tick() runs on that thread.
        BOOL CALLBACK FindGameWindowProc(HWND hwnd, LPARAM lParam)
        {
            char title[256] = {};
            GetWindowTextA(hwnd, title, sizeof(title));
            if (!std::strstr(title, "Battlezone 98 Redux"))
                return TRUE;
            reinterpret_cast<FindWindowCtx*>(lParam)->found = hwnd;
            return FALSE;
        }

        void EnsureInputFilters() noexcept
        {
            if (!g_peekAttempted)
            {
                g_peekAttempted = true;
                const IatPatch::Result result = IatPatch::PatchImportFromAnyDll(
                    GetModuleHandleW(nullptr), "PeekMessageA",
                    reinterpret_cast<void*>(&PhotoModePeekMessageA),
                    reinterpret_cast<void**>(&g_realPeekMessageA));
                if (result != IatPatch::Result::Patched)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[PHOTO] PeekMessageA import not patched; relying on WndProc subclass");
                }
            }
            if (g_subclassAttempted)
                return;

            FindWindowCtx ctx;
            EnumThreadWindows(GetCurrentThreadId(), &FindGameWindowProc, reinterpret_cast<LPARAM>(&ctx));
            if (!ctx.found)
                return; // try again next tick

            g_subclassAttempted = true;
            SetLastError(ERROR_SUCCESS);
            const auto prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrA(
                ctx.found, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&PhotoModeWndProc)));
            if (!prev && GetLastError() != ERROR_SUCCESS)
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[PHOTO] Could not subclass game window (error=%lu)", GetLastError());
                return;
            }
            g_prevWndProc = prev;
            g_window = ctx.found;
            LogShimA(LogLevel::Info, kComponent,
                     "[PHOTO] Input filter active (%s in single player; hwnd=%p)",
                     Policy::kToggleChordText, ctx.found);
        }

        bool TryInstall() noexcept
        {
            const HookEngine::EngineRow coreRows[] = {
                { "PhotoModeUserInputCall", &g_addr.userInputCall },
                { "PhotoModeUserInputUpdate", &g_addr.userInputUpdate },
                { "PhotoModePausedKeyCheckCall", &g_addr.pausedKeyCheckCall },
                { "PhotoModePauseKeyCheck", &g_addr.pauseKeyCheck },
                { "PhotoModePausedOverlayCall", &g_addr.pausedOverlayCall },
                { "PhotoModePausedOverlayRender", &g_addr.pausedOverlayRender },
                { "PhotoModeRenderSceneHudCall", &g_addr.renderSceneHudCall },
                { "PhotoModeRenderHudPass", &g_addr.renderHudPass },
                { "PhotoModeUpdateCockpitNode", &g_addr.updateCockpitNode },
                { "PhotoModeRenderQueueGet", &g_addr.renderQueueGet },
                { "PhotoModeRenderQueueSet", &g_addr.renderQueueSet },
                { "PhotoModeRenderObjectLayer", &g_addr.renderObjectLayer },
                { "PhotoModeRenderWorld", &g_addr.renderWorld },
                { "PhotoModeFrameRenderOgre", &g_addr.frameRenderOgre },
                { "PhotoModePauseToggle", &g_addr.pauseToggle },
                { "PhotoModeSetCameraMatrix", &g_addr.setCameraMatrix },
                { "PhotoModeSetCameraZoom", &g_addr.setCameraZoom },
                { "PhotoModeTerrainFindFloor", &g_addr.terrainFindFloor },
                { "GetCameraRecord", &g_addr.getCameraRecord },
                { "PhotoModePauseStateFlag", &g_addr.pauseStateFlag },
                { "PhotoModeViewModeKind", &g_addr.viewModeKind },
                { "PhotoModeViewFirstPersonFlag", &g_addr.viewFirstPersonFlag },
                { "PhotoModeViewShowCockpitFlag", &g_addr.viewShowCockpitFlag },
                { "HudDisplayInterfaceFlag", &g_addr.hudDisplayInterfaceFlag },
                { "IsNetGameFlag", &g_addr.isNetGameFlag },
                { "SimLoopRunning", &g_addr.simLoopRunning },
                { "InputEditModeFlag", &g_addr.inputEditModeFlag },
                { "PhotoModeOgreContextPtr", &g_addr.ogreContextPtr },
            };
            if (!HookEngine::BindEngineRows("Photo Mode", coreRows))
            {
                Hooks::MarkOptionHookFailed(kIniKey, kUnavailableReason);
                return false;
            }

            const HookEngine::EngineRow overlayRows[] = {
                { "HudFadeText", &g_addr.hudFadeText },
                { "UiTextMeasure", &g_addr.uiTextMeasure },
                { "HudFillRect", &g_addr.hudFillRect },
                { "HudViewportWidth", &g_addr.hudViewportWidth },
                { "HudViewportHeight", &g_addr.hudViewportHeight },
                { "HudSpriteZ", &g_addr.hudSpriteZ },
                { "HudTextStyle", &g_addr.hudTextStyle },
                { "HudPaneBuffer", &g_addr.hudPaneBuffer },
            };
            g_overlayPrimitivesBound = HookEngine::BindEngineRows("Photo Mode overlay", overlayRows);

            struct CallRedirect
            {
                uint32_t site;
                uint32_t stockTarget;
                uintptr_t hook;
            };
            const CallRedirect redirects[] = {
                { g_addr.userInputCall, g_addr.userInputUpdate, reinterpret_cast<uintptr_t>(&UserInputUpdateHook) },
                { g_addr.pausedKeyCheckCall, g_addr.pauseKeyCheck, reinterpret_cast<uintptr_t>(&PauseKeyCheckHook) },
                { g_addr.pausedOverlayCall, g_addr.pausedOverlayRender,
                  reinterpret_cast<uintptr_t>(&PausedOverlayRenderHook) },
                { g_addr.renderSceneHudCall, g_addr.renderHudPass, reinterpret_cast<uintptr_t>(&RenderHudPassHook) },
            };
            const size_t redirectCount = sizeof(redirects) / sizeof(redirects[0]);
            for (size_t i = 0; i < redirectCount; ++i)
            {
                if (Hooks::RedirectCallTarget(redirects[i].site, redirects[i].stockTarget, redirects[i].hook))
                    continue;

                // All four or none: put the call sites already redirected back
                // on their stock targets.
                for (size_t done = i; done-- > 0;)
                    Hooks::RedirectCallTarget(redirects[done].site, redirects[done].hook, redirects[done].stockTarget);
                LogShimA(LogLevel::Warn, kComponent,
                         "[PHOTO] stands down: rel32 call site %u of %u failed verification",
                         static_cast<unsigned>(i + 1), static_cast<unsigned>(redirectCount));
                Hooks::MarkOptionHookFailed(kIniKey, kUnavailableReason);
                return false;
            }

            LogShimA(LogLevel::Info, kComponent,
                     "[PHOTO] installed (offline/single-player only, toggle %s, overlay=%d)",
                     Policy::kToggleChordText, g_overlayPrimitivesBound ? 1 : 0);
            return true;
        }
    }

    void Tick() noexcept
    {
        if (!IsFeatureEnabled())
        {
            if (g_active.load(std::memory_order_acquire))
                ExitPhotoMode("disabled");
            return;
        }

        if (g_installState == 0)
            g_installState = TryInstall() ? 1 : -1;
        if (g_installState < 0)
            return;

        EnsureInputFilters();

        if (g_active.load(std::memory_order_acquire))
        {
            // Normally the paused render hook services Photo Mode, exits
            // included. This is the fail-safe for when that path is not
            // running: Tick() is called for every rendered world, paused or
            // not, so the keyboard is never left captured.
            int pauseState = 0;
            const bool pauseReadable = SafeRead(g_addr.pauseStateFlag, pauseState);
            if (g_exitRequested.exchange(false, std::memory_order_acq_rel))
                ExitPhotoMode("hotkey");
            else if (!Policy::CanStayActive(ReadIsNetGame(), ReadSimRunning()))
                ExitPhotoMode("session ended");
            else if (!Policy::PauseStateKeepsActive(pauseReadable, pauseState))
                ExitPhotoMode("game no longer paused");
            g_toggleRequested.store(false, std::memory_order_release);
            return;
        }

        if (g_toggleRequested.exchange(false, std::memory_order_acq_rel))
            EnterPhotoMode();
    }

    void ReloadConfig() noexcept
    {
        g_featureEnabled.store(ReadFeatureEnabledFromConfig() ? 1 : 0, std::memory_order_release);
    }

    void ResetMission() noexcept
    {
        g_toggleRequested.store(false, std::memory_order_relaxed);
        g_exitRequested.store(false, std::memory_order_relaxed);
        if (g_active.load(std::memory_order_acquire))
            ExitPhotoMode("mission reset");
    }

    bool IsActive() noexcept
    {
        return g_active.load(std::memory_order_acquire);
    }

    bool IsHudSuppressed() noexcept
    {
        return g_hudSuppressed.load(std::memory_order_acquire);
    }
}
