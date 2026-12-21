// mode_stress_driver.cpp
// BZR Open Shim - unattended mode-transition stress driver (release
// qualification only). See include/mode_stress_driver.h.
//
// OPENSHIM_MODE_STRESS_EARLY_END_HOLD_MS (0..60000, default 0): a mission
// that ends by itself is left after this long, so its end screen can be
// frame-captured.
//
// Off unless OPENSHIM_MODE_STRESS_PLAN names a plan file; then it installs
// one Ogre frame listener and, from frameEnded on the main thread, replays
// the stock shell button handlers of the exact GOG Redux 2.2.301 build:
//
//   launch (Instant Action, FUN_00789b00 at 0x00789BCA; custom campaign,
//   FUN_00790c60): queued name -> 0x00915540, current campaign string set
//   through 0x00482860, SetShellState(5), screen type 0, wrapper End(0),
//   LoadScreenPrep, wrapper Request(0x17 loading).
//
//   leave (in-game abort button FUN_00788fa0): wrapper End(0) when a screen
//   is up, SetShellState(2 QUIT), screen type 0, nMissionStatus
//   (0x0091830C) 0 so do_smain lands on the main menu.
//
//   done (main screen exit button FUN_0078c850): called with the main menu
//   screen, as the button does.
//
// "Ready" is the sim loop running: FUN_006185f0 sets 0x009183DC to 1 just
// before the frame loop and teardown FUN_00618970 clears it. Every guard row
// in scripts/patches.json must match or the driver stays off (fail closed).
//
// mp_host hosts a one-player game in this process, the way a player does it
// from the LAN screen: OpenShim's in-process no-sign-in LAN host
// ([Network] NoAuthLan=1), the LAN host selected as the server, the stock
// Click_MultiPlayer (FUN_0078c6c0) into the lobby, the lobby Create button's
// direct-create branch (FUN_0079e4f0 -> FUN_0079dab0), the map picked in the
// game room, its launch button (FUN_00795c10), then leave and the room and
// lobby Back buttons, and Stop Host. A solo launch needs Sync Join off
// (CanLaunchGame FUN_00573d00 lines 51-56); the harness turns it off. Its
// rows bind separately: without them only mp_host steps fail.
//
// ui opens an OpenShim shell screen from the main menu and clicks each
// control its registry row lists (kUiScreens) through the stock shell mouse
// entries the window procedure calls (FUN_005d4fe0 press, FUN_005d5030
// release, client pixels), so the click takes the stock cUI_View hit-test
// route; no handler is called directly. A "hit" control only proves routing:
// every listed button's click slot is swapped for a recorder for that one
// press/release and restored in the same frame, so destructive buttons (Erase
// progress) never run. A "click" control runs its real handler, once, while
// the other listed buttons record, and must open the screen the row names.
// The step then backs out to the main menu. Its
// rows bind only when the plan has a ui step.
//
// qsave / qload run inside the mission the step before left running: they
// queue the same request as the QuickSave / QuickLoad keys
// (QuickSave::Request), so the shipped gates apply. qsave waits for
// Save\quick.sav's write time to change; qload waits for the sim loop to stop
// and run again. The last step of the chain leaves the mission.
//
// display posts Alt+Enter to the game window (WM_SYSKEYDOWN/UP VK_RETURN with
// the Alt context bit, as reverse_engineering/Run-BZRDisplayStress.ps1
// -InputMode Post does), twice per cycle, from the main menu or, inside a
// qsave/qload chain, from the running mission. After each post it waits
// kDisplaySettleMs and checks that the window's caption came or went (the
// stock fullscreen window has none, d3d11_fullscreen_toggle.cpp) and that the
// mission or main menu is still there. No engine row: the window is found by
// its title on this thread, as quicksave.cpp finds it.

#include "mode_stress_driver.h"

#include "bzr_hooks_internal.h"
#include "bzr_string.h"
#include "game_state.h"
#include "hook_engine.h"
#include "ia_launch.h"
#include "lan_no_auth.h"
#include "lan_session.h"
#include "mode_stress_plan.h"
#include "quicksave.h"
#include "shell_screens.h"
#include "shim_log.h"
#include "sp_player_paint.h"
#include "sp_player_paint_policy.h"
#include "ui_performance.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace BZROpenShim
{
    // lan_screen.cpp and prelobby_screen.cpp.
    bool SelectLanHost(const std::string& endpoint, std::string& note, bool& recycled);
    bool CallStockClickMultiPlayer(void* mainScreen);

    namespace
    {
        using namespace ModeStress;

        constexpr char kComponent[] = "modestress";
        constexpr uint64_t kStartupTimeoutMs = 300000;  // first main menu
        constexpr uint64_t kMenuTimeoutMs = 120000;     // back to the menu
        constexpr uint64_t kLoadTimeoutMs = 300000;     // launch to sim loop
        constexpr uint64_t kMenuSettleMs = 2000;        // menu stable before acting
        constexpr int kRunStateQuit = 2;
        constexpr uint32_t kScreenTypeMainMenu = 0x01;
        constexpr int kScreenRequestLoading = 0x17;
        constexpr uint32_t kWrapperScreenOffset = 0x14;  // wrapper -> current screen
        constexpr uint32_t kScreenWrapperOffset = 0x138; // screen -> wrapper (stock buttons)

        using FnRootGet = void*(__cdecl*)();
        using FnRootAddFrameListener = void(__thiscall*)(void*, void*);
        using FnMainExitButton = void(__thiscall*)(void* screen);

        // mp_host
        constexpr uint64_t kMpHostStartTimeoutMs = 30000;
        constexpr uint64_t kMpNetworkTimeoutMs = 60000;  // the pre-lobby allows 45 s
        constexpr uint64_t kMpDropGraceMs = 2000;        // as the pre-lobby
        constexpr uint64_t kMpScreenTimeoutMs = 60000;
        constexpr uint64_t kMpScreenSettleMs = 1500;
        constexpr uint64_t kMpMapTimeoutMs = 15000;
        constexpr uint64_t kMpLaunchTimeoutMs = 60000;
        constexpr uint64_t kMpNavIntervalMs = 2000;
        constexpr uint32_t kLobbyObjectOffset = 0x1C4;   // FUN_0079ea90 line 112
        constexpr uint32_t kLobbyPopupOffset = 0x1C0;
        constexpr uint32_t kLobbyCreateFlag = 0x1FC;     // FUN_0079e4f0 lines 13-14
        constexpr uint32_t kLobbyCreateDirect = 0x1FD;
        constexpr uint32_t kLobbyPasswordAsked = 0x1FE;  // FUN_0079ea90 line 116 clears it
        constexpr uint32_t kLobbyStateOffset = 0x50;     // FUN_006cc050
        constexpr uint32_t kLobbyStateInRoom = 4;
        constexpr char kMpGameName[] = "ModeStress";

        using FnVoidCdecl = void(__cdecl*)();
        using FnPopupEnable = void(__thiscall*)(void* popup, uint32_t enable);
        using FnPopupReset = void(__thiscall*)(void* popup);
        using FnLobbyCreateGame = void(__thiscall*)(void* screen, BzrString name);  // ret 0x18

        enum class Phase
        {
            WaitStartupMenu,
            StepStart,
            ShellWaitMenu,
            ShellHold,
            LaunchWaitMenu,
            MpWaitMenu,
            MpWaitHost,
            MpWaitNetwork,
            MpWaitLobby,
            MpWaitRoom,
            MpWaitLaunch,
            UiWaitMenu,
            UiWaitScreen,
            UiProbe,
            UiWaitEffect,
            UiCloseWait,
            WaitReady,
            QSaveWait,
            QLoadWaitStop,
            QLoadWaitReady,
            DisplayWaitMenu,
            DisplaySettle,
            Hold,
            Leave,
            LeaveWaitMenu,
            ExitWaitMenu,
            Finished,
            Failed,
        };

        // engine_addresses rows; all or nothing.
        uint32_t g_SimLoopRunningAddr = 0;
        uint32_t g_MissionStatusAddr = 0;
        uint32_t g_WrapperGlobalAddr = 0;
        uint32_t g_ScreenTypeAddr = 0;
        uint32_t g_OldMissionModeAddr = 0;
        uint32_t g_MainExitButtonAddr = 0;
        uint32_t g_GuardSimLoopSet = 0;
        uint32_t g_GuardAbortButton = 0;
        uint32_t g_GuardIaLaunch = 0;
        uint32_t g_GuardCampaignLaunch = 0;

        // mp_host rows; bound on their own (all or nothing).
        uint32_t g_LobbySlotAddr = 0;
        uint32_t g_RoomSlotAddr = 0;
        uint32_t g_GuardLobbyState = 0;
        uint32_t g_GuardLobbyCreate = 0;
        uint32_t g_LobbyCreateGameAddr = 0;
        uint32_t g_PopupEnableAddr = 0;
        uint32_t g_PopupResetAddr = 0;
        uint32_t g_RoomLaunchAddr = 0;
        uint32_t g_RoomBackAddr = 0;
        uint32_t g_LobbyBackAddr = 0;
        bool g_MpRowsBound = false;

        // mp_host state
        bool g_MpHostStarted = false;
        bool g_MpAwaitDrop = false;
        bool g_MpMapSelected = false;
        uint64_t g_MpSinceMs = 0;    // the current screen/condition first seen
        uint64_t g_MpLastNavMs = 0;  // last map attempt or Back press (throttle)

        // qsave / qload
        constexpr uint64_t kQuickSaveTimeoutMs = 15000;  // request to quick.sav written
        constexpr uint64_t kQuickLoadStopTimeoutMs = 15000;  // request to the sim loop stopping
        bool g_QuickSaveHadFile = false;
        std::filesystem::file_time_type g_QuickSaveBaseline{};

        // display
        constexpr uint64_t kDisplaySettleMs = 3000;  // after each Alt+Enter
        HWND g_DisplayWindow = nullptr;
        uint32_t g_DisplayPosts = 0;      // Alt+Enter posts so far in this step
        bool g_DisplayWasWindowed = false; // mode before the last post

        std::atomic<bool> g_Enabled{false};
        std::atomic<bool> g_Shutdown{false};
        bool g_ListenerInstalled = false;
        bool g_ListenerWarned = false;

        std::vector<Step> g_Steps;  // the plan expanded by its loop count
        size_t g_Index = 0;
        Phase g_Phase = Phase::WaitStartupMenu;
        uint64_t g_PhaseStartMs = 0;
        uint64_t g_MenuSinceMs = 0;
        uint64_t g_ReadyMs = 0;
        // OPENSHIM_MODE_STRESS_EARLY_END_HOLD_MS (0..60000): after a mission
        // ends by itself, stay on the end screen this long before leaving,
        // so frame captures can show it. 0 = leave at once.
        uint64_t g_EarlyEndHoldMs = 0;
        uint64_t g_EarlyEndMs = 0;

        uint64_t NowMs() { return GetTickCount64(); }

        void SetPhase(Phase phase)
        {
            g_Phase = phase;
            g_PhaseStartMs = NowMs();
        }

        bool BindRows()
        {
            const HookEngine::EngineRow rows[] = {
                { "SimLoopRunning", &g_SimLoopRunningAddr },
                { "MissionStatus", &g_MissionStatusAddr },
                { "UiPerfShellWrapperGlobal", &g_WrapperGlobalAddr },
                { "UiCurrentScreenType", &g_ScreenTypeAddr },
                { "OldMissionMode", &g_OldMissionModeAddr },
                { "MainScreenExitButton", &g_MainExitButtonAddr },
                { "ModeStressSimLoopSet", &g_GuardSimLoopSet },
                { "ModeStressAbortButton", &g_GuardAbortButton },
                { "ModeStressIaLaunchSequence", &g_GuardIaLaunch },
                { "ModeStressCampaignLaunch", &g_GuardCampaignLaunch },
            };
            return HookEngine::BindEngineRows("Mode stress driver", rows) &&
                   Hooks::QueuedLoadNameBufferAddr() != 0 && IaLaunch::Available();
        }

        bool BindMpRows()
        {
            const HookEngine::EngineRow rows[] = {
                { "ModeStressLobbyScreenSlot", &g_LobbySlotAddr },
                { "MultiCreateScreenSlot", &g_RoomSlotAddr },
                { "ModeStressLobbyState", &g_GuardLobbyState },
                { "ModeStressLobbyCreateButton", &g_GuardLobbyCreate },
                { "ModeStressLobbyCreateGame", &g_LobbyCreateGameAddr },
                { "ModeStressPopupEnable", &g_PopupEnableAddr },
                { "ModeStressPopupReset", &g_PopupResetAddr },
                { "ModeStressRoomLaunchButton", &g_RoomLaunchAddr },
                { "ModeStressRoomBackButton", &g_RoomBackAddr },
                { "ModeStressLobbyBackButton", &g_LobbyBackAddr },
            };
            return HookEngine::BindEngineRows("Mode stress driver (mp_host)", rows);
        }

        const char* MissingEngineFunction()
        {
            if (!g_BzrFn_SetShellState) return "SetShellState";
            if (!g_BzrFn_UiDialogSetEnabled) return "UiDialogSetEnabled";
            if (!g_BzrFn_UiDialogAdvance) return "ShellRequest";
            if (!g_BzrFn_LoadScreenPrep) return "LoadScreenPrep";
            if (!g_BzrFn_BzrStringCtorFromCStr) return "BzrStringCtorFromCStr";
            if (!g_BzrFn_BzrStringDtor) return "BzrStringDtor";
            if (!g_BzrFn_LoadScreenClearSelection) return "LoadScreenClearSelection";
            return nullptr;
        }

        // --- Engine reads and calls (POD only, SEH guarded) -------------------
        struct Snapshot
        {
            bool readable = false;
            int runState = Hooks::kBzrRunStateUnknown;
            uint32_t simLoop = 0;
            uint32_t screenType = 0;
            void* wrapper = nullptr;
            void* screen = nullptr;
            bool screenOwnedByWrapper = false;
        };

        Snapshot ReadSnapshot()
        {
            Snapshot s;
            int run = Hooks::kBzrRunStateUnknown;
            if (!Hooks::TryReadBzrRunState(run))
                return s;
            s.runState = run;
            __try
            {
                s.simLoop = *reinterpret_cast<const volatile uint32_t*>(g_SimLoopRunningAddr);
                s.screenType = *reinterpret_cast<const volatile uint32_t*>(g_ScreenTypeAddr);
                s.wrapper = *reinterpret_cast<void* const volatile*>(g_WrapperGlobalAddr);
                if (s.wrapper)
                {
                    s.screen = *reinterpret_cast<void* const volatile*>(
                        static_cast<uint8_t*>(s.wrapper) + kWrapperScreenOffset);
                    if (s.screen)
                        s.screenOwnedByWrapper = *reinterpret_cast<void* const volatile*>(
                            static_cast<uint8_t*>(s.screen) + kScreenWrapperOffset) == s.wrapper;
                    // UiCurrentScreenType is the shell loop's entry type. After
                    // a multiplayer game the loop enters at the lobby (0xE,
                    // FUN_005d42e0 lines 113-115, 131-134) and the lobby's Back
                    // pops the history to the main menu (FUN_0079dd60 ->
                    // FUN_007c79a0) without changing it, so prefer the id the
                    // screen factory built the current screen with.
                    if (const uint32_t built = ShellScreens::BuiltScreenId(s.screen))
                        s.screenType = built;
                }
                s.readable = true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                s = Snapshot{};
            }
            return s;
        }

        bool AtMainMenu(const Snapshot& s)
        {
            const ShellUiState ui = ReadShellUiState();
            return s.readable && ui.readable && ui.wrapperActive &&
                   s.runState != Hooks::kBzrRunStateStarted && s.simLoop == 0 &&
                   s.screenType == kScreenTypeMainMenu && s.screen && s.screenOwnedByWrapper;
        }

        // The main menu has to stay up kMenuSettleMs before the driver acts on it.
        bool MenuSettled(const Snapshot& s)
        {
            if (!AtMainMenu(s))
            {
                g_MenuSinceMs = 0;
                return false;
            }
            const uint64_t now = NowMs();
            if (!g_MenuSinceMs)
                g_MenuSinceMs = now;
            return now - g_MenuSinceMs >= kMenuSettleMs;
        }

        bool CallLeave(void* wrapperOrNull)
        {
            __try
            {
                if (wrapperOrNull)
                    g_BzrFn_UiDialogSetEnabled(wrapperOrNull, 0);
                g_BzrFn_SetShellState(kRunStateQuit);
                *reinterpret_cast<volatile uint32_t*>(g_ScreenTypeAddr) = 0;
                *reinterpret_cast<volatile uint32_t*>(g_MissionStatusAddr) = 0;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool CallExit(void* screen)
        {
            __try
            {
                reinterpret_cast<FnMainExitButton>(static_cast<uintptr_t>(g_MainExitButtonAddr))(screen);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // --- mp_host engine reads and calls (POD only, SEH guarded) --------------
        // A stock shell screen held in `slotAddr`, when it is the wrapper's.
        uint8_t* LiveSlotScreen(uint32_t slotAddr, const Snapshot& s)
        {
            if (!slotAddr || !s.wrapper)
                return nullptr;
            __try
            {
                uint8_t* screen = *reinterpret_cast<uint8_t* const volatile*>(slotAddr);
                if (screen && *reinterpret_cast<void* const volatile*>(screen + kScreenWrapperOffset) == s.wrapper)
                    return screen;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return nullptr;
        }

        bool SlotSet(uint32_t slotAddr)
        {
            __try
            {
                return slotAddr && *reinterpret_cast<void* const volatile*>(slotAddr) != nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // FUN_006cc050 on the lobby screen's lobby object; -1 when unreadable.
        int LobbyState(uint8_t* lobbyScreen)
        {
            __try
            {
                const uint8_t* lobby = *reinterpret_cast<uint8_t* const*>(lobbyScreen + kLobbyObjectOffset);
                if (!lobby)
                    return -1;
                return *reinterpret_cast<const volatile int*>(lobby + kLobbyStateOffset);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        // The lobby Create button's direct-create branch (FUN_0079e4f0 lines
        // 11-27) with the driver's game name instead of the profile name.
        // 0 sent, 1 refused (state), 2 faulted.
        int CallLobbyCreate(uint8_t* lobbyScreen)
        {
            __try
            {
                if (LobbyState(lobbyScreen) != static_cast<int>(kLobbyStateInRoom) ||
                    lobbyScreen[kLobbyPasswordAsked] != 0)
                    return 1;
                void* popup = *reinterpret_cast<void**>(lobbyScreen + kLobbyPopupOffset);
                if (!popup)
                    return 1;
                lobbyScreen[kLobbyCreateFlag] = 1;
                lobbyScreen[kLobbyCreateDirect] = 1;
                reinterpret_cast<FnPopupEnable>(static_cast<uintptr_t>(g_PopupEnableAddr))(popup, 1);
                reinterpret_cast<FnPopupReset>(static_cast<uintptr_t>(g_PopupResetAddr))(popup);
                BzrString name = {};
                g_BzrFn_BzrStringCtorFromCStr(&name, kMpGameName);
                // By value: the callee owns and destroys the copy (ret 0x18).
                reinterpret_cast<FnLobbyCreateGame>(static_cast<uintptr_t>(g_LobbyCreateGameAddr))(lobbyScreen, name);
                return 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 2;
            }
        }

        bool CallButton(uint32_t addr)
        {
            __try
            {
                reinterpret_cast<FnVoidCdecl>(static_cast<uintptr_t>(addr))();
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool CallClickMultiPlayer(void* mainScreen)
        {
            __try
            {
                return CallStockClickMultiPlayer(mainScreen);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        std::wstring GameRoot()
        {
            wchar_t path[32768] = {};
            const DWORD size = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
            return size && size < std::size(path) ? std::filesystem::path(path).parent_path().wstring() : L"";
        }

        // Save\quick.sav's last-write time (quicksave.cpp QuickSavePath); false
        // when it is missing or unreadable.
        bool QuickSaveWriteTime(std::filesystem::file_time_type& out)
        {
            const std::wstring root = GameRoot();
            if (root.empty())
                return false;
            std::error_code error;
            const auto time = std::filesystem::last_write_time(
                std::filesystem::path(root) / "Save" / (std::string(QuickSave::kSlotStem) + ".sav"), error);
            if (error)
                return false;
            out = time;
            return true;
        }

        bool MissionLive(const Snapshot& s) { return s.runState == Hooks::kBzrRunStateStarted && s.simLoop == 1; }

        // What the stock readiness gate (0x00764870) answers. With NoAuthLan on,
        // LAN no-auth detours that gate (lan_no_auth.cpp LocalReady), so the
        // IsNetworkInit row no longer matches its bytes and QueryStockIsNetworkInit
        // reports -1; ask the detour's own answer instead.
        int NetworkReady()
        {
            if (LanNoAuth::Requested()) return LanNoAuth::Ready() ? 1 : 0;
            return QueryStockIsNetworkInit();
        }

        // The LAN and pre-lobby screens pump these from their ticks; mp_host
        // drives the shell without them, so it pumps them itself.
        void PumpLan()
        {
            if (ShellScreens::LiveScreen(ShellScreens::kLanScreenId) ||
                ShellScreens::LiveScreen(ShellScreens::kPreLobbyScreenId))
                return;
            LanNoAuth::PumpMainThread();
            LanSession::Tick();
        }

        void StopMpHost()
        {
            if (!g_MpHostStarted)
                return;
            g_MpHostStarted = false;
            LanSession::StopHost();
            LogShimA(LogLevel::Info, kComponent, "[MODESTRESS] mp_host LAN host stopped");
        }

        // --- display step -------------------------------------------------------
        struct FindWindowCtx
        {
            HWND found = nullptr;
        };

        BOOL CALLBACK FindGameWindowCb(HWND h, LPARAM context)
        {
            char title[256] = {};
            GetWindowTextA(h, title, sizeof(title));
            if (std::strstr(title, "Battlezone 98 Redux"))
            {
                reinterpret_cast<FindWindowCtx*>(context)->found = h;
                return FALSE;
            }
            return TRUE;
        }

        HWND FindGameWindow()
        {
            FindWindowCtx ctx;
            EnumThreadWindows(GetCurrentThreadId(), FindGameWindowCb, reinterpret_cast<LPARAM>(&ctx));
            return ctx.found;
        }

        // Windowed has a caption; the stock fullscreen window has none.
        bool WindowIsWindowed(HWND hwnd)
        {
            const LONG_PTR style = GetWindowLongPtrA(hwnd, GWL_STYLE);
            return (style & WS_CAPTION) == WS_CAPTION;
        }

        // Alt+Enter as Run-BZRDisplayStress.ps1 posts it (context bit 29 = Alt
        // held, scan code 0x1C; the key-up adds the previous-state and
        // transition bits).
        bool PostAltEnter(HWND hwnd)
        {
            const BOOL down = PostMessageA(hwnd, WM_SYSKEYDOWN, VK_RETURN, static_cast<LPARAM>(0x201C0001));
            const BOOL up = PostMessageA(hwnd, WM_SYSKEYUP, VK_RETURN, static_cast<LPARAM>(0xE01C0001u));
            return down && up;
        }

        // --- Logging ------------------------------------------------------------
        const char* StepArg(const Step& step) { return step.arg.empty() ? "-" : step.arg.c_str(); }

        void LogStep(const char* what, const Snapshot& s, const char* extra = "")
        {
            const Step& step = g_Steps[g_Index];
            LogShimA(LogLevel::Info, kComponent, "[MODESTRESS] step %u/%u %s %s %s run=%d screen=%u sim=%u%s%s",
                     static_cast<unsigned>(g_Index + 1), static_cast<unsigned>(g_Steps.size()),
                     KindName(step.kind), StepArg(step), what, s.runState, s.screenType, s.simLoop,
                     extra[0] ? " " : "", extra);
        }

        void Fail(const char* reason, const Snapshot& s)
        {
            if (g_Index < g_Steps.size())
            {
                const Step& step = g_Steps[g_Index];
                // Every mp_host failure is named "mp_host:<stage>".
                const char* prefix =
                    step.kind == StepKind::MpHost && std::strncmp(reason, "mp_host:", 8) != 0 ? "mp_host:" : "";
                LogShimA(LogLevel::Error, kComponent,
                         "[MODESTRESS] FAIL %s%s step=%u/%u kind=%s arg=%s run=%d screen=%u sim=%u",
                         prefix, reason, static_cast<unsigned>(g_Index + 1), static_cast<unsigned>(g_Steps.size()),
                         KindName(step.kind), StepArg(step), s.runState, s.screenType, s.simLoop);
            }
            else
            {
                LogShimA(LogLevel::Error, kComponent, "[MODESTRESS] FAIL %s run=%d screen=%u sim=%u", reason,
                         s.runState, s.screenType, s.simLoop);
            }
            LogShimA(LogLevel::Info, kComponent, "[MODESTRESS] plan stopped; the harness closes the game");
            StopMpHost();
            SetPhase(Phase::Failed);
        }

        bool PhaseTimedOut(uint64_t limitMs) { return NowMs() - g_PhaseStartMs >= limitMs; }

        // The next step runs inside the mission this one leaves running.
        bool NextContinuesMission() { return g_Index + 1 < g_Steps.size() && g_Steps[g_Index + 1].inMission; }

        // Posts the next Alt+Enter of a display step and waits for it to settle.
        void DisplayPost(const Snapshot& s)
        {
            if (!g_DisplayWindow || !IsWindow(g_DisplayWindow))
                g_DisplayWindow = FindGameWindow();
            if (!g_DisplayWindow)
                return Fail("display: game window not found", s);
            g_DisplayWasWindowed = WindowIsWindowed(g_DisplayWindow);
            if (!PostAltEnter(g_DisplayWindow))
                return Fail("display: PostMessage failed", s);
            ++g_DisplayPosts;
            char extra[64];
            std::snprintf(extra, sizeof(extra), "post=%u/%u from=%s", static_cast<unsigned>(g_DisplayPosts),
                          static_cast<unsigned>(g_Steps[g_Index].cycles * 2),
                          g_DisplayWasWindowed ? "windowed" : "fullscreen");
            LogStep("toggle", s, extra);
            SetPhase(Phase::DisplaySettle);
        }

        // --- ui step ------------------------------------------------------------
        // A registry row: how to reach the screen from the main menu, and the
        // controls to click, in order, each on the screen current at that
        // point. Only list a control as Click when its handler is harmless
        // (navigation); everything else is Hit.
        enum class UiProbeKind
        {
            Hit,    // stock routing reaches it; its handler does not run
            Click,  // its real handler runs and must bring up `opens`
        };
        constexpr uint32_t kUiOpenedScreen = 0xFFFFFFFFu;  // the stock screen the step opened
        struct UiControl
        {
            const char* label;  // short name for markers
            const char* widget; // cUI_View name
            UiProbeKind probe;
            uint32_t opens;     // Click only: screen id, or kUiOpenedScreen
            bool optional;      // built only in some states; skipped when absent
            // Click only: what the handler must have changed, for a click that stays on its screen.
            bool (*check)() = nullptr;
        };
        using UiOpenFn = uint32_t (*)(const char*& why);  // stock screen to request; 0 = cannot
        struct UiScreen
        {
            const char* id;
            UiOpenFn open;
            const UiControl* controls;
            size_t count;
        };

        const UiControl kCampaignResetControls[] = {
            { "button", "OpenShimCampaignReset_Button", UiProbeKind::Click, ShellScreens::kCampaignResetScreenId, false },
            // Restart is built only while the campaign is past mission 1.
            { "restart", "OpenShimCampaignReset_Restart", UiProbeKind::Hit, 0, true },
            { "erase", "OpenShimCampaignReset_Erase", UiProbeKind::Hit, 0, false },
            { "back", "OpenShimCampaignReset_Back", UiProbeKind::Hit, 0, false },
            { "cancel", "OpenShimCampaignReset_Cancel", UiProbeKind::Click, kUiOpenedScreen, false },
        };
        const UiControl kDatabaseControls[] = {
            // Single Player shows no DATABASE button while it shows the training prompt.
            { "button", "OpenShimDatabase_Button", UiProbeKind::Click, ShellScreens::kDatabaseScreenId, false },
            { "tab0", "OpenShimDatabase_Tab0", UiProbeKind::Hit, 0, false },
            { "row0", "OpenShimDatabase_Row0", UiProbeKind::Hit, 0, false },
            { "back", "OpenShimDatabase_Back", UiProbeKind::Click, kUiOpenedScreen, false },
        };
        const UiControl kSkirmishControls[] = {
            { "button", "OpenShimSkirmish_Button", UiProbeKind::Click, ShellScreens::kSkirmishScreenId, false },
            { "prev0", "OpenShimSkirmish_Prev0", UiProbeKind::Hit, 0, false },
            { "next7", "OpenShimSkirmish_Next7", UiProbeKind::Hit, 0, false },  // last settings row
            { "prev8", "OpenShimSkirmish_Prev8", UiProbeKind::Hit, 0, false },  // map picker
            { "next8", "OpenShimSkirmish_Next8", UiProbeKind::Hit, 0, false },
            { "next9", "OpenShimSkirmish_Next9", UiProbeKind::Hit, 0, false },  // ship picker
            { "launch", "OpenShimSkirmish_Launch", UiProbeKind::Hit, 0, false },
            { "back", "OpenShimSkirmish_Back", UiProbeKind::Click, kUiOpenedScreen, false },
        };
        // Customize Ship saves each pick to openshim.ini (the runner restores it). The
        // steps after this one then fly painted craft: the shared paint ends as Tiger
        // Stripe, and one ship keeps a Splinter paint of its own.
        template <SpPlayerPaint::FinishKind Finish, size_t Color>
        bool SharedPaintIs()
        {
            return SpPlayerPaint::ReadConfiguredVariantKey() ==
                   SpPlayerPaint::VariantKeyForFinishAndColor(Finish, Color);
        }
        using PaintFinish = SpPlayerPaint::FinishKind;
        constexpr uint32_t kPaintScreen = ShellScreens::kCustomizeShipScreenId;
        const UiControl kCustomizeShipControls[] = {
            { "stock", "OpenShimCustomize_Finish0", UiProbeKind::Click, kPaintScreen, false,
              &SharedPaintIs<PaintFinish::Stock, 0> },
            { "solid", "OpenShimCustomize_Finish1", UiProbeKind::Click, kPaintScreen, false,
              &SharedPaintIs<PaintFinish::Solid, 0> },
            { "color1", "OpenShimCustomize_Color1", UiProbeKind::Click, kPaintScreen, false,
              &SharedPaintIs<PaintFinish::Solid, 1> },
            { "tiger", "OpenShimCustomize_Finish5", UiProbeKind::Click, kPaintScreen, false,
              &SharedPaintIs<PaintFinish::Tiger, 0> },
            { "color3", "OpenShimCustomize_Color3", UiProbeKind::Click, kPaintScreen, false,
              &SharedPaintIs<PaintFinish::Tiger, 3> },
            { "tab1", "OpenShimCustomize_Tab1", UiProbeKind::Click, kPaintScreen, false },
            { "row2", "OpenShimCustomize_Row2", UiProbeKind::Click, kPaintScreen, false },
            { "apply-all", "OpenShimCustomize_ApplyAll", UiProbeKind::Click, kPaintScreen, false,
              &SharedPaintIs<PaintFinish::Tiger, 3> },
            // From here on only this ship changes; the shared paint must not.
            { "apply-one", "OpenShimCustomize_ApplyOne", UiProbeKind::Click, kPaintScreen, false,
              &SharedPaintIs<PaintFinish::Tiger, 3> },
            { "splinter", "OpenShimCustomize_Finish4", UiProbeKind::Click, kPaintScreen, false,
              &SharedPaintIs<PaintFinish::Tiger, 3> },
            { "back", "OpenShimCustomize_Back", UiProbeKind::Hit, 0, false },
        };
        // Every hub tile opens its page and Back returns to the hub. The tiles are the
        // first nine rows of kShimSettingsCategories, in order.
        const UiControl kOptionsHubControls[] = {
            { "common", "OpenShimHub_Common", UiProbeKind::Click, ShellScreens::kOptionsCategoryScreenIdBase + 0, false },
            { "common-back", "OpenShimCategory_Back", UiProbeKind::Click, ShellScreens::kOptionsHubScreenId, false },
            { "video", "OpenShimHub_Video", UiProbeKind::Click, ShellScreens::kOptionsCategoryScreenIdBase + 1, false },
            { "video-back", "OpenShimCategory_Back", UiProbeKind::Click, ShellScreens::kOptionsHubScreenId, false },
            { "audio", "OpenShimHub_Audio", UiProbeKind::Click, ShellScreens::kOptionsCategoryScreenIdBase + 2, false },
            { "audio-back", "OpenShimCategory_Back", UiProbeKind::Click, ShellScreens::kOptionsHubScreenId, false },
            { "hud", "OpenShimHub_HUD", UiProbeKind::Click, ShellScreens::kOptionsCategoryScreenIdBase + 3, false },
            { "hud-back", "OpenShimCategory_Back", UiProbeKind::Click, ShellScreens::kOptionsHubScreenId, false },
            { "controls", "OpenShimHub_Controls", UiProbeKind::Click, ShellScreens::kOptionsCategoryScreenIdBase + 4, false },
            { "controls-back", "OpenShimCategory_Back", UiProbeKind::Click, ShellScreens::kOptionsHubScreenId, false },
            { "gameplay", "OpenShimHub_Gameplay", UiProbeKind::Click, ShellScreens::kOptionsCategoryScreenIdBase + 5, false },
            { "gameplay-back", "OpenShimCategory_Back", UiProbeKind::Click, ShellScreens::kOptionsHubScreenId, false },
            { "commands", "OpenShimHub_Commands", UiProbeKind::Click, ShellScreens::kOptionsCategoryScreenIdBase + 6, false },
            { "commands-back", "OpenShimCategory_Back", UiProbeKind::Click, ShellScreens::kOptionsHubScreenId, false },
            { "multiplayer", "OpenShimHub_Multiplayer", UiProbeKind::Click, ShellScreens::kOptionsCategoryScreenIdBase + 7, false },
            { "multiplayer-back", "OpenShimCategory_Back", UiProbeKind::Click, ShellScreens::kOptionsHubScreenId, false },
            { "system", "OpenShimHub_System", UiProbeKind::Click, ShellScreens::kOptionsCategoryScreenIdBase + 8, false },
            { "system-back", "OpenShimCategory_Back", UiProbeKind::Click, ShellScreens::kOptionsHubScreenId, false },
        };
        const UiControl kOptionsPageControls[] = {
            { "value0", "OpenShimCategory_Value0", UiProbeKind::Hit, 0, false },
            { "back", "OpenShimCategory_Back", UiProbeKind::Hit, 0, false },
        };
        const UiScreen kUiScreens[] = {
            { "campaign_reset", &Hooks::CampaignResetStressScreen, kCampaignResetControls,
              std::size(kCampaignResetControls) },
            { "database", &Hooks::DatabaseStressScreen, kDatabaseControls, std::size(kDatabaseControls) },
            { "skirmish", &Hooks::SkirmishStressScreen, kSkirmishControls, std::size(kSkirmishControls) },
            { "customize_ship", [](const char*&) { return kPaintScreen; }, kCustomizeShipControls,
              std::size(kCustomizeShipControls) },
            { "options_hub", [](const char*&) { return ShellScreens::kOptionsHubScreenId; }, kOptionsHubControls,
              std::size(kOptionsHubControls) },
            { "options_quality", [](const char*& why) { return Hooks::OptionsPageStressScreen("Quality", why); },
              kOptionsPageControls, std::size(kOptionsPageControls) },
            { "options_effects", [](const char*& why) { return Hooks::OptionsPageStressScreen("Effects", why); },
              kOptionsPageControls, std::size(kOptionsPageControls) },
            { "options_screenfx", [](const char*& why) { return Hooks::OptionsPageStressScreen("Screen FX", why); },
              kOptionsPageControls, std::size(kOptionsPageControls) },
            { "options_display", [](const char*& why) { return Hooks::OptionsPageStressScreen("Display", why); },
              kOptionsPageControls, std::size(kOptionsPageControls) },
            { "options_performance", [](const char*& why) { return Hooks::OptionsPageStressScreen("Performance", why); },
              kOptionsPageControls, std::size(kOptionsPageControls) },
            { "options_accessibility", [](const char*& why) { return Hooks::OptionsPageStressScreen("Accessibility", why); },
              kOptionsPageControls, std::size(kOptionsPageControls) },
            { "options_controller", [](const char*& why) { return Hooks::OptionsPageStressScreen("Controller", why); },
              kOptionsPageControls, std::size(kOptionsPageControls) },
            { "options_hudcolors", [](const char*& why) { return Hooks::OptionsPageStressScreen("HUD Colors", why); },
              kOptionsPageControls, std::size(kOptionsPageControls) },
            { "options_lighting", [](const char*& why) { return Hooks::OptionsPageStressScreen("Lighting", why); },
              kOptionsPageControls, std::size(kOptionsPageControls) },
        };
        constexpr size_t kUiMaxControls = 24;  // recorder slots (32 at most: g_UiFired bits); checked at plan load

        constexpr uint64_t kUiScreenTimeoutMs = 15000;  // a requested screen comes up
        constexpr uint64_t kUiSettleMs = 1500;          // fade-in and the input time gate (FUN_007c6320)
        constexpr uint64_t kUiRetryMs = 2000;           // between attempts on one control
        constexpr int kUiAttempts = 3;
        constexpr uint64_t kUiCloseRetryMs = 5000;
        constexpr int kUiCloseBacks = 3;
        constexpr size_t kUiChildBeginOffset = 0x12C;  // cUI_View children (campaign_reset.cpp)
        constexpr size_t kUiChildEndOffset = 0x130;
        constexpr size_t kUiNameOffset = 0x20;
        constexpr size_t kUiNameMax = 0xC8;
        constexpr size_t kUiRectOffset = 0x04;          // float x, y, w, h in client pixels (FUN_007d2810)
        constexpr size_t kButtonClickSlotOffset = 0x154; // cUI_Button onClick (SetOnClick 0x007C23E0)
        constexpr size_t kButtonPressedOffset = 0x14A;   // set by MousePressed 0x007C2BB0
        constexpr int kUiMaxDepth = 8;
        constexpr char kButtonRtti[] = ".?AVcUI_Button@@";
        constexpr char kWrapperRtti[] = ".?AVcUI_Parent@@";

        using FnShellMouse = bool(__cdecl*)(int x, int y, int button);
        uint32_t g_ShellMousePressAddr = 0;
        uint32_t g_ShellMouseReleaseAddr = 0;
        bool g_UiRowsBound = false;

        const UiScreen* g_UiScreen = nullptr;
        size_t g_UiControl = 0;
        uint32_t g_UiOpened = 0;      // stock screen requested from the menu
        uint32_t g_UiWant = 0;        // screen the current control lives on
        uint64_t g_UiStepStartMs = 0;
        uint64_t g_UiSinceMs = 0;     // g_UiWant first seen current
        uint64_t g_UiLastTryMs = 0;
        int g_UiAttempts = 0;
        int g_UiBacks = 0;
        volatile uint32_t g_UiFired = 0;

        template <int N>
        void __cdecl UiRecorder()
        {
            g_UiFired = g_UiFired | (1u << N);
        }
        using FnClick = void(__cdecl*)();
        template <size_t... Is>
        FnClick UiRecorderAt(size_t i, std::index_sequence<Is...>)
        {
            static constexpr FnClick kRecorders[] = { &UiRecorder<static_cast<int>(Is)>... };
            return kRecorders[i];
        }

        const UiScreen* FindUiScreen(const std::string& id)
        {
            for (const UiScreen& screen : kUiScreens)
                if (id == screen.id)
                    return &screen;
            return nullptr;
        }

        bool BindUiRows()
        {
            const HookEngine::EngineRow rows[] = {
                { "ModeStressShellMousePress", &g_ShellMousePressAddr },
                { "ModeStressShellMouseRelease", &g_ShellMouseReleaseAddr },
            };
            return HookEngine::BindEngineRows("Mode stress driver (ui)", rows);
        }

        bool UiNameEqualsSeh(void* widget, const char* name)
        {
            __try
            {
                return std::strncmp(static_cast<const char*>(widget) + kUiNameOffset, name, kUiNameMax) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool UiChildrenSeh(void* parent, void**& begin, void**& end)
        {
            __try
            {
                auto* bytes = static_cast<uint8_t*>(parent);
                begin = *reinterpret_cast<void***>(bytes + kUiChildBeginOffset);
                end = *reinterpret_cast<void***>(bytes + kUiChildEndOffset);
                return begin && end && end >= begin && end - begin <= 1024;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void* UiReadChildSeh(void** slot)
        {
            __try
            {
                return *slot;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // Depth-first search of the live view tree.
        void* FindWidget(void* parent, const char* name, int depth = 0)
        {
            void** begin = nullptr;
            void** end = nullptr;
            if (!parent || depth > kUiMaxDepth || !UiChildrenSeh(parent, begin, end))
                return nullptr;
            for (void** it = begin; it != end; ++it)
            {
                void* child = UiReadChildSeh(it);
                if (!child)
                    continue;
                if (UiNameEqualsSeh(child, name))
                    return child;
                if (void* found = FindWidget(child, name, depth + 1))
                    return found;
            }
            return nullptr;
        }

        bool VtableIsSeh(void* object, const char* rtti)
        {
            uintptr_t vtable = 0;
            __try
            {
                vtable = *reinterpret_cast<const uintptr_t*>(object);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return vtable && Hooks::VtableTypeNameMatches(vtable, rtti);
        }

        // The centre of the widget's laid-out rectangle, in the client pixels
        // the window procedure passes to the shell mouse entries.
        bool WidgetCentreSeh(void* widget, int& x, int& y)
        {
            float r[4] = {};
            __try
            {
                std::memcpy(r, static_cast<const uint8_t*>(widget) + kUiRectOffset, sizeof(r));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            if (!(r[2] >= 1.0f && r[3] >= 1.0f && r[0] > -16384.0f && r[1] > -16384.0f && r[0] < 16384.0f &&
                  r[1] < 16384.0f && r[2] < 16384.0f && r[3] < 16384.0f))
                return false;
            x = static_cast<int>(r[0] + r[2] * 0.5f);
            y = static_cast<int>(r[1] + r[3] * 0.5f);
            return true;
        }

        // One left click through the stock entries, as WM_LBUTTONDOWN/UP.
        bool InjectClickSeh(int x, int y)
        {
            __try
            {
                reinterpret_cast<FnShellMouse>(static_cast<uintptr_t>(g_ShellMousePressAddr))(x, y, 0);
                reinterpret_cast<FnShellMouse>(static_cast<uintptr_t>(g_ShellMouseReleaseAddr))(x, y, 0);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Swaps every listed button's click slot for a recorder, clicks, and
        // puts the slots back before returning; a press flag left set by a
        // dropped release is cleared so no later release can fire it.
        bool HitProbeSeh(void* const* buttons, size_t count, int x, int y, uint32_t& fired)
        {
            void* saved[kUiMaxControls] = {};
            bool swapped[kUiMaxControls] = {};
            bool ok = true;
            g_UiFired = 0;
            __try
            {
                for (size_t i = 0; i < count; ++i)
                {
                    if (!buttons[i])
                        continue;
                    saved[i] = *reinterpret_cast<void* const*>(static_cast<uint8_t*>(buttons[i]) + kButtonClickSlotOffset);
                    swapped[i] = true;  // before the call, so a fault inside it still restores the slot
                    g_BzrFn_SetOnClick(buttons[i], reinterpret_cast<void*>(UiRecorderAt(i, std::make_index_sequence<kUiMaxControls>{})));
                }
                reinterpret_cast<FnShellMouse>(static_cast<uintptr_t>(g_ShellMousePressAddr))(x, y, 0);
                reinterpret_cast<FnShellMouse>(static_cast<uintptr_t>(g_ShellMouseReleaseAddr))(x, y, 0);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                ok = false;
            }
            for (size_t i = 0; i < count; ++i)
            {
                if (!swapped[i])
                    continue;
                __try
                {
                    *(static_cast<uint8_t*>(buttons[i]) + kButtonPressedOffset) = 0;
                    *reinterpret_cast<void**>(static_cast<uint8_t*>(buttons[i]) + kButtonClickSlotOffset) = saved[i];
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    ok = false;
                }
            }
            fired = g_UiFired;
            return ok;
        }

        bool ScreenIs(const Snapshot& s, uint32_t id)
        {
            if (!s.screen || !s.screenOwnedByWrapper)
                return false;
            if (id >= ShellScreens::kCustomScreenIdBase)
                return ShellScreens::LiveScreen(id) == s.screen;
            return ShellScreens::BuiltScreenId(s.screen) == id;
        }

        void UiFail(const char* control, const char* stage, const Snapshot& s)
        {
            char reason[160];
            std::snprintf(reason, sizeof(reason), "ui:%s:%s:%s", g_UiScreen ? g_UiScreen->id : "-", control, stage);
            Fail(reason, s);
        }

        // The screen the current control lives on is up; wait out its fade.
        bool UiScreenSettled(const Snapshot& s)
        {
            if (!ScreenIs(s, g_UiWant))
            {
                g_UiSinceMs = 0;
                return false;
            }
            const uint64_t now = NowMs();
            if (!g_UiSinceMs)
                g_UiSinceMs = now;
            return now - g_UiSinceMs >= kUiSettleMs;
        }

        void UiNextControl()
        {
            ++g_UiControl;
            g_UiAttempts = 0;
            g_UiLastTryMs = 0;
            SetPhase(Phase::UiProbe);
        }

        void UiProbeTick(const Snapshot& s)
        {
            const bool done = g_UiControl >= g_UiScreen->count;
            if (!ScreenIs(s, g_UiWant))
                return UiFail(done ? "-" : g_UiScreen->controls[g_UiControl].label, "left-screen", s);
            if (!UiScreenSettled(s))
                return;
            if (done)
            {
                g_UiBacks = 1;
                g_MenuSinceMs = 0;
                if (!ShellScreens::Back(s.screen))
                    return UiFail("-", "close", s);
                LogStep("closing", s);
                SetPhase(Phase::UiCloseWait);
                return;
            }
            const UiControl& c = g_UiScreen->controls[g_UiControl];
            const uint64_t now = NowMs();
            if (g_UiLastTryMs && now - g_UiLastTryMs < kUiRetryMs)
                return;
            void* widget = FindWidget(s.screen, c.widget);
            if (!widget)
            {
                if (!c.optional)
                    return UiFail(c.label, "find", s);
                char extra[96];
                std::snprintf(extra, sizeof(extra), "name=%s result=absent", c.label);
                LogStep("control", s, extra);
                return UiNextControl();
            }
            if (!VtableIsSeh(widget, kButtonRtti))
                return UiFail(c.label, "type", s);
            int x = 0;
            int y = 0;
            if (!WidgetCentreSeh(widget, x, y))
                return UiFail(c.label, "rect", s);
            g_UiLastTryMs = now;
            ++g_UiAttempts;

            // Every other listed button on this screen records instead of
            // acting, so a misrouted click can never run Erase or Restart.
            // A Hit target records too; a Click target stays live. Screen
            // changes are deferred (ShellRequestScreen/ShellBackScreen only
            // set the manager's transition byte), so the swapped buttons
            // are still alive when HitProbeSeh restores them.
            const bool click = c.probe == UiProbeKind::Click;
            void* buttons[kUiMaxControls] = {};
            for (size_t i = 0; i < g_UiScreen->count; ++i)
            {
                if (click && i == g_UiControl)
                    continue;
                void* b = i == g_UiControl ? widget : FindWidget(s.screen, g_UiScreen->controls[i].widget);
                // One widget can have several rows (each page's Back on the hub
                // screen): only the current row stands for it.
                if (b && (i == g_UiControl || b != widget) && VtableIsSeh(b, kButtonRtti))
                    buttons[i] = b;
            }
            uint32_t fired = 0;
            if (!HitProbeSeh(buttons, g_UiScreen->count, x, y, fired))
                return UiFail(c.label, "inject", s);

            if (click)
            {
                if (fired)
                {
                    LogShimA(LogLevel::Error, kComponent,
                             "[MODESTRESS] ui %s click fired=0x%X (bit per registry row)", c.label, fired);
                    return UiFail(c.label, "wrong-control", s);
                }
                char extra[96];
                std::snprintf(extra, sizeof(extra), "name=%s probe=click attempt=%d x=%d y=%d", c.label,
                              g_UiAttempts, x, y);
                LogStep("click-sent", s, extra);
                SetPhase(Phase::UiWaitEffect);
                return;
            }

            if (fired == (1u << g_UiControl))
            {
                char extra[96];
                std::snprintf(extra, sizeof(extra), "name=%s probe=hit result=ok attempt=%d x=%d y=%d", c.label,
                              g_UiAttempts, x, y);
                LogStep("control", s, extra);
                return UiNextControl();
            }
            if (fired)
            {
                LogShimA(LogLevel::Error, kComponent, "[MODESTRESS] ui %s hit fired=0x%X (bit per registry row)",
                         c.label, fired);
                return UiFail(c.label, "wrong-control", s);
            }
            if (g_UiAttempts >= kUiAttempts)
            {
                LogShimA(LogLevel::Error, kComponent,
                         "[MODESTRESS] ui %s: %d stock-routed clicks at x=%d y=%d did not reach the button",
                         c.label, g_UiAttempts, x, y);
                return UiFail(c.label, "hit", s);
            }
        }

        void UiWaitEffectTick(const Snapshot& s)
        {
            const UiControl& c = g_UiScreen->controls[g_UiControl];
            const uint32_t want = c.opens == kUiOpenedScreen ? g_UiOpened : c.opens;
            if (ScreenIs(s, want) && (!c.check || c.check()))
            {
                char extra[96];
                std::snprintf(extra, sizeof(extra), "name=%s probe=click result=ok attempt=%d", c.label,
                              g_UiAttempts);
                LogStep("control", s, extra);
                g_UiWant = want;
                g_UiSinceMs = 0;
                return UiNextControl();
            }
            // One click only: its handler ran (or not) through the real route,
            // and a second click during a slow transition could land on the
            // next screen.
            if (PhaseTimedOut(kUiScreenTimeoutMs))
                UiFail(c.label, "effect", s);
        }

        // --- Step actions -----------------------------------------------------
        void Launch(const Step& step, const Snapshot& s)
        {
            if (!IaLaunch::WriteQueuedName(step.arg.c_str()))
                return Fail("launch: queued name write failed", s);
            const char* campaign = nullptr;
            if (step.kind == StepKind::InstantAction)
                campaign = "instant_action";  // FUN_00789b00 sets this literal
            else if (!step.campaign.empty())
                campaign = step.campaign.c_str();
            if (campaign && !IaLaunch::SetCampaign(campaign))
                return Fail("launch: campaign set faulted", s);
            if (step.kind == StepKind::Mission)
            {
                // FUN_00790c60 (custom campaign launch) sets the mission mode to 1.
                *reinterpret_cast<volatile uint32_t*>(g_OldMissionModeAddr) = 1;
            }
            if (UiPerf::IsEnabled())
                UiPerf::NotifyShellRequest(kScreenRequestLoading);
            if (!IaLaunch::CallLaunch(s.wrapper))
                return Fail("launch: engine call faulted", s);
            LogStep("launched", s);
            SetPhase(Phase::WaitReady);
        }

        // Abort-button semantics (FUN_00788fa0), also used when the mission
        // ended by itself and its success/failure screen is up.
        bool TryLeave(const Snapshot& s)
        {
            void* wrapper = nullptr;
            if (s.screenType != 0 && s.screenType != kScreenTypeMainMenu)
            {
                if (!s.screen || !s.screenOwnedByWrapper)
                    return false;  // a screen is being built; retry next frame
                wrapper = s.wrapper;
            }
            else if (s.runState != Hooks::kBzrRunStateStarted)
            {
                // Mission over, result screen not up yet (or already at the menu).
                return false;
            }
            if (!CallLeave(wrapper))
            {
                Fail("leave: engine call faulted", s);
                return true;
            }
            LogStep("leave-requested", s);
            return true;
        }

        void NextStep()
        {
            ++g_Index;
            g_MenuSinceMs = 0;
            SetPhase(g_Index < g_Steps.size() ? Phase::StepStart : Phase::ExitWaitMenu);
            if (g_Index >= g_Steps.size())
                LogShimA(LogLevel::Info, kComponent, "[MODESTRESS] done steps=%u",
                         static_cast<unsigned>(g_Steps.size()));
        }

        void Tick()
        {
            const Snapshot s = ReadSnapshot();
            switch (g_Phase)
            {
            case Phase::WaitStartupMenu:
                if (MenuSettled(s))
                {
                    if (const char* missing = MissingEngineFunction())
                    {
                        char reason[96];
                        std::snprintf(reason, sizeof(reason), "engine function %s not bound", missing);
                        return Fail(reason, s);
                    }
                    LogShimA(LogLevel::Info, kComponent, "[MODESTRESS] main menu reached; starting %u steps",
                             static_cast<unsigned>(g_Steps.size()));
                    SetPhase(Phase::StepStart);
                }
                else if (PhaseTimedOut(kStartupTimeoutMs))
                {
                    Fail("main menu not reached after startup", s);
                }
                return;

            case Phase::StepStart:
            {
                const Step& step = g_Steps[g_Index];
                LogStep("begin", s);
                switch (step.kind)
                {
                case StepKind::Shell:
                    SetPhase(Phase::ShellWaitMenu);
                    break;
                case StepKind::Mission:
                case StepKind::InstantAction:
                    SetPhase(Phase::LaunchWaitMenu);
                    break;
                case StepKind::Ui:
                    g_UiScreen = FindUiScreen(step.arg);  // checked at plan load
                    g_UiControl = 0;
                    g_UiAttempts = 0;
                    g_UiLastTryMs = 0;
                    g_UiStepStartMs = NowMs();
                    if (!g_UiRowsBound || !g_BzrFn_SetOnClick)
                        return UiFail("-", "rows", s);
                    SetPhase(Phase::UiWaitMenu);
                    break;
                case StepKind::MpHost:
                    if (!g_MpRowsBound)
                        return Fail("mp_host:rows engine rows did not bind", s);
                    if (!LanNoAuth::Enabled())
                        return Fail("mp_host:no-auth-lan [Network] NoAuthLan is off", s);
                    g_MpAwaitDrop = false;
                    g_MpMapSelected = false;
                    g_MpSinceMs = 0;
                    SetPhase(Phase::MpWaitMenu);
                    break;
                case StepKind::QuickSave:
                    if (!QuickSave::IsEnabled())
                        return Fail("qsave: QuickSave disabled", s);
                    if (!MissionLive(s))
                        return Fail("qsave: no running mission", s);
                    g_QuickSaveHadFile = QuickSaveWriteTime(g_QuickSaveBaseline);
                    QuickSave::Request(true);
                    SetPhase(Phase::QSaveWait);
                    break;
                case StepKind::QuickLoad:
                {
                    if (!QuickSave::IsEnabled())
                        return Fail("qload: QuickSave disabled", s);
                    if (!MissionLive(s))
                        return Fail("qload: no running mission", s);
                    std::filesystem::file_time_type unused{};
                    if (!QuickSaveWriteTime(unused))
                        return Fail("qload: no quick.sav", s);
                    QuickSave::Request(false);
                    LogStep("load-requested", s);
                    SetPhase(Phase::QLoadWaitStop);
                    break;
                }
                case StepKind::Display:
                    g_DisplayPosts = 0;
                    if (!step.inMission)
                    {
                        SetPhase(Phase::DisplayWaitMenu);
                        break;
                    }
                    if (!MissionLive(s))
                        return Fail("display: no running mission", s);
                    LogStep("ready", s);
                    DisplayPost(s);
                    break;
                }
                return;
            }

            case Phase::DisplayWaitMenu:
                if (MenuSettled(s))
                {
                    LogStep("ready", s);
                    DisplayPost(s);
                }
                else if (PhaseTimedOut(kMenuTimeoutMs))
                {
                    Fail("display: main menu not reached", s);
                }
                return;

            case Phase::DisplaySettle:
            {
                if (!PhaseTimedOut(kDisplaySettleMs))
                    return;
                const Step& step = g_Steps[g_Index];
                if (step.inMission ? !MissionLive(s) : !AtMainMenu(s))
                    return Fail(step.inMission ? "display: mission lost after Alt+Enter"
                                               : "display: main menu lost after Alt+Enter",
                                s);
                if (!IsWindow(g_DisplayWindow))
                    return Fail("display: game window gone after Alt+Enter", s);
                const bool windowed = WindowIsWindowed(g_DisplayWindow);
                if (windowed == g_DisplayWasWindowed)
                    return Fail("display: window mode did not change after Alt+Enter", s);
                LogStep("settled", s, windowed ? "now=windowed" : "now=fullscreen");
                if (g_DisplayPosts < step.cycles * 2)
                    return DisplayPost(s);
                if (step.inMission && !NextContinuesMission())
                {
                    // Last step of the chain: leave as a mission step does
                    // (LeaveWaitMenu logs "end").
                    SetPhase(Phase::Leave);
                    return;
                }
                LogStep("end", s);
                NextStep();
                return;
            }

            case Phase::QSaveWait:
            {
                if (s.runState != Hooks::kBzrRunStateStarted || s.simLoop == 0)
                {
                    char msg[96];
                    std::snprintf(msg, sizeof(msg), "qsave: mission failed: run state %d", s.runState);
                    Fail(msg, s);
                    return;
                }
                std::filesystem::file_time_type written{};
                if (QuickSaveWriteTime(written) && (!g_QuickSaveHadFile || written > g_QuickSaveBaseline))
                {
                    g_ReadyMs = NowMs();
                    LogStep("saved", s);
                    SetPhase(Phase::Hold);
                }
                else if (PhaseTimedOut(kQuickSaveTimeoutMs))
                {
                    Fail("qsave: no quick.sav written", s);
                }
                return;
            }

            case Phase::QLoadWaitStop:
                // QuickLoad sets shell state 8 (quicksave.cpp), which ends the
                // sim loop before the save loads.
                if (!MissionLive(s))
                    SetPhase(Phase::QLoadWaitReady);
                else if (PhaseTimedOut(kQuickLoadStopTimeoutMs))
                    Fail("qload: mission did not stop (QuickLoad refused?)", s);
                return;

            case Phase::QLoadWaitReady:
                // As WaitReady, but the run state is the load state (8) rather
                // than STARTED until the save has loaded.
                if (MissionLive(s))
                {
                    g_ReadyMs = NowMs();
                    LogStep("reloaded", s);
                    SetPhase(Phase::Hold);
                }
                else if (AtMainMenu(s))
                {
                    Fail("qload: fell back to the main menu", s);
                }
                else if (PhaseTimedOut(kLoadTimeoutMs))
                {
                    Fail("qload: sim loop not running after the load timeout", s);
                }
                return;

            case Phase::MpWaitMenu:
                if (MenuSettled(s))
                {
                    const auto before = LanSession::Status();
                    if (before.state != LanSession::HostState::Stopped && before.state != LanSession::HostState::Failed)
                        return Fail("mp_host:host-start a LAN host is already running", s);
                    if (!LanSession::StartHost(GameRoot(), true))
                        return Fail("mp_host:host-start StartHost refused", s);
                    g_MpHostStarted = true;
                    LogStep("host-starting", s);
                    SetPhase(Phase::MpWaitHost);
                }
                else if (PhaseTimedOut(kMenuTimeoutMs))
                {
                    Fail("mp_host:menu main menu not reached", s);
                }
                return;

            case Phase::MpWaitHost:
            {
                PumpLan();
                const auto status = LanSession::Status();
                if (status.state == LanSession::HostState::Running)
                {
                    std::string note;
                    bool recycled = false;
                    if (!SelectLanHost(status.hostAddress, note, recycled))
                    {
                        LogShimA(LogLevel::Error, kComponent, "[MODESTRESS] mp_host select refused: %s", note.c_str());
                        return Fail("mp_host:select the LAN host was not accepted as the server", s);
                    }
                    if (!recycled && NetworkReady() > 0)
                        return Fail("mp_host:select network is up on another server and no socket was recycled", s);
                    g_MpAwaitDrop = recycled;
                    char extra[96];
                    std::snprintf(extra, sizeof(extra), "host=%s recycled=%d", status.hostAddress.c_str(),
                                  recycled ? 1 : 0);
                    LogStep("host-running", s, extra);
                    SetPhase(Phase::MpWaitNetwork);
                }
                else if (status.state == LanSession::HostState::Failed || status.state == LanSession::HostState::Stopped)
                {
                    LogShimA(LogLevel::Error, kComponent, "[MODESTRESS] mp_host host: %s", status.hostMessage.c_str());
                    Fail("mp_host:host-start the LAN host did not start", s);
                }
                else if (PhaseTimedOut(kMpHostStartTimeoutMs))
                {
                    Fail("mp_host:host-start the LAN host is not running after 30 s", s);
                }
                return;
            }

            case Phase::MpWaitNetwork:
            {
                PumpLan();
                if (!AtMainMenu(s))
                    return Fail("mp_host:network left the main menu unexpectedly", s);
                const int ready = NetworkReady();
                if (g_MpAwaitDrop && (ready == 0 || NowMs() - g_PhaseStartMs >= kMpDropGraceMs))
                    g_MpAwaitDrop = false;
                if (!g_MpAwaitDrop && ready > 0)
                {
                    if (!CallClickMultiPlayer(s.screen))
                        return Fail("mp_host:lobby stock Click_MultiPlayer unavailable (pre-lobby click hook)", s);
                    LogStep("multiplayer-clicked", s);
                    g_MpSinceMs = 0;
                    SetPhase(Phase::MpWaitLobby);
                }
                else if (PhaseTimedOut(kMpNetworkTimeoutMs))
                {
                    char reason[96];
                    std::snprintf(reason, sizeof(reason), "mp_host:network isNetworkInit=%d after 60 s", ready);
                    Fail(reason, s);
                }
                return;
            }

            case Phase::MpWaitLobby:
            {
                PumpLan();
                uint8_t* lobby = LiveSlotScreen(g_LobbySlotAddr, s);
                const int state = lobby ? LobbyState(lobby) : -1;
                if (lobby && state == static_cast<int>(kLobbyStateInRoom))
                {
                    const uint64_t now = NowMs();
                    if (!g_MpSinceMs)
                        g_MpSinceMs = now;
                    if (now - g_MpSinceMs < kMpScreenSettleMs)
                        return;
                    const int sent = CallLobbyCreate(lobby);
                    if (sent == 2)
                        return Fail("mp_host:create lobby create faulted", s);
                    if (sent == 0)
                    {
                        LogStep("create-sent", s);
                        g_MpSinceMs = 0;
                        SetPhase(Phase::MpWaitRoom);
                    }
                    return;
                }
                g_MpSinceMs = 0;
                if (PhaseTimedOut(kMpScreenTimeoutMs))
                {
                    char reason[96];
                    std::snprintf(reason, sizeof(reason), "mp_host:lobby lobby screen=%d state=%d after 60 s",
                                  lobby ? 1 : 0, state);
                    Fail(reason, s);
                }
                return;
            }

            case Phase::MpWaitRoom:
            {
                PumpLan();
                if (!LiveSlotScreen(g_RoomSlotAddr, s))
                {
                    g_MpSinceMs = 0;
                    if (PhaseTimedOut(kMpScreenTimeoutMs))
                        Fail("mp_host:create the game room did not open after 60 s", s);
                    return;
                }
                const uint64_t now = NowMs();
                if (!g_MpSinceMs)
                    g_MpSinceMs = now;
                if (now - g_MpSinceMs < kMpScreenSettleMs)
                    return;
                // Each attempt re-runs the room's map-list refresh, so retry
                // at the navigation interval, not every frame.
                if (g_MpLastNavMs && now - g_MpLastNavMs < kMpNavIntervalMs)
                    return;
                g_MpLastNavMs = now;
                const Step& step = g_Steps[g_Index];
                char selected[260] = {};
                if (!Hooks::SelectCreateScreenMapByFile(step.arg.c_str(), selected, sizeof(selected)) ||
                    _stricmp(selected, step.arg.c_str()) != 0)
                {
                    if (now - g_MpSinceMs >= kMpScreenSettleMs + kMpMapTimeoutMs)
                    {
                        LogShimA(LogLevel::Error, kComponent, "[MODESTRESS] mp_host map wanted=%s selected=%s",
                                 step.arg.c_str(), selected[0] ? selected : "-");
                        Fail("mp_host:map the map could not be selected in the game room", s);
                    }
                    return;
                }
                g_MpMapSelected = true;
                char extra[300];
                std::snprintf(extra, sizeof(extra), "map=%s", selected);
                LogStep("map-selected", s, extra);
                if (!CallButton(g_RoomLaunchAddr))
                    return Fail("mp_host:launch room launch button faulted", s);
                LogStep("launch-pressed", s);
                SetPhase(Phase::MpWaitLaunch);
                return;
            }

            case Phase::MpWaitLaunch:
                PumpLan();
                if (s.runState == Hooks::kBzrRunStateStarted)
                {
                    LogStep("launched", s);
                    SetPhase(Phase::WaitReady);
                }
                else if (PhaseTimedOut(kMpLaunchTimeoutMs))
                {
                    Fail("mp_host:launch the game did not start 60 s after the launch button (CanLaunchGame)", s);
                }
                return;

            case Phase::UiWaitMenu:
            case Phase::UiWaitScreen:
            case Phase::UiProbe:
            case Phase::UiWaitEffect:
            case Phase::UiCloseWait:
                if (NowMs() - g_UiStepStartMs >= static_cast<uint64_t>(g_Steps[g_Index].seconds) * 1000)
                {
                    const bool probing = g_UiControl < g_UiScreen->count &&
                                         (g_Phase == Phase::UiProbe || g_Phase == Phase::UiWaitEffect);
                    return UiFail(probing ? g_UiScreen->controls[g_UiControl].label : "-", "timeout", s);
                }
                switch (g_Phase)
                {
                case Phase::UiWaitMenu:
                    if (MenuSettled(s))
                    {
                        if (!VtableIsSeh(s.wrapper, kWrapperRtti))
                            return UiFail("-", "wrapper", s);
                        const char* why = nullptr;
                        g_UiOpened = g_UiScreen->open(why);
                        if (!g_UiOpened)
                        {
                            LogShimA(LogLevel::Error, kComponent, "[MODESTRESS] ui %s cannot open: %s",
                                     g_UiScreen->id, why ? why : "-");
                            return UiFail("-", "open", s);
                        }
                        if (!ShellScreens::RequestScreen(s.screen, g_UiOpened))
                            return UiFail("-", "open", s);
                        char extra[48];
                        std::snprintf(extra, sizeof(extra), "requested=0x%X", g_UiOpened);
                        LogStep("opening", s, extra);
                        g_UiWant = g_UiOpened;
                        g_UiSinceMs = 0;
                        SetPhase(Phase::UiWaitScreen);
                    }
                    else if (PhaseTimedOut(kMenuTimeoutMs))
                    {
                        UiFail("-", "menu", s);
                    }
                    return;
                case Phase::UiWaitScreen:
                    if (UiScreenSettled(s))
                    {
                        LogStep("ready", s);
                        g_UiLastTryMs = 0;
                        SetPhase(Phase::UiProbe);
                    }
                    else if (PhaseTimedOut(kUiScreenTimeoutMs))
                    {
                        UiFail("-", "open", s);
                    }
                    return;
                case Phase::UiProbe:
                    return UiProbeTick(s);
                case Phase::UiWaitEffect:
                    return UiWaitEffectTick(s);
                default:  // UiCloseWait
                    if (MenuSettled(s))
                    {
                        LogStep("end", s);
                        NextStep();
                    }
                    else if (!AtMainMenu(s) && s.screen && s.screenOwnedByWrapper && g_UiBacks < kUiCloseBacks &&
                             PhaseTimedOut(kUiCloseRetryMs))
                    {
                        // A screen between the opened one and the menu: Back again.
                        ++g_UiBacks;
                        if (!ShellScreens::Back(s.screen))
                            return UiFail("-", "close", s);
                        LogStep("closing", s);
                        SetPhase(Phase::UiCloseWait);
                    }
                    return;
                }

            case Phase::ShellWaitMenu:
                if (MenuSettled(s))
                {
                    LogStep("ready", s);
                    SetPhase(Phase::ShellHold);
                }
                else if (PhaseTimedOut(kMenuTimeoutMs))
                {
                    Fail("shell: main menu not reached", s);
                }
                return;

            case Phase::ShellHold:
                if (!AtMainMenu(s))
                    return Fail("shell: left the main menu unexpectedly", s);
                if (PhaseTimedOut(static_cast<uint64_t>(g_Steps[g_Index].seconds) * 1000))
                {
                    LogStep("end", s);
                    NextStep();
                }
                return;

            case Phase::LaunchWaitMenu:
                if (MenuSettled(s))
                    Launch(g_Steps[g_Index], s);
                else if (PhaseTimedOut(kMenuTimeoutMs))
                    Fail("launch: main menu not reached", s);
                return;

            case Phase::WaitReady:
                if (s.runState == Hooks::kBzrRunStateStarted && s.simLoop == 1)
                {
                    g_ReadyMs = NowMs();
                    LogStep("ready", s);
                    SetPhase(Phase::Hold);
                }
                else if (s.runState != Hooks::kBzrRunStateStarted && s.runState != Hooks::kBzrRunStateUnknown)
                {
                    Fail("load: run state left STARTED before the sim loop ran", s);
                }
                else if (PhaseTimedOut(kLoadTimeoutMs))
                {
                    Fail("load: sim loop not running after the load timeout", s);
                }
                return;

            case Phase::Hold:
                if (s.runState != Hooks::kBzrRunStateStarted || s.simLoop == 0)
                {
                    const StepKind kind = g_Steps[g_Index].kind;
                    const bool isGameplayStep = kind == StepKind::Mission || kind == StepKind::InstantAction ||
                                                kind == StepKind::QuickSave || kind == StepKind::QuickLoad;
                    if (isGameplayStep && g_EarlyEndHoldMs == 0)
                    {
                        char msg[96];
                        std::snprintf(msg, sizeof(msg), "mission failed: run state %d", s.runState);
                        Fail(msg, s);
                        return;
                    }
                    if (!g_EarlyEndMs)
                    {
                        g_EarlyEndMs = NowMs();
                        LogStep("early-end", s);
                    }
                    if (NowMs() - g_EarlyEndMs >= g_EarlyEndHoldMs)
                    {
                        g_EarlyEndMs = 0;
                        SetPhase(Phase::Leave);
                    }
                    return;
                }
                if (NowMs() - g_ReadyMs >= static_cast<uint64_t>(g_Steps[g_Index].seconds) * 1000)
                {
                    // A following qsave/qload/display runs in this mission: no leave.
                    if (NextContinuesMission())
                    {
                        LogStep("end", s);
                        NextStep();
                    }
                    else
                    {
                        SetPhase(Phase::Leave);
                    }
                }
                return;

            case Phase::Leave:
                if (AtMainMenu(s))
                {
                    // An ended mission can fall straight back to the menu.
                    g_MenuSinceMs = 0;
                    SetPhase(Phase::LeaveWaitMenu);
                    return;
                }
                if (TryLeave(s))
                {
                    if (g_Phase == Phase::Failed)
                        return;
                    g_MenuSinceMs = 0;
                    SetPhase(Phase::LeaveWaitMenu);
                }
                else if (PhaseTimedOut(kMenuTimeoutMs))
                {
                    Fail("leave: no screen or mission to leave", s);
                }
                return;

            case Phase::LeaveWaitMenu:
                if (g_Steps[g_Index].kind == StepKind::MpHost)
                    PumpLan();
                if (MenuSettled(s))
                {
                    if (g_Steps[g_Index].kind == StepKind::MpHost)
                        StopMpHost();
                    LogStep("end", s);
                    NextStep();
                }
                else if (g_Steps[g_Index].kind == StepKind::MpHost && s.runState != Hooks::kBzrRunStateStarted &&
                         NowMs() - g_MpLastNavMs >= kMpNavIntervalMs &&
                         (LiveSlotScreen(g_RoomSlotAddr, s) || LiveSlotScreen(g_LobbySlotAddr, s)))
                {
                    // A hosted game ends in the game room or the lobby; leave
                    // them with their Back buttons, as a player does.
                    g_MpLastNavMs = NowMs();
                    const bool room = LiveSlotScreen(g_RoomSlotAddr, s) != nullptr;
                    if (!CallButton(room ? g_RoomBackAddr : g_LobbyBackAddr))
                        return Fail(room ? "mp_host:leave room Back faulted" : "mp_host:leave lobby Back faulted", s);
                    LogStep(room ? "room-back" : "lobby-back", s);
                }
                else if (s.runState != kRunStateQuit && s.screenType != 0 &&
                         s.screenType != kScreenTypeMainMenu && s.screenOwnedByWrapper &&
                         NowMs() - g_PhaseStartMs > 5000)
                {
                    // A result screen raised after the leave request: dismiss it too.
                    if (TryLeave(s) && g_Phase != Phase::Failed)
                        SetPhase(Phase::LeaveWaitMenu);
                }
                else if (PhaseTimedOut(kMenuTimeoutMs))
                {
                    Fail("leave: main menu not reached", s);
                }
                return;

            case Phase::ExitWaitMenu:
                if (MenuSettled(s))
                {
                    LogShimA(LogLevel::Info, kComponent,
                             "[MODESTRESS] exit requested through the main screen exit button");
                    SetPhase(Phase::Finished);
                    if (!CallExit(s.screen))
                        Fail("exit: engine call faulted", s);
                }
                else if (PhaseTimedOut(kMenuTimeoutMs))
                {
                    Fail("exit: main menu not reached", s);
                }
                return;

            case Phase::Finished:
            case Phase::Failed:
                return;
            }
        }

        // Ogre::FrameListener, laid out to its 1.10 vtable: frameStarted,
        // frameRenderingQueued, frameEnded, virtual destructor. The driver
        // acts in frameEnded, after the frame's rendering, from the same
        // thread and point the stock UI loop reaches its button handlers.
        class ModeStressFrameListener
        {
        public:
            virtual bool frameStarted(const void*) { return true; }
            virtual bool frameRenderingQueued(const void*) { return true; }
            virtual bool frameEnded(const void*)
            {
                if (!g_Shutdown.load(std::memory_order_relaxed) && g_Phase != Phase::Finished &&
                    g_Phase != Phase::Failed)
                    Tick();
                return true;
            }
            virtual ~ModeStressFrameListener() = default;
        };
        ModeStressFrameListener g_FrameListener;

        bool ReadPlanFile(const char* path, std::string& out)
        {
            FILE* file = nullptr;
            if (fopen_s(&file, path, "rb") != 0 || !file)
                return false;
            char buffer[4096];
            size_t n = 0;
            while ((n = std::fread(buffer, 1, sizeof(buffer), file)) > 0)
            {
                out.append(buffer, n);
                if (out.size() > 65536)
                {
                    std::fclose(file);
                    return false;
                }
            }
            std::fclose(file);
            return true;
        }
    }

    void InitializeModeStressDriver()
    {
        char path[MAX_PATH] = {};
        const DWORD n = GetEnvironmentVariableA("OPENSHIM_MODE_STRESS_PLAN", path, MAX_PATH);
        if (n == 0)
            return;
        char hold[16] = {};
        if (GetEnvironmentVariableA("OPENSHIM_MODE_STRESS_EARLY_END_HOLD_MS", hold, sizeof(hold)))
        {
            const unsigned long ms = std::strtoul(hold, nullptr, 10);
            g_EarlyEndHoldMs = ms > 60000ul ? 60000ul : ms;
        }
        if (n >= MAX_PATH)
        {
            LogShimA(LogLevel::Error, kComponent, "[MODESTRESS] FAIL plan path too long");
            return;
        }
        std::string text;
        if (!ReadPlanFile(path, text))
        {
            LogShimA(LogLevel::Error, kComponent, "[MODESTRESS] FAIL plan file unreadable or over 64 KB: %s", path);
            return;
        }
        const ParseResult parsed = ParsePlan(text);
        if (!parsed.ok)
        {
            LogShimA(LogLevel::Error, kComponent, "[MODESTRESS] FAIL plan line %d: %s", parsed.errorLine,
                     parsed.error.c_str());
            return;
        }
        if (!BindRows())
        {
            LogShimA(LogLevel::Error, kComponent,
                     "[MODESTRESS] FAIL engine rows did not bind (not the exact GOG 2.2.301 build?)");
            return;
        }
        bool hasMpHost = false;
        bool hasUi = false;
        for (const Step& step : parsed.plan.steps)
        {
            hasMpHost = hasMpHost || step.kind == StepKind::MpHost;
            if (step.kind != StepKind::Ui)
                continue;
            hasUi = true;
            const UiScreen* screen = FindUiScreen(step.arg);
            if (!screen)
            {
                LogShimA(LogLevel::Error, kComponent, "[MODESTRESS] FAIL plan line %d: unknown ui screen %s",
                         step.line, step.arg.c_str());
                return;
            }
            if (screen->count == 0 || screen->count > kUiMaxControls)
            {
                LogShimA(LogLevel::Error, kComponent,
                         "[MODESTRESS] FAIL plan line %d: ui screen %s registers %u controls (need 1 to %u)",
                         step.line, step.arg.c_str(), static_cast<unsigned>(screen->count),
                         static_cast<unsigned>(kUiMaxControls));
                return;
            }
        }
        if (hasUi)
        {
            g_UiRowsBound = BindUiRows();
            if (!g_UiRowsBound)
                LogShimA(LogLevel::Error, kComponent,
                         "[MODESTRESS] ui engine rows did not bind; ui steps will fail");
        }
        if (hasMpHost)
        {
            g_MpRowsBound = BindMpRows();
            if (!g_MpRowsBound)
                LogShimA(LogLevel::Error, kComponent,
                         "[MODESTRESS] mp_host engine rows did not bind; mp_host steps will fail");
        }
        for (uint32_t pass = 0; pass < parsed.plan.loops; ++pass)
            g_Steps.insert(g_Steps.end(), parsed.plan.steps.begin(), parsed.plan.steps.end());
        SetPhase(Phase::WaitStartupMenu);
        g_Enabled.store(true, std::memory_order_release);
        LogShimA(LogLevel::Info, kComponent, "[MODESTRESS] plan loaded path=%s steps=%u loops=%u total=%u", path,
                 static_cast<unsigned>(parsed.plan.steps.size()), parsed.plan.loops,
                 static_cast<unsigned>(g_Steps.size()));
    }

    void ModeStressRenderTick()
    {
        if (g_ListenerInstalled || !g_Enabled.load(std::memory_order_acquire) ||
            g_Shutdown.load(std::memory_order_acquire))
            return;
        const auto rootGet = Hooks::ResolveOgreProc<FnRootGet>("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ");
        const auto addListener = Hooks::ResolveOgreProc<FnRootAddFrameListener>(
            "?addFrameListener@Root@Ogre@@QAEXPAVFrameListener@2@@Z");
        void* root = nullptr;
        if (rootGet && addListener)
        {
            try
            {
                root = rootGet();
            }
            catch (...)
            {
                root = nullptr;
            }
        }
        if (!root)
        {
            if (!g_ListenerWarned)
                LogShimA(LogLevel::Info, kComponent, "[MODESTRESS] Ogre Root not ready; frame listener will retry");
            g_ListenerWarned = true;
            return;
        }
        g_ListenerInstalled = true;
        // The startup timeout counts from the first frame, not from DLL load.
        SetPhase(Phase::WaitStartupMenu);
        addListener(root, &g_FrameListener);
        LogShimA(LogLevel::Info, kComponent, "[MODESTRESS] frame listener installed");
    }

    void ShutdownModeStressDriver()
    {
        if (g_Shutdown.exchange(true, std::memory_order_acq_rel))
            return;
        if (!g_Enabled.load(std::memory_order_acquire))
            return;
        if (g_Phase == Phase::Finished)
            LogShimA(LogLevel::Info, kComponent, "[MODESTRESS] shutdown after done");
        else if (g_Phase != Phase::Failed)
            LogShimA(LogLevel::Warn, kComponent, "[MODESTRESS] shutdown before the plan finished step=%u/%u",
                     static_cast<unsigned>(g_Index < g_Steps.size() ? g_Index + 1 : g_Steps.size()),
                     static_cast<unsigned>(g_Steps.size()));
    }

    bool LaunchMapFromShell(const char* bzn, std::string& why)
    {
        static int s_Bound = -1;  // -1 untried, 0 failed, 1 bound
        if (s_Bound < 0)
            s_Bound = BindRows() ? 1 : 0;
        if (!s_Bound)
            return why = "engine rows did not bind", false;
        if (const char* missing = MissingEngineFunction())
            return why = std::string("engine function missing: ") + missing, false;
        if (g_Enabled.load(std::memory_order_acquire))
            return why = "the mode stress driver is running", false;
        const Snapshot s = ReadSnapshot();
        if (!s.readable || s.runState == Hooks::kBzrRunStateStarted || s.simLoop != 0)
            return why = "a mission is running", false;
        if (!s.wrapper || !s.screen || !s.screenOwnedByWrapper)
            return why = "no shell screen is up", false;
        if (!bzn || !IaLaunch::WriteQueuedName(bzn))
            return why = "queued name write failed", false;
        if (!IaLaunch::SetCampaign("instant_action"))  // FUN_00789b00 sets this literal
            return why = "campaign set faulted", false;
        if (UiPerf::IsEnabled())
            UiPerf::NotifyShellRequest(kScreenRequestLoading);
        if (!IaLaunch::CallLaunch(s.wrapper))
            return why = "engine launch call faulted", false;
        LogShimA(LogLevel::Info, kComponent, "[MODESTRESS] shell launch of %s requested (screen type %u)", bzn,
                 s.screenType);
        return true;
    }
}
