// ui_controller.cpp
// BZR Open Shim - Opt-in XInput controller navigation for shell, pause,
// lobby, and OpenShim native UI screens (#1229).
//
// Design:
// - Dynamically loads XInput (xinput1_4 -> xinput1_3 -> xinput9_1_0) at
//   runtime; zero hard import dependency, Proton/Wine compatible.
// - Runs on the main thread via Ogre::Root::addFrameListener (installed once
//   on the first shell/render tick, same seam as ModeStressRenderTick).
// - Strictly gated to UI screens (ReadShellUiState / IsPauseMenuOpen) and
//   foreground window focus so it never interferes with live gameplay,
//   background automation, or unfocused windows.
// - Hybrid navigation:
//     * Left stick drives a smooth virtual cursor (deadzone + response curve,
//       resolution-scaled).
//     * D-pad walks the live cUI_View tree and snaps focus/cursor to the best
//       spatial interactive widget, lighting up the game's native hover art.
//     * A = left click/hold (supports sliders), B = Escape/Back,
//       X = right click, LB/RB = Page Up/Down, LT/RT & Right Stick = scroll
//       wheel (works with Create Game and SelectlistWheel), Start = Enter.
// - Config: [General] ControllerUi (default 0, opt-in; ReadOnNextUse so
//   toggling it in Options -> Controls takes effect immediately).
//   Optional env overrides: OPENSHIM_CONTROLLER_UI=1 /
//   OPENSHIM_DISABLE_CONTROLLER_UI=1.

#include "ui_controller.h"
#include "ui_controller_policy.h"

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
            bool interactive = false;
        };
        constexpr size_t kVtableCacheCap = 32;
        VtableCacheEntry g_VtableCache[kVtableCacheCap]{};
        size_t g_VtableCacheCount = 0;

        bool IsInteractiveVtable(uintptr_t vtable)
        {
            if (!vtable)
                return false;
            if (g_UiButtonVtableAddr && vtable == static_cast<uintptr_t>(g_UiButtonVtableAddr))
                return true;

            for (size_t i = 0; i < g_VtableCacheCount; ++i)
            {
                if (g_VtableCache[i].vtable == vtable)
                    return g_VtableCache[i].interactive;
            }

            const bool interactive =
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_Button@@") ||
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_Checkbox@@") ||
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_CheckBox@@") ||
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_Slider@@") ||
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_Editbox@@") ||
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_EditBox@@") ||
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_TextBox@@") ||
                Hooks::VtableTypeNameMatches(vtable, ".?AVcUI_ComboBox@@");

            if (g_VtableCacheCount < kVtableCacheCap)
                g_VtableCache[g_VtableCacheCount++] = { vtable, interactive };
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

            g_Config = next;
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

            if (IsInteractiveVtable(vtable))
            {
                const bool rectSane =
                    std::isfinite(r[0]) && std::isfinite(r[1]) &&
                    std::isfinite(r[2]) && std::isfinite(r[3]) &&
                    r[2] >= 8.0f && r[3] >= 8.0f &&
                    r[2] < viewW * 0.90f && r[3] < viewH * 0.90f &&
                    (r[0] + r[2]) > 0.0f && (r[1] + r[3]) > 0.0f &&
                    r[0] < viewW && r[1] < viewH;
                if (rectSane)
                    out.push_back(UiController::WidgetRect{ r[0], r[1], r[2], r[3] });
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
            if (!g_Config.enabled || !hwnd || !IsUiContextActive())
            {
                UiController::FrameOutput rel{};
                g_Processor.Reset(rel);
                DispatchReleases(hwnd, rel);
                g_HasLastClientCursor = false;
                return;
            }

            EnsureXInputLoaded();
            if (!g_XInputGetState)
                return;
            EnsureEngineRowsBound();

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

            // 1. D-pad focus stepping over live cUI_View interactive widgets.
            if (out.dpadStepped)
            {
                if (void* screen = ReadCurrentScreenSeh())
                {
                    std::vector<UiController::WidgetRect> widgets;
                    widgets.reserve(64);
                    CollectWidgetsRecursive(screen, 0,
                                            static_cast<float>(clientW),
                                            static_cast<float>(clientH),
                                            widgets);
                    if (!widgets.empty())
                    {
                        const int currentIdx = UiController::FindClosestWidget(
                            widgets.data(), widgets.size(), out.cursorX, out.cursorY);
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

            // 3. Mouse button clicks / holds.
            if (out.leftMouseDown)
                PostMessageA(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ix, iy));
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
                 "[UiController] initialized (enabled=%s speed=%.0f deadzone=%.2f)",
                 g_Config.enabled ? "on" : "off",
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
        if (!g_Config.enabled)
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
