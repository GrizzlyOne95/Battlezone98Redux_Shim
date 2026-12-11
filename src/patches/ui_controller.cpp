// ui_controller.cpp
// BZR Open Shim - Opt-in XInput controller navigation for shell, pause,
// lobby, and OpenShim native UI screens (#1229).
//
// Design:
// - Dynamically loads XInput (xinput1_4 -> xinput1_3 -> xinput9_1_0) at
//   runtime; zero hard import dependency, Proton/Wine compatible.
// - Runs on the main thread via Ogre::Root::addFrameListener (installed once
//   on the first shell/render tick, same seam as ModeStressRenderTick).
// - Strictly gated by context: UI navigation only while a shell/pause/
//   modal screen is up; in-mission controls only while a mission is live
//   (no shell screen). Both require the game window in the foreground and
//   yield the moment the context changes, releasing every synthetic input.
// - Hybrid UI navigation:
//     * Left stick drives a smooth virtual cursor (deadzone + response curve,
//       resolution-scaled).
//     * D-pad walks the live cUI_View tree and snaps focus/cursor to the best
//       spatial interactive widget, lighting up the game's native hover art.
//       On a slider, Left/Right instead slides the click point along the
//       track. Modal screens replace the current screen pointer, so focus
//       cannot escape behind them; inactive subtrees are pruned.
//     * A = left click/hold, B = Escape/Back, X = right click,
//       Y = focus the nearest text field (and raise the Steam on-screen
//       keyboard where Steamworks answers), LB/RB = Page Up/Down,
//       LT/RT & Right Stick = scroll wheel, Start = Enter,
//       View/Back = toggle the button legend notice.
// - In-mission controls (phase 2, [General] ControllerMission, default 0):
//   Redux reads mission keys through DirectInput/OIS, which window messages
//   do not reach, so the desired key/mouse state from
//   mission_controller_policy.h is synthesized with SendInput scancodes and
//   relative mouse moves against the stock default binds (input.map).
//   Left stick throttle/strafe (+turbo at full forward), right stick aims,
//   RT fire, LT weapon-cycle, A jump, B deploy, X special, Y link,
//   LB/RB zoom, D-pad target/beacon/track-yaw, Start pause, View center.
//   With Steam Input active, do not also bind the legacy gamepad template
//   to keyboard/mouse, or every input fires twice.
// - Config: [General] ControllerUi / ControllerMission (default 0, opt-in;
//   ReadOnNextUse so toggling in Options takes effect immediately).
//   Optional env overrides: OPENSHIM_CONTROLLER_UI=1 /
//   OPENSHIM_DISABLE_CONTROLLER_UI=1 (and the _MISSION variants).

#include "ui_controller.h"
#include "mission_controller_policy.h"
#include "ui_controller_policy.h"

#include "autosave_notice.h"
#include "hud_visibility.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "game_state.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "UiController";

        // Exact Win32 XINPUT_GAMEPAD / XINPUT_STATE ABI (avoids Xinput.lib linkage).
        struct XInputGamepadRaw
        {
            WORD wButtons;
            BYTE bLeftTrigger;
            BYTE bRightTrigger;
            SHORT sThumbLX;
            SHORT sThumbLY;
            SHORT sThumbRX;
            SHORT sThumbRY;
        };

        struct XInputStateRaw
        {
            DWORD dwPacketNumber;
            XInputGamepadRaw Gamepad;
        };
        static_assert(sizeof(XInputStateRaw) == 16, "XINPUT_STATE ABI mismatch");

        using FnXInputGetState = DWORD(WINAPI*)(DWORD dwUserIndex, XInputStateRaw* pState);
        using FnRootGet = void*(__cdecl*)();
        using FnRootAddFrameListener = void(__thiscall*)(void*, void*);
        using FnRootRemoveFrameListener = void(__thiscall*)(void*, void*);

        // Validated cUI_View / cUI_Button layout offsets (shared with
        // selectlist_wheel.cpp, bzr_options_ui.cpp, mode_stress_driver.cpp).
        constexpr uint32_t kViewRectOffset = 0x04;         // float[4]: x, y, w, h (screen px)
        constexpr uint32_t kViewChildBeginOffset = 0x12C;  // void**
        constexpr uint32_t kViewChildEndOffset = 0x130;    // void**
        constexpr int kMaxTreeDepth = 12;
        constexpr size_t kMaxCollectedWidgets = 256;

        // Runtime state (main thread except init/shutdown atomics).
        std::atomic<bool> g_Initialized{ false };
        std::atomic<bool> g_Shutdown{ false };
        bool g_ListenerInstalled = false;
        bool g_EngineRowsAttempted = false;
        bool g_XInputAttempted = false;
        HMODULE g_XInputModule = nullptr;
        FnXInputGetState g_XInputGetState = nullptr;

        uint32_t g_UiCurrentScreenAddr = 0;
        uint32_t g_UiButtonVtableAddr = 0;

        UiController::Config g_Config{};
        UiController::Processor g_Processor{};
        MissionController::Config g_MissionConfig{};
        MissionController::Processor g_MissionProcessor{};
        // What SendInput has actually sent for the mission processor, so
        // each frame only emits the diff (downs for newly held keys,
        // ups the moment a key/mouse button is desired released).
        uint32_t g_MissionSentKeys = 0;
        bool g_MissionSentLeftMouse = false;
        bool g_MissionSentRightMouse = false;
        // Taps are held down for a short dwell before the up is sent: with
        // a zero-dwell pulse, a state-polling input path can miss the tap
        // entirely between polls.
        uint32_t g_PendingTapKeys = 0;
        bool g_PendingTapMiddle = false;
        bool g_PendingTapEscape = false;
        bool g_TapPending = false;
        ULONGLONG g_PendingTapReleaseMs = 0;
        // Context-entry edge seeding + mission-gate confirmation.
        bool g_UiContextWasActive = false;
        bool g_MissionContextWasActive = false;
        int g_MissionGateFrames = 0;
        bool g_LegendVisible = false;
        ULONGLONG g_LegendLastShownMs = 0;
        bool g_SteamTextInputAttempted = false;
        bool g_LoggedMissionActive = false;
        int g_ActiveSlot = -1;
        ULONGLONG g_LastSlotScanMs = 0;
        ULONGLONG g_LastConfigRefreshMs = 0;
        LARGE_INTEGER g_QpcFreq{};
        LARGE_INTEGER g_LastFrameQpc{};
        bool g_HasLastFrameQpc = false;

        bool g_HasLastClientCursor = false;
        int g_LastClientCursorX = 0;
        int g_LastClientCursorY = 0;
        bool g_LoggedControllerActive = false;

        // Small vtable classification cache so D-pad tree walks do not call
        // RTTI matching repeatedly.
        struct VtableCacheEntry
        {
            uintptr_t vtable = 0;
            UiController::WidgetKind kind = UiController::WidgetKind::Other;
            bool interactive = false;
        };
        constexpr size_t kVtableCacheCap = 32;
        VtableCacheEntry g_VtableCache[kVtableCacheCap]{};
        size_t g_VtableCacheCount = 0;

        // Returns true when the vtable is an interactive widget; outKind
        // carries the coarse flavour for kind-specific behaviour.
        bool ClassifyVtable(uintptr_t vtable, UiController::WidgetKind& outKind)
        {
            outKind = UiController::WidgetKind::Other;
            if (!vtable)
                return false;
            if (g_UiButtonVtableAddr && vtable == static_cast<uintptr_t>(g_UiButtonVtableAddr))
                return true;

            for (size_t i = 0; i < g_VtableCacheCount; ++i)
            {
                if (g_VtableCache[i].vtable == vtable)
                {
                    outKind = g_VtableCache[i].kind;
                    return g_VtableCache[i].interactive;
                }
            }

            using Kind = UiController::WidgetKind;
            Kind kind = Kind::Other;
            if (Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_Slider@@"))
                kind = Kind::Slider;
            else if (Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_Editbox@@") ||
                     Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_EditBox@@") ||
                     Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_TextBox@@"))
                kind = Kind::Editbox;
            else if (Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_ComboBox@@"))
                kind = Kind::ComboBox;

            const bool interactive = kind != Kind::Other ||
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_Button@@") ||
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_Checkbox@@") ||
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_CheckBox@@");

            if (g_VtableCacheCount < kVtableCacheCap)
                g_VtableCache[g_VtableCacheCount++] = { vtable, kind, interactive };
            outKind = kind;
            return interactive;
        }

        bool TryReadConfigInt(const char* section, const char* key, int& out)
        {
            std::string raw;
            if (!TryGetUserConfigString(section, key, raw) || raw.empty())
                return false;
            char* end = nullptr;
            const long v = std::strtol(raw.c_str(), &end, 10);
            if (!end || end == raw.c_str())
                return false;
            out = static_cast<int>(v);
            return true;
        }

        void RefreshConfig()
        {
            UiController::Config next{};
            if (EnvFlagEnabled("OPENSHIM_DISABLE_CONTROLLER_UI"))
            {
                next.enabled = false;
            }
            else if (EnvFlagEnabled("OPENSHIM_CONTROLLER_UI"))
            {
                next.enabled = true;
            }
            else
            {
                bool enabled = false;
                if (TryGetUserConfigBool("General", "ControllerUi", enabled))
                    next.enabled = enabled;
            }

            int speed = 900;
            if (TryReadConfigInt("General", "ControllerUiCursorSpeed", speed))
                next.cursorSpeedPxPerSec = UiController::ClampCursorSpeed(static_cast<float>(speed));

            int deadzonePct = 20;
            if (TryReadConfigInt("General", "ControllerUiDeadzone", deadzonePct))
                next.deadzone = UiController::ClampDeadzone(static_cast<float>(deadzonePct) * 0.01f);

            // D-pad focus stepping (default on; absent key leaves it on).
            next.dpadFocusEnabled = true;
            TryGetUserConfigBool("General", "ControllerUiDpadFocus", next.dpadFocusEnabled);

            g_Config = next;

            MissionController::Config mission{};
            mission.deadzone = next.deadzone;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_CONTROLLER_MISSION"))
            {
                mission.enabled = false;
            }
            else if (EnvFlagEnabled("OPENSHIM_CONTROLLER_MISSION"))
            {
                mission.enabled = true;
            }
            else
            {
                bool enabled = false;
                if (TryGetUserConfigBool("General", "ControllerMission", enabled))
                    mission.enabled = enabled;
            }
            g_MissionConfig = mission;
        }

        void EnsureXInputLoaded()
        {
            if (g_XInputAttempted)
                return;
            g_XInputAttempted = true;

            static const char* const kCandidates[] = {
                "xinput1_4.dll",
                "xinput1_3.dll",
                "xinput9_1_0.dll",
            };
            for (const char* dll : kCandidates)
            {
                HMODULE mod = LoadLibraryA(dll);
                if (!mod)
                    continue;
                auto fn = reinterpret_cast<FnXInputGetState>(GetProcAddress(mod, "XInputGetState"));
                if (fn)
                {
                    g_XInputModule = mod;
                    g_XInputGetState = fn;
                    LogShimA(LogLevel::Info, kComponent, "[UiController] loaded XInput from %s", dll);
                    return;
                }
                FreeLibrary(mod);
            }
            LogShimA(LogLevel::Warn, kComponent,
                     "[UiController] no XInput DLL available; UI controller support inactive");
        }

        void EnsureEngineRowsBound()
        {
            if (g_EngineRowsAttempted)
                return;
            g_EngineRowsAttempted = true;

            const HookEngine::EngineRow screenRow[] = {
                { "UiPerfShellWrapperGlobal", &g_UiCurrentScreenAddr },
            };
            HookEngine::BindEngineRows("UiController screen", screenRow);

            const HookEngine::EngineRow buttonRow[] = {
                { "UiButtonVtable", &g_UiButtonVtableAddr },
            };
            HookEngine::BindEngineRows("UiController button vtable", buttonRow);
        }

        bool PollGamepad(UiController::GamepadSnapshot& out, ULONGLONG nowMs)
        {
            out = UiController::GamepadSnapshot{};
            if (!g_XInputGetState)
                return false;

            XInputStateRaw state{};
            if (g_ActiveSlot >= 0 && g_ActiveSlot < 4)
            {
                if (g_XInputGetState(static_cast<DWORD>(g_ActiveSlot), &state) == ERROR_SUCCESS)
                {
                    out.connected = true;
                    out.buttons = state.Gamepad.wButtons;
                    out.leftX = state.Gamepad.sThumbLX;
                    out.leftY = state.Gamepad.sThumbLY;
                    out.rightX = state.Gamepad.sThumbRX;
                    out.rightY = state.Gamepad.sThumbRY;
                    out.leftTrigger = state.Gamepad.bLeftTrigger;
                    out.rightTrigger = state.Gamepad.bRightTrigger;
                    return true;
                }
                LogShimA(LogLevel::Info, kComponent, "[UiController] controller slot %d disconnected", g_ActiveSlot);
                g_ActiveSlot = -1;
            }

            // Throttle disconnected slot discovery so we do not incur Win32
            // XInput disconnected-port overhead every frame.
            if (nowMs - g_LastSlotScanMs < 500)
                return false;
            g_LastSlotScanMs = nowMs;

            for (int slot = 0; slot < 4; ++slot)
            {
                if (g_XInputGetState(static_cast<DWORD>(slot), &state) == ERROR_SUCCESS)
                {
                    g_ActiveSlot = slot;
                    out.connected = true;
                    out.buttons = state.Gamepad.wButtons;
                    out.leftX = state.Gamepad.sThumbLX;
                    out.leftY = state.Gamepad.sThumbLY;
                    out.rightX = state.Gamepad.sThumbRX;
                    out.rightY = state.Gamepad.sThumbRY;
                    out.leftTrigger = state.Gamepad.bLeftTrigger;
                    out.rightTrigger = state.Gamepad.bRightTrigger;
                    LogShimA(LogLevel::Info, kComponent, "[UiController] bound XInput controller slot %d", slot);
                    return true;
                }
            }
            return false;
        }

        HWND FindFocusedGameWindow()
        {
            if (EnvFlagEnabled("OPENSHIM_NEVER_ACTIVATE"))
                return nullptr;

            const HWND fg = GetForegroundWindow();
            if (!fg)
                return nullptr;

            DWORD fgPid = 0;
            GetWindowThreadProcessId(fg, &fgPid);
            if (fgPid != GetCurrentProcessId())
                return nullptr;

            const HWND root = GetAncestor(fg, GA_ROOTOWNER);
            if (IsIconic(root ? root : fg))
                return nullptr;
            return fg;
        }

        bool IsUiContextActive()
        {
            if (IsPauseMenuOpen())
                return true;
            const ShellUiState shell = ReadShellUiState();
            if (!shell.readable)
                return false;
            return shell.wrapperActive && shell.screenPresent &&
                   shell.screenType != kScreenTypeLoading;
        }

        // Live mission: no shell screen is up and we are not loading.
        // The pause menu counts as UI context, never mission context, and a
        // focused HUD text editor (multiplayer chat) owns the keyboard:
        // synthesized stick keys would otherwise type into it.
        bool IsMissionContextActive()
        {
            if (IsPauseMenuOpen())
                return false;
            if (HudVisibility::TextEditorFocused())
                return false;
            const ShellUiState shell = ReadShellUiState();
            if (!shell.readable)
                return false;
            return !shell.wrapperActive && !shell.screenPresent &&
                   shell.screenType != kScreenTypeLoading;
        }

        bool ReadViewNodeSeh(void* node, uint8_t& outActive, uintptr_t& outVtable,
                             float (&outRect)[4], void**& outBegin, void**& outEnd)
        {
            __try
            {
                const auto* bytes = static_cast<const uint8_t*>(node);
                outActive = bytes[kUiViewInputActiveOffset];
                outVtable = *reinterpret_cast<const uintptr_t*>(bytes);
                std::memcpy(outRect, bytes + kViewRectOffset, sizeof(outRect));
                outBegin = *reinterpret_cast<void***>(const_cast<uint8_t*>(bytes) + kViewChildBeginOffset);
                outEnd = *reinterpret_cast<void***>(const_cast<uint8_t*>(bytes) + kViewChildEndOffset);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void* ReadChildPtrSeh(void** slot)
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

        void CollectWidgetsRecursive(void* node, int depth, float viewW, float viewH,
                                     std::vector<UiController::WidgetRect>& out)
        {
            if (!node || depth > kMaxTreeDepth || out.size() >= kMaxCollectedWidgets)
                return;

            uint8_t active = 0;
            uintptr_t vtable = 0;
            float r[4] = {};
            void** begin = nullptr;
            void** end = nullptr;
            if (!ReadViewNodeSeh(node, active, vtable, r, begin, end))
                return;
            if (active == 0)
                return;

            UiController::WidgetKind kind = UiController::WidgetKind::Other;
            if (ClassifyVtable(vtable, kind))
            {
                const bool rectSane =
                    std::isfinite(r[0]) && std::isfinite(r[1]) &&
                    std::isfinite(r[2]) && std::isfinite(r[3]) &&
                    r[2] >= 8.0f && r[3] >= 8.0f &&
                    r[2] < viewW * 0.90f && r[3] < viewH * 0.90f &&
                    (r[0] + r[2]) > 0.0f && (r[1] + r[3]) > 0.0f &&
                    r[0] < viewW && r[1] < viewH;
                if (rectSane)
                    out.push_back(UiController::WidgetRect{ r[0], r[1], r[2], r[3], kind });
            }

            if (begin && end && end >= begin && (end - begin) <= 512)
            {
                for (void** it = begin; it != end && out.size() < kMaxCollectedWidgets; ++it)
                {
                    if (void* child = ReadChildPtrSeh(it))
                        CollectWidgetsRecursive(child, depth + 1, viewW, viewH, out);
                }
            }
        }

        void* ReadCurrentScreenSeh()
        {
            if (!g_UiCurrentScreenAddr)
                return nullptr;
            __try
            {
                return *reinterpret_cast<void* const*>(static_cast<uintptr_t>(g_UiCurrentScreenAddr));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        void WarpCursorToClient(HWND hwnd, int cx, int cy)
        {
            POINT pt{ cx, cy };
            if (ClientToScreen(hwnd, &pt))
                SetCursorPos(pt.x, pt.y);
            PostMessageA(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(cx, cy));
            g_LastClientCursorX = cx;
            g_LastClientCursorY = cy;
            g_HasLastClientCursor = true;
        }

        void PostKeyTap(HWND hwnd, WPARAM vk)
        {
            const UINT scan = MapVirtualKeyA(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
            const LPARAM downLp = static_cast<LPARAM>(1u | ((scan & 0xFFu) << 16));
            const LPARAM upLp = static_cast<LPARAM>(1u | ((scan & 0xFFu) << 16) | (1u << 30) | (1u << 31));
            PostMessageA(hwnd, WM_KEYDOWN, vk, downLp);
            PostMessageA(hwnd, WM_KEYUP, vk, upLp);
        }

        void DispatchReleases(HWND hwnd, const UiController::FrameOutput& out)
        {
            if (!hwnd)
                return;
            const int ix = static_cast<int>(std::lround(out.cursorX));
            const int iy = static_cast<int>(std::lround(out.cursorY));
            if (out.leftMouseUp)
                PostMessageA(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(ix, iy));
            if (out.rightMouseUp)
                PostMessageA(hwnd, WM_RBUTTONUP, 0, MAKELPARAM(ix, iy));
        }

        // ---- In-mission SendInput dispatch (phase 2) ----
        // Redux reads mission keys through DirectInput/OIS (input.map), so
        // window messages never reach the vehicle. SendInput scancodes are
        // seen by both the DirectInput keyboard and the WndProc path.
        struct MissionKeyBinding
        {
            uint32_t bit;
            WORD scancode;
            bool extended;
        };
        constexpr MissionKeyBinding kMissionKeys[] = {
            { MissionController::kKeyThrottleUp,    0x10, false }, // Q
            { MissionController::kKeyThrottleDown,  0x1F, false }, // S
            { MissionController::kKeyTurbo,         0x11, false }, // W
            { MissionController::kKeyStrafeLeft,    0x1E, false }, // A
            { MissionController::kKeyStrafeRight,   0x20, false }, // D
            { MissionController::kKeyJump,          0x12, false }, // E
            { MissionController::kKeyDeploy,        0x25, false }, // K
            { MissionController::kKeyLink,          0x26, false }, // L
            { MissionController::kKeyCloak,         0x22, false }, // G
            { MissionController::kKeyCenter,        0x2E, false }, // C
            { MissionController::kKeyFrontalTarget, 0x14, false }, // T
            { MissionController::kKeyBeacon,        0x19, false }, // P
            { MissionController::kKeyZoomIn,        0x4E, false }, // GreyPlus (numpad +, not an E0 key)
            { MissionController::kKeyZoomOut,       0x4A, false }, // GreyMinus (numpad -, not an E0 key)
            { MissionController::kKeyZoomReset,     0x52, true },  // GreyInsert
            { MissionController::kKeyTrackYawLeft,  0x4B, true },  // GreyLeft
            { MissionController::kKeyTrackYawRight, 0x4D, true },  // GreyRight
        };
        constexpr WORD kScancodeEscape = 0x01;

        // Returns true only when the OS accepted the input. Held-state
        // bookkeeping advances only on success, so a failed key/button-up
        // is retried next frame instead of leaving the game stuck.
        bool SendScancodeKey(WORD scancode, bool extended, bool down)
        {
            INPUT input{};
            input.type = INPUT_KEYBOARD;
            input.ki.wScan = scancode;
            input.ki.dwFlags = KEYEVENTF_SCANCODE |
                (extended ? KEYEVENTF_EXTENDEDKEY : 0u) |
                (down ? 0u : KEYEVENTF_KEYUP);
            return SendInput(1, &input, sizeof(input)) == 1;
        }

        bool SendMouseButtonInput(DWORD downFlag, DWORD upFlag, bool down)
        {
            INPUT input{};
            input.type = INPUT_MOUSE;
            input.mi.dwFlags = down ? downFlag : upFlag;
            return SendInput(1, &input, sizeof(input)) == 1;
        }

        void SendRelativeMouseMove(int dx, int dy)
        {
            if (dx == 0 && dy == 0)
                return;
            INPUT input{};
            input.type = INPUT_MOUSE;
            input.mi.dx = dx;
            input.mi.dy = dy;
            input.mi.dwFlags = MOUSEEVENTF_MOVE;
            SendInput(1, &input, sizeof(input));
        }

        void FlushPendingTaps()
        {
            if (!g_TapPending)
                return;
            for (const MissionKeyBinding& binding : kMissionKeys)
            {
                if (g_PendingTapKeys & binding.bit)
                    SendScancodeKey(binding.scancode, binding.extended, false);
            }
            if (g_PendingTapMiddle)
                SendMouseButtonInput(MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, false);
            if (g_PendingTapEscape)
                SendScancodeKey(kScancodeEscape, false, false);
            g_PendingTapKeys = 0;
            g_PendingTapMiddle = false;
            g_PendingTapEscape = false;
            g_TapPending = false;
        }

        // Sends tap downs (held for >=20 ms before their ups, so a polling
        // input path cannot miss them) and held-state diffs against what
        // was sent. An all-clear output therefore releases everything held.
        void DispatchMission(const MissionController::FrameOutput& out, ULONGLONG nowMs)
        {
            if (g_TapPending && nowMs >= g_PendingTapReleaseMs)
                FlushPendingTaps();

            bool anyTapDown = false;
            for (const MissionKeyBinding& binding : kMissionKeys)
            {
                if ((out.tapKeys & binding.bit) && SendScancodeKey(binding.scancode, binding.extended, true))
                {
                    g_PendingTapKeys |= binding.bit;
                    anyTapDown = true;
                }
            }
            if (out.middleTap &&
                SendMouseButtonInput(MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, true))
            {
                g_PendingTapMiddle = true;
                anyTapDown = true;
            }
            if (out.escapeTap && SendScancodeKey(kScancodeEscape, false, true))
            {
                g_PendingTapEscape = true;
                anyTapDown = true;
            }
            if (anyTapDown)
            {
                g_TapPending = true;
                const ULONGLONG releaseAt = nowMs + 20;
                if (releaseAt > g_PendingTapReleaseMs)
                    g_PendingTapReleaseMs = releaseAt;
            }

            const uint32_t newlyHeld = out.heldKeys & ~g_MissionSentKeys;
            const uint32_t released = g_MissionSentKeys & ~out.heldKeys;
            uint32_t nextSent = g_MissionSentKeys;
            for (const MissionKeyBinding& binding : kMissionKeys)
            {
                if ((newlyHeld & binding.bit) && SendScancodeKey(binding.scancode, binding.extended, true))
                    nextSent |= binding.bit;
                if ((released & binding.bit) && SendScancodeKey(binding.scancode, binding.extended, false))
                    nextSent &= ~binding.bit;
            }
            g_MissionSentKeys = nextSent;

            if (out.mouseLeftHeld != g_MissionSentLeftMouse &&
                SendMouseButtonInput(MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, out.mouseLeftHeld))
                g_MissionSentLeftMouse = out.mouseLeftHeld;
            if (out.mouseRightHeld != g_MissionSentRightMouse &&
                SendMouseButtonInput(MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, out.mouseRightHeld))
                g_MissionSentRightMouse = out.mouseRightHeld;

            SendRelativeMouseMove(out.mouseDx, out.mouseDy);
        }

        void ReleaseMissionInputs(ULONGLONG nowMs)
        {
            // Leaving the context releases taps immediately (no dwell) so
            // nothing stays down across a screen change.
            FlushPendingTaps();
            MissionController::FrameOutput empty{};
            g_MissionProcessor.Reset(empty);
            DispatchMission(empty, nowMs);
        }

        // ---- Steam on-screen keyboard for focused text fields ----
        // The shipped flat export takes the ISteamUtils* as its first
        // argument: SteamAPI_ISteamUtils_ShowGamepadTextInput(self, mode,
        // lineMode, description, charMax, existingText). The interface is
        // resolved the same way steam_public_listing.cpp resolves it
        // (SteamClient + SteamUtils008); on the GOG stub the client stays
        // null and this simply never fires. Best-effort: the game does not
        // poll GetEnteredGamepadTextInput, so typed text only lands in the
        // field when Steam Input forwards it as keyboard input. The whole
        // resolve+call runs under SEH and disables itself on any fault.
        using FnSteamHandle = int(__cdecl*)();
        using FnSteamClientPtr = void*(__cdecl*)();
        using FnGetSteamUtils = void*(__cdecl*)(void*, int, const char*);
        using FnShowGamepadTextInput = bool(__cdecl*)(void*, int, int, const char*, uint32_t, const char*);

        void* g_SteamUtilsPtr = nullptr;
        FnShowGamepadTextInput g_ShowGamepadTextInput = nullptr;
        bool g_SteamTextInputResolved = false;
        bool g_SteamTextInputBroken = false;

        bool TryShowSteamTextInput()
        {
            if (g_SteamTextInputBroken)
                return false;
            __try
            {
                if (!g_SteamTextInputResolved)
                {
                    HMODULE steam = GetModuleHandleA("steam_api.dll");
                    if (!steam)
                        return false;
                    const auto getUser = reinterpret_cast<FnSteamHandle>(GetProcAddress(steam, "SteamAPI_GetHSteamUser"));
                    const auto getPipe = reinterpret_cast<FnSteamHandle>(GetProcAddress(steam, "SteamAPI_GetHSteamPipe"));
                    const auto steamClient = reinterpret_cast<FnSteamClientPtr>(GetProcAddress(steam, "SteamClient"));
                    const auto getUtils = reinterpret_cast<FnGetSteamUtils>(GetProcAddress(steam, "SteamAPI_ISteamClient_GetISteamUtils"));
                    const auto showText = reinterpret_cast<FnShowGamepadTextInput>(GetProcAddress(steam, "SteamAPI_ISteamUtils_ShowGamepadTextInput"));
                    if (!getUser || !getPipe || !steamClient || !getUtils || !showText)
                        return false;
                    const int user = getUser();
                    const int pipe = getPipe();
                    void* client = (user && pipe) ? steamClient() : nullptr;
                    if (!client)
                        return false;
                    g_SteamUtilsPtr = getUtils(client, pipe, "SteamUtils008");
                    g_ShowGamepadTextInput = showText;
                    if (!g_SteamUtilsPtr)
                        return false;
                    g_SteamTextInputResolved = true;
                }
                // ETextInputModeNormal = 0, EGamepadTextInputLineModeSingleLine = 0.
                return g_ShowGamepadTextInput(g_SteamUtilsPtr, 0, 0, "Battlezone", 128, "") != false;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                g_SteamTextInputBroken = true;
                g_SteamTextInputResolved = false;
                g_SteamUtilsPtr = nullptr;
                g_ShowGamepadTextInput = nullptr;
                return false;
            }
        }

        void ShowSteamTextInputFromEditbox()
        {
            const bool shown = TryShowSteamTextInput();
            if (!g_SteamTextInputAttempted)
            {
                g_SteamTextInputAttempted = true;
                LogShimA(LogLevel::Info, kComponent,
                         "[UiController] Steam on-screen keyboard %s",
                         g_SteamTextInputBroken ? "disabled after fault" : (shown ? "shown" : "unavailable"));
            }
        }

        // ---- View/Back button legend (HUD notice while it paints) ----
        constexpr const char* kLegendText =
            "Controller: A OK - B Back - Left Stick Cursor - D-pad Step - "
            "X Right-click - Y Text field - LB/RB Page - Right Stick Scroll - "
            "Start Enter - View Hide hints";

        void HideLegend()
        {
            if (!g_LegendVisible)
                return;
            g_LegendVisible = false;
            AutoSaveNotice::Hide();
        }

        void ToggleLegend(ULONGLONG nowMs)
        {
            g_LegendVisible = !g_LegendVisible;
            if (g_LegendVisible)
            {
                AutoSaveNotice::Show(kLegendText);
                g_LegendLastShownMs = nowMs;
            }
            else
            {
                AutoSaveNotice::Hide();
            }
        }

        void TickLegend(ULONGLONG nowMs)
        {
            // The notice lives ~3 s per Show; re-show well inside that while
            // the legend is toggled on.
            if (g_LegendVisible && nowMs - g_LegendLastShownMs >= 1500)
            {
                AutoSaveNotice::Show(kLegendText);
                g_LegendLastShownMs = nowMs;
            }
        }

        // Collects the current screen's interactive widgets (empty when no
        // screen is readable). Used by D-pad steps, Y text focus, and the
        // click-on-editbox Steam keyboard check.
        void CollectCurrentWidgets(int clientW, int clientH,
                                   std::vector<UiController::WidgetRect>& widgets)
        {
            widgets.clear();
            if (void* screen = ReadCurrentScreenSeh())
            {
                widgets.reserve(64);
                CollectWidgetsRecursive(screen, 0,
                                        static_cast<float>(clientW),
                                        static_cast<float>(clientH),
                                        widgets);
            }
        }

        void TickFrame()
        {
            if (g_Shutdown.load(std::memory_order_acquire))
                return;

            const ULONGLONG nowMs = GetTickCount64();
            if (nowMs - g_LastConfigRefreshMs >= 500)
            {
                g_LastConfigRefreshMs = nowMs;
                RefreshConfig();
            }

            // Compute monotonic dt.
            LARGE_INTEGER nowQpc{};
            QueryPerformanceCounter(&nowQpc);
            float dtSec = 0.0f;
            if (g_HasLastFrameQpc && g_QpcFreq.QuadPart > 0)
            {
                dtSec = static_cast<float>(
                    static_cast<double>(nowQpc.QuadPart - g_LastFrameQpc.QuadPart) /
                    static_cast<double>(g_QpcFreq.QuadPart));
            }
            g_LastFrameQpc = nowQpc;
            g_HasLastFrameQpc = true;

            HWND hwnd = FindFocusedGameWindow();
            const bool uiActive = g_Config.enabled && hwnd && IsUiContextActive();
            // The mission gate is a negative (no screen is up), which is
            // also true for a few frames during inter-screen transitions.
            // Require it to hold for several consecutive frames before any
            // synthesized key can be sent.
            const bool rawMissionGate = g_MissionConfig.enabled && hwnd && !uiActive &&
                                        IsMissionContextActive();
            g_MissionGateFrames = rawMissionGate ? g_MissionGateFrames + 1 : 0;
            const bool missionActive = rawMissionGate && g_MissionGateFrames >= 6;
            if (!uiActive && !missionActive)
            {
                UiController::FrameOutput rel{};
                g_Processor.Reset(rel);
                DispatchReleases(hwnd, rel);
                ReleaseMissionInputs(nowMs);
                HideLegend();
                g_UiContextWasActive = false;
                g_MissionContextWasActive = false;
                g_HasLastClientCursor = false;
                return;
            }

            EnsureXInputLoaded();
            if (!g_XInputGetState)
            {
                ReleaseMissionInputs(nowMs);
                g_UiContextWasActive = false;
                g_MissionContextWasActive = false;
                return;
            }
            EnsureEngineRowsBound();

            if (missionActive)
            {
                // UI synthetic buttons must not survive into the mission.
                UiController::FrameOutput rel{};
                g_Processor.Reset(rel);
                DispatchReleases(hwnd, rel);
                HideLegend();
                g_HasLastClientCursor = false;

                UiController::GamepadSnapshot pad{};
                PollGamepad(pad, nowMs);

                // Seed both edge detectors with the currently held buttons:
                // on mission entry a button held through the pause menu must
                // not re-fire, and the UI processor (reset above) must not
                // see a held button as fresh when UI context returns.
                if (!g_MissionContextWasActive)
                    g_MissionProcessor.SeedPrevButtons(pad.buttons);
                g_Processor.SeedPrevButtons(pad.buttons);
                g_MissionContextWasActive = true;
                g_UiContextWasActive = false;

                MissionController::FrameOutput mout{};
                g_MissionProcessor.Step(pad, g_MissionConfig, dtSec, mout);
                if (pad.connected && !g_LoggedMissionActive)
                {
                    g_LoggedMissionActive = true;
                    LogShimA(LogLevel::Info, kComponent,
                             "[UiController] in-mission controller active (slot=%d)", g_ActiveSlot);
                }
                DispatchMission(mout, nowMs);
                return;
            }

            // In UI context any held mission keys/mouse must be released now.
            ReleaseMissionInputs(nowMs);

            RECT client{};
            if (!GetClientRect(hwnd, &client))
                return;
            const int clientW = client.right - client.left;
            const int clientH = client.bottom - client.top;
            if (clientW <= 0 || clientH <= 0)
                return;

            // Sync with physical mouse position (ignore our own last warp).
            POINT screenPt{};
            if (GetCursorPos(&screenPt) && ScreenToClient(hwnd, &screenPt))
            {
                const bool physicalMove =
                    !g_HasLastClientCursor ||
                    std::abs(screenPt.x - g_LastClientCursorX) >= 3 ||
                    std::abs(screenPt.y - g_LastClientCursorY) >= 3;
                if (physicalMove)
                {
                    g_Processor.SyncExternalCursor(
                        static_cast<float>(std::clamp<int>(screenPt.x, 0, clientW - 1)),
                        static_cast<float>(std::clamp<int>(screenPt.y, 0, clientH - 1)),
                        g_HasLastClientCursor);
                    g_LastClientCursorX = screenPt.x;
                    g_LastClientCursorY = screenPt.y;
                    g_HasLastClientCursor = true;
                }
            }

            UiController::GamepadSnapshot pad{};
            PollGamepad(pad, nowMs);

            // On UI entry, buttons held since the mission (e.g. Start used
            // to open pause) must not re-fire; keep the mission processor's
            // edge detector seeded too so its taps cannot bounce back.
            if (!g_UiContextWasActive)
                g_Processor.SeedPrevButtons(pad.buttons);
            g_MissionProcessor.SeedPrevButtons(pad.buttons);
            g_UiContextWasActive = true;
            g_MissionContextWasActive = false;

            UiController::FrameOutput out{};
            g_Processor.Step(pad, g_Config, dtSec, clientW, clientH, out);

            if (!pad.connected)
            {
                DispatchReleases(hwnd, out);
                return;
            }

            if (!g_LoggedControllerActive && out.activeSource == UiController::InputSource::Controller)
            {
                g_LoggedControllerActive = true;
                LogShimA(LogLevel::Info, kComponent,
                         "[UiController] controller UI navigation active (slot=%d)", g_ActiveSlot);
            }

            // View/Back toggles the button legend notice.
            if (out.backPressed)
                ToggleLegend(nowMs);

            // Y focuses the nearest text field (lobby chat, host/save name,
            // password) and raises the Steam on-screen keyboard.
            bool clickPulseAtCursor = false;
            if (out.filterPressed)
            {
                std::vector<UiController::WidgetRect> widgets;
                CollectCurrentWidgets(clientW, clientH, widgets);
                const int editIdx = UiController::FindNearestOfKind(
                    widgets.data(), widgets.size(), out.cursorX, out.cursorY,
                    UiController::WidgetKind::Editbox);
                if (editIdx >= 0)
                {
                    const float tx = std::clamp(widgets[editIdx].CenterX(), 0.0f,
                                                static_cast<float>(clientW - 1));
                    const float ty = std::clamp(widgets[editIdx].CenterY(), 0.0f,
                                                static_cast<float>(clientH - 1));
                    g_Processor.SetCursorPosition(tx, ty);
                    out.cursorX = tx;
                    out.cursorY = ty;
                    out.cursorMoved = true;
                    clickPulseAtCursor = true;
                    ShowSteamTextInputFromEditbox();
                }
            }

            // 1. D-pad focus stepping over live cUI_View interactive widgets.
            //    On the slider under the cursor, Left/Right instead slides
            //    the click point along its track (down/move/up pulse).
            if (out.dpadStepped)
            {
                std::vector<UiController::WidgetRect> widgets;
                CollectCurrentWidgets(clientW, clientH, widgets);
                if (!widgets.empty())
                {
                    const int currentIdx = UiController::FindClosestWidget(
                        widgets.data(), widgets.size(), out.cursorX, out.cursorY);
                    const bool onSlider = currentIdx >= 0 &&
                        widgets[currentIdx].kind == UiController::WidgetKind::Slider &&
                        widgets[currentIdx].Contains(out.cursorX, out.cursorY) &&
                        (out.dpadDirection == UiController::Direction::Left ||
                         out.dpadDirection == UiController::Direction::Right);
                    if (onSlider)
                    {
                        float tx = 0.0f, ty = 0.0f;
                        UiController::SliderStepPoint(widgets[currentIdx], out.cursorX,
                                                      out.dpadDirection, tx, ty);
                        tx = std::clamp(tx, 0.0f, static_cast<float>(clientW - 1));
                        ty = std::clamp(ty, 0.0f, static_cast<float>(clientH - 1));
                        g_Processor.SetCursorPosition(tx, ty);
                        out.cursorX = tx;
                        out.cursorY = ty;
                        out.cursorMoved = true;
                        const int sx = static_cast<int>(std::lround(tx));
                        const int sy = static_cast<int>(std::lround(ty));
                        PostMessageA(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(sx, sy));
                        PostMessageA(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(sx, sy));
                        PostMessageA(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(sx, sy));
                    }
                    else
                    {
                        int nextIdx = UiController::FindBestNeighbor(
                            widgets.data(), widgets.size(),
                            out.cursorX, out.cursorY, currentIdx, out.dpadDirection);
                        if (nextIdx < 0 && currentIdx >= 0 &&
                            !widgets[currentIdx].Contains(out.cursorX, out.cursorY))
                        {
                            // Cursor wasn't over any widget yet: snap to closest first.
                            nextIdx = currentIdx;
                        }
                        if (nextIdx >= 0)
                        {
                            const float tx = std::clamp(widgets[nextIdx].CenterX(), 0.0f,
                                                        static_cast<float>(clientW - 1));
                            const float ty = std::clamp(widgets[nextIdx].CenterY(), 0.0f,
                                                        static_cast<float>(clientH - 1));
                            g_Processor.SetCursorPosition(tx, ty);
                            out.cursorX = tx;
                            out.cursorY = ty;
                            out.cursorMoved = true;
                        }
                    }
                }
            }

            // 2. Virtual cursor warp + hover message.
            const int ix = static_cast<int>(std::lround(out.cursorX));
            const int iy = static_cast<int>(std::lround(out.cursorY));
            if (out.cursorMoved)
                WarpCursorToClient(hwnd, ix, iy);

            // Y text-focus pulse at the warped cursor.
            if (clickPulseAtCursor)
            {
                PostMessageA(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ix, iy));
                PostMessageA(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(ix, iy));
            }

            // 3. Mouse button clicks / holds. An A click landing on a text
            //    field raises the Steam on-screen keyboard too.
            if (out.leftMouseDown)
            {
                PostMessageA(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ix, iy));
                std::vector<UiController::WidgetRect> widgets;
                CollectCurrentWidgets(clientW, clientH, widgets);
                const int under = UiController::FindClosestWidget(
                    widgets.data(), widgets.size(), out.cursorX, out.cursorY);
                if (under >= 0 && widgets[under].kind == UiController::WidgetKind::Editbox &&
                    widgets[under].Contains(out.cursorX, out.cursorY))
                    ShowSteamTextInputFromEditbox();
            }
            if (out.leftMouseUp)
                PostMessageA(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(ix, iy));
            if (out.rightMouseDown)
                PostMessageA(hwnd, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(ix, iy));
            if (out.rightMouseUp)
                PostMessageA(hwnd, WM_RBUTTONUP, 0, MAKELPARAM(ix, iy));

            // 4. Scroll wheel (Right Stick Y & LT/RT).
            if (out.wheelDelta != 0)
            {
                POINT wheelPt{ ix, iy };
                ClientToScreen(hwnd, &wheelPt);
                PostMessageA(hwnd, WM_MOUSEWHEEL,
                             MAKEWPARAM(0, static_cast<SHORT>(out.wheelDelta)),
                             MAKELPARAM(wheelPt.x, wheelPt.y));
            }

            // 5. Key actions (B = Escape, Start = Enter, LB/RB = PageUp/PageDown).
            if (out.escapePressed)
                PostKeyTap(hwnd, VK_ESCAPE);
            if (out.enterPressed)
                PostKeyTap(hwnd, VK_RETURN);
            if (out.pagePrevPressed)
                PostKeyTap(hwnd, VK_PRIOR);
            if (out.pageNextPressed)
                PostKeyTap(hwnd, VK_NEXT);

            // 6. Keep the View-toggled legend notice alive while enabled.
            TickLegend(nowMs);
        }

        // Ogre::FrameListener layout matching Ogre 1.10 vtable.
        class UiControllerFrameListener
        {
        public:
            virtual bool frameStarted(const void*)
            {
                TickFrame();
                return true;
            }
            virtual bool frameRenderingQueued(const void*) { return true; }
            virtual bool frameEnded(const void*) { return true; }
            virtual ~UiControllerFrameListener() = default;
        };
        UiControllerFrameListener g_FrameListener;
    }

    void InitializeUiController()
    {
        if (g_Initialized.exchange(true, std::memory_order_acq_rel))
            return;
        QueryPerformanceFrequency(&g_QpcFreq);
        RefreshConfig();
        LogShimA(LogLevel::Info, kComponent,
                 "[UiController] initialized (ui=%s mission=%s speed=%.0f deadzone=%.2f)",
                 g_Config.enabled ? "on" : "off",
                 g_MissionConfig.enabled ? "on" : "off",
                 g_Config.cursorSpeedPxPerSec,
                 g_Config.deadzone);
    }

    void UiControllerRenderTick()
    {
        if (g_ListenerInstalled || g_Shutdown.load(std::memory_order_acquire))
            return;
        // Off by default: install the per-frame listener only once the player
        // turns the option on (re-read at most every 500 ms, so the Options
        // toggle still takes effect without a restart).
        const ULONGLONG nowMs = GetTickCount64();
        if (nowMs - g_LastConfigRefreshMs >= 500)
        {
            g_LastConfigRefreshMs = nowMs;
            RefreshConfig();
        }
        if (!g_Config.enabled && !g_MissionConfig.enabled)
            return;
        const auto rootGet = Hooks::ResolveOgreProc<FnRootGet>("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ");
        const auto addListener = Hooks::ResolveOgreProc<FnRootAddFrameListener>(
            "?addFrameListener@Root@Ogre@@QAEXPAVFrameListener@2@@Z");
        if (!rootGet || !addListener)
            return;

        void* root = nullptr;
        try
        {
            root = rootGet();
        }
        catch (...)
        {
            root = nullptr;
        }
        if (!root)
            return;

        g_ListenerInstalled = true;
        addListener(root, &g_FrameListener);
        LogShimA(LogLevel::Info, kComponent, "[UiController] frame listener installed");
    }

    void ShutdownUiController()
    {
        if (g_Shutdown.exchange(true, std::memory_order_acq_rel))
            return;
        // Never leave a synthesized key or mouse button held down.
        ReleaseMissionInputs(GetTickCount64());
        if (g_ListenerInstalled)
        {
            const auto rootGet = Hooks::ResolveOgreProc<FnRootGet>("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ");
            const auto removeListener = Hooks::ResolveOgreProc<FnRootRemoveFrameListener>(
                "?removeFrameListener@Root@Ogre@@QAEXPAVFrameListener@2@@Z");
            if (rootGet && removeListener)
            {
                try
                {
                    if (void* root = rootGet())
                        removeListener(root, &g_FrameListener);
                }
                catch (...)
                {
                }
            }
            g_ListenerInstalled = false;
        }
        if (g_XInputModule)
        {
            FreeLibrary(g_XInputModule);
            g_XInputModule = nullptr;
            g_XInputGetState = nullptr;
        }
    }
}
