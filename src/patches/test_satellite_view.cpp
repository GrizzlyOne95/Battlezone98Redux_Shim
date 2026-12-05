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
// Single player only. Driver: TickTestSatelliteView, from ChunkEffect::Simulate
// on the game thread (bzr_hooks.cpp), next to TickRtsMarkers.
#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>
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
            using FnSetViewMode = void(__cdecl*)(void* player, int mode);
            constexpr size_t kProfileFlagsOffset = 0x30;
            constexpr uint32_t kProfileSatelliteCheat = 0x100; // bzview

            int g_State = -1; // -1 unread, 0 off, 1 on, 2 on but rows unbound
            ULONGLONG g_DelayMs = 5000;
            FnGetPlayer g_GetPlayer = nullptr;
            FnSetViewMode g_SetViewMode = nullptr;
            uintptr_t g_ProfilePtr = 0; // address of the profile pointer
            void* g_Player = nullptr;
            ULONGLONG g_PlayerSeenAt = 0;
            ULONGLONG g_LastAttempt = 0;
            int g_Attempts = 0;
            bool g_Done = false;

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
                uint32_t getPlayer = 0, setViewMode = 0, profile = 0;
                const HookEngine::EngineRow rows[] = {
                    {"HudFadeGetPlayer", &getPlayer},
                    {"SetViewMode", &setViewMode},
                    {"PlayerProfilePtr", &profile},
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
                g_State = 1;
                LogShimA(LogLevel::Info, kComponent, "[TESTSATVIEW] armed delayMs=%llu", g_DelayMs);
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

            bool SafeSetViewMode(void* player, int mode)
            {
                __try
                {
                    g_SetViewMode(player, mode);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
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
            }
            if (g_Done)
                return;
            if (IsSatelliteOverviewActive())
            {
                g_Done = true;
                LogShimA(LogLevel::Info, kComponent, "[TESTSATVIEW] satellite active after %d attempt(s)", g_Attempts);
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
            const bool called = SafeSetViewMode(player, kOverViewMode);
            LogShimA(LogLevel::Info, kComponent, "[TESTSATVIEW] attempt %d cheat=%d SetViewMode(7) ok=%d satellite=%d",
                     g_Attempts, cheat ? 1 : 0, called ? 1 : 0, IsSatelliteOverviewActive() ? 1 : 0);
        }
    }
}
