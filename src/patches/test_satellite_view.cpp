// test_satellite_view.cpp
// BZR Open Shim - test-only: enter satellite view without input.
//
// Redux reads the keyboard through OIS/DirectInput, so a harness can only
// reach satellite view (Shift+F10) by foregrounding the game and sending scan
// codes. With OPENSHIM_TEST_SATELLITE_VIEW=1 this calls the same
// SetViewMode(player, 7) the game-key handler 0x0061DC10 calls for OVER_VIEW
// (GK 7 -> the satellite setter 0x0061BD20), so a background run can check
// satellite features. Unset (the default) it reads one env var once and
// does nothing else.
//
// The stock setter only switches when its gate 0x0049F500 passes; offline
// that is the player-profile flag the `bzview` cheat sets ([profile]+0x30
// bit 0x100, row PlayerProfilePtr; a mission's profile reload clears it).
// Not a Recycler: the gate reads no object, team or building. So before each
// call this sets that bit, as typing the cheat would. Tries once a second, from OPENSHIM_TEST_SATELLITE_VIEW_DELAY_MS (default 5000)
// after a player first exists, at most 10 times per player object, and stops
// for that player once satellite is active (leaving it again is not undone).
// Once satellite is active it writes the satellite zoom (OverView +0x40;
// larger is CLOSER, stock range 2.0-8.0, default 4.0) every frame for
// OPENSHIM_TEST_SATELLITE_ZOOM_MS (default 120000; 0 = off), as
// OPENSHIM_TEST_SATELLITE_ZOOM (default 2.0, the widest), so wide rings fit
// on screen, as holding '-' would. Setting the stock zoom-key bytes from here
// (0x009198F0..F2, polled by the zoom step 0x00587B90) had no effect in a
// live run, so the float is written directly.
// Single player only. Driver: TickTestSatelliteView, from
// RunDeferredSceneMutations (frame start, outside render traversal; where the
// RTS follow camera also drives OverView), not from inside the sim.
#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr const char* kComponent = "testsatview";
            constexpr int kOverViewMode = 7; // GK 7, OVER_VIEW
            constexpr int kMaxAttempts = 10;
            constexpr ULONGLONG kRetryMs = 1000;

            using FnGetPlayer = void*(__cdecl*)();
            // The first argument is the object the game-key handler passes:
            // ViewPlayerGetter 0x0062C840 (returns [0x00920C78]). The satellite
            // setter reads its +0 (`mov ecx,[ebp+8]; mov edx,[ecx]`, resolved
            // by 0x00479F30 through [+0x8C]) and keeps the pointer for the
            // per-frame camera, so only that long-lived object will do.
            using FnSetViewMode = void(__cdecl*)(void* viewPlayer, int mode);
            using FnViewPlayer = void*(__cdecl*)();
            constexpr size_t kProfileFlagsOffset = 0x30;
            constexpr uint32_t kProfileSatelliteCheat = 0x100; // bzview

            int g_State = -1; // -1 unread, 0 off, 1 on, 2 on but rows unbound
            ULONGLONG g_DelayMs = 5000;
            FnGetPlayer g_GetPlayer = nullptr;
            FnSetViewMode g_SetViewMode = nullptr;
            FnViewPlayer g_ViewPlayer = nullptr;
            uintptr_t g_ProfilePtr = 0; // address of the profile pointer
            void* g_Player = nullptr;
            uintptr_t g_OverView = 0;     // the global OverView (0: zoom not logged)
            ULONGLONG g_ZoomHoldMs = 120000;
            ULONGLONG g_ZoomUntil = 0;    // > 0: holding the zoom
            float g_ZoomBefore = 0.0f;
            float g_Zoom = 2.0f;          // the stock widest view
            constexpr size_t kOverViewZoomOffset = 0x40;
            // OPENSHIM_TEST_SATELLITE_LEAVE_MS (default 0 = stay): this long
            // after satellite turns on, SetViewMode(1) (cockpit, view table
            // 0x008EAD18 entry 1) leaves it, once.
            constexpr int kCockpitMode = 1;
            ULONGLONG g_LeaveMs = 0;
            ULONGLONG g_LeaveAt = 0;
            ULONGLONG g_PlayerSeenAt = 0;
            ULONGLONG g_LastAttempt = 0;
            int g_Attempts = 0;
            bool g_Done = false;

            void ReadOverViewSeh(uint32_t byHandle);

            void ReadConfig()
            {
                char value[32] = {};
                const DWORD n = GetEnvironmentVariableA("OPENSHIM_TEST_SATELLITE_VIEW", value, sizeof(value));
                if (n == 0 || n >= sizeof(value) || value[0] != '1')
                {
                    g_State = 0;
                    return;
                }
                char delay[32] = {};
                const DWORD d =
                    GetEnvironmentVariableA("OPENSHIM_TEST_SATELLITE_VIEW_DELAY_MS", delay, sizeof(delay));
                if (d > 0 && d < sizeof(delay))
                    g_DelayMs = static_cast<ULONGLONG>(std::strtoul(delay, nullptr, 10));
                const DWORD l =
                    GetEnvironmentVariableA("OPENSHIM_TEST_SATELLITE_LEAVE_MS", delay, sizeof(delay));
                if (l > 0 && l < sizeof(delay))
                    g_LeaveMs = static_cast<ULONGLONG>(std::strtoul(delay, nullptr, 10));
                uint32_t getPlayer = 0, setViewMode = 0, profile = 0, viewPlayer = 0;
                const HookEngine::EngineRow rows[] = {
                    {"HudFadeGetPlayer", &getPlayer},
                    {"SetViewMode", &setViewMode},
                    {"PlayerProfilePtr", &profile},
                    {"ViewPlayerGetter", &viewPlayer},
                };
                if (!HookEngine::BindEngineRows("Test satellite view", rows))
                {
                    g_State = 2;
                    LogShimA(LogLevel::Warn, kComponent, "[TESTSATVIEW] stands down: engine rows unresolved");
                    return;
                }
                g_GetPlayer = reinterpret_cast<FnGetPlayer>(static_cast<uintptr_t>(getPlayer));
                g_SetViewMode = reinterpret_cast<FnSetViewMode>(static_cast<uintptr_t>(setViewMode));
                g_ProfilePtr = profile;
                g_ViewPlayer = reinterpret_cast<FnViewPlayer>(static_cast<uintptr_t>(viewPlayer));
                char zoom[32] = {};
                DWORD z = GetEnvironmentVariableA("OPENSHIM_TEST_SATELLITE_ZOOM", zoom, sizeof(zoom));
                if (z > 0 && z < sizeof(zoom))
                {
                    const float zoomValue = static_cast<float>(std::strtod(zoom, nullptr));
                    if (zoomValue > 0.0f)
                        g_Zoom = zoomValue;
                }
                z = GetEnvironmentVariableA("OPENSHIM_TEST_SATELLITE_ZOOM_MS", zoom, sizeof(zoom));
                if (z > 0 && z < sizeof(zoom))
                    g_ZoomHoldMs = std::strtoull(zoom, nullptr, 10);
                // Zoom, optional: the OverView is the `mov ecx, imm32` at +0x10
                // of OverViewSetObjectByHandle (as rts_commands.cpp).
                uint32_t byHandle = 0;
                const HookEngine::EngineRow zoomRows[] = {
                    {"OverViewSetObjectByHandle", &byHandle},
                };
                if (g_ZoomHoldMs > 0 && HookEngine::BindEngineRows("Test satellite zoom", zoomRows))
                    ReadOverViewSeh(byHandle);
                g_State = 1;
                LogShimA(LogLevel::Info, kComponent, "[TESTSATVIEW] armed delayMs=%llu", g_DelayMs);
            }

            void ReadOverViewSeh(uint32_t byHandle)
            {
                __try
                {
                    const uint8_t* site = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(byHandle));
                    if (site[0x10] == 0xB9)
                        g_OverView = *reinterpret_cast<const uint32_t*>(site + 0x11);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    g_OverView = 0;
                }
            }

            float ReadZoomSeh()
            {
                if (!g_OverView)
                    return std::nanf("");
                __try
                {
                    return *reinterpret_cast<const float*>(g_OverView + kOverViewZoomOffset);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return std::nanf("");
                }
            }

            bool WriteZoomSeh()
            {
                if (!g_OverView)
                    return false;
                __try
                {
                    *reinterpret_cast<float*>(g_OverView + kOverViewZoomOffset) = g_Zoom;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void* SafeGetPlayer()
            {
                __try
                {
                    return g_GetPlayer();
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return nullptr;
                }
            }

            // Sets the bzview bit; false when the profile is unreadable.
            bool SetSatelliteCheatSeh()
            {
                __try
                {
                    uint8_t* const profile = *reinterpret_cast<uint8_t* const*>(g_ProfilePtr);
                    if (!profile)
                        return false;
                    *reinterpret_cast<uint32_t*>(profile + kProfileFlagsOffset) |= kProfileSatelliteCheat;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            DWORD g_FaultCode = 0;
            uintptr_t g_FaultAddress = 0;
            uintptr_t g_FaultData = 0; // access violation: the address touched

            int RecordFault(EXCEPTION_POINTERS* info)
            {
                g_FaultCode = info->ExceptionRecord->ExceptionCode;
                g_FaultAddress = reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress);
                g_FaultData = info->ExceptionRecord->NumberParameters >= 2
                                  ? static_cast<uintptr_t>(info->ExceptionRecord->ExceptionInformation[1])
                                  : 0;
                return EXCEPTION_EXECUTE_HANDLER;
            }

            bool SafeSetViewMode(int mode)
            {
                __try
                {
                    void* const viewPlayer = g_ViewPlayer();
                    // Fail closed without a view player or its entity.
                    if (!viewPlayer || !*reinterpret_cast<void* const*>(viewPlayer))
                    {
                        g_FaultCode = 0;
                        g_FaultAddress = 0;
                        g_FaultData = 0;
                        return false;
                    }
                    g_SetViewMode(viewPlayer, mode);
                    return true;
                }
                __except (RecordFault(GetExceptionInformation()))
                {
                    return false;
                }
            }
        }

        void TickTestSatelliteView()
        {
            if (g_State < 0)
                ReadConfig();
            if (g_State != 1 || !IsSinglePlayerSession())
                return;
            void* const player = SafeGetPlayer();
            if (!player)
                return;
            const ULONGLONG now = GetTickCount64();
            if (player != g_Player)
            {
                g_Player = player;
                g_PlayerSeenAt = now;
                g_LastAttempt = 0;
                g_Attempts = 0;
                g_Done = false;
                g_ZoomUntil = 0;
                g_LeaveAt = 0;
            }
            if (g_LeaveAt && now >= g_LeaveAt)
            {
                g_LeaveAt = 0;
                const bool left = SafeSetViewMode(kCockpitMode);
                LogShimA(LogLevel::Info, kComponent, "[TESTSATVIEW] leave SetViewMode(1) ok=%d satellite=%d",
                         left ? 1 : 0, IsSatelliteOverviewActive() ? 1 : 0);
            }
            if (g_ZoomUntil)
            {
                // Stop on time, or at once if satellite was left.
                const bool hold = now < g_ZoomUntil && IsSatelliteOverviewActive();
                if (!hold || !WriteZoomSeh())
                {
                    g_ZoomUntil = 0;
                    LogShimA(LogLevel::Info, kComponent, "[TESTSATVIEW] zoom hold ended zoom %.2f -> %.2f",
                             g_ZoomBefore, ReadZoomSeh());
                }
                return;
            }
            if (g_Done)
                return;
            if (IsSatelliteOverviewActive())
            {
                g_Done = true;
                g_ZoomBefore = ReadZoomSeh();
                LogShimA(LogLevel::Info, kComponent, "[TESTSATVIEW] satellite active after %d attempt(s) zoom=%.2f",
                         g_Attempts, g_ZoomBefore);
                if (g_LeaveMs > 0)
                    g_LeaveAt = now + g_LeaveMs;
                if (g_ZoomHoldMs > 0 && WriteZoomSeh())
                    g_ZoomUntil = now + g_ZoomHoldMs;
                return;
            }
            if (now - g_PlayerSeenAt < g_DelayMs || (g_LastAttempt && now - g_LastAttempt < kRetryMs))
                return;
            if (g_Attempts >= kMaxAttempts)
            {
                g_Done = true;
                LogShimA(LogLevel::Warn, kComponent, "[TESTSATVIEW] gave up after %d attempts", g_Attempts);
                return;
            }
            g_LastAttempt = now;
            ++g_Attempts;
            const bool cheat = SetSatelliteCheatSeh();
            const bool called = SafeSetViewMode(kOverViewMode);
            LogShimA(LogLevel::Info, kComponent, "[TESTSATVIEW] attempt %d cheat=%d SetViewMode(7) ok=%d satellite=%d",
                     g_Attempts, cheat ? 1 : 0, called ? 1 : 0, IsSatelliteOverviewActive() ? 1 : 0);
            if (!called)
                LogShimA(LogLevel::Warn, kComponent, "[TESTSATVIEW] fault code=0x%08lX at=0x%08X data=0x%08X",
                         g_FaultCode, static_cast<unsigned>(g_FaultAddress), static_cast<unsigned>(g_FaultData));
        }
    }
}
