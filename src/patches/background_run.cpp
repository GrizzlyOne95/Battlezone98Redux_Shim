// background_run.cpp
// BZR Open Shim - [Testing] RunInBackground: keeps a single-player game
// simulating while its window is unfocused, without taking the user's mouse.
//
// Stock Redux treats WM_ACTIVATEAPP(FALSE) as "pause everything": the app-active
// flag at 0x008EAAA4 drops to 0, the frame gate (FUN_00618270) idles instead of
// running the frame, and the sim/timer pause. A game launched without focus
// also starts with the flag at 0 (FUN_00435bc0 seeds it from GetActiveWindow)
// and sits on its load screen. This patch:
//
//   1. subclasses the game window and swallows WM_ACTIVATEAPP(FALSE), so the
//      engine never pauses or minimizes, and WM_ACTIVATE(WA_INACTIVE), which
//      the engine forwards to Ogre's window procedure: Ogre would mark the
//      RenderWindow inactive and stop drawing it while the sim ran on;
//   2. raises the flag to 1 if it is 0 while the window is not minimized (no
//      pause function ran, so no resume is needed);
//   3. no-ops ClipCursor / SetCursorPos / SetCursor whenever the game window is
//      not the foreground window. With the flag on, the engine's per-frame
//      mouse code would otherwise clip and warp the user's real cursor.
//
// Default OFF. Single-player and windowed only: it is inert in network games
// (the engine already bypasses its pause there) and in fullscreen.
//
// Installs by chaining: the PeekMessageA IAT slot and the window procedure are
// both saved and called through, so it coexists with ui_performance_hooks.cpp.
#include "bzr_hooks_internal.h"
#include "background_run_policy.h"
#include "bzr_options_ui.h"
#include "patcher.h"
#include "iat_patch.h"
#include "shim_log.h"

#include <Windows.h>
#include "hook_engine.h"
#include <atomic>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            // patches.json engine_addresses rows, bound all or nothing in
            // BindAddresses(). The code rows carry their guard bytes there.
            uint32_t g_WndProcAddr = 0;          // BgRunWndProc: main WndProc
            uint32_t g_ActivateBranchAddr = 0;   // BgRunActivateBranch: cmp [flag],0 / jne
            uint32_t g_DeactivateBranchAddr = 0; // BgRunDeactivateBranch: cmp [flag],0 / je
            uint32_t g_DeactivateClearAddr = 0;  // BgRunDeactivateClear: mov [flag],0
            uint32_t g_MultiplayerGetterAddr = 0; // ProximityMineNetFlag: mov al,[IsNetGameFlag]
            uint32_t g_AppActiveFlagAddr = 0;    // AppActiveFlag
            uint32_t g_FullscreenFlagAddr = 0;   // FullscreenFlag
            uint32_t g_MultiplayerByteAddr = 0;  // IsNetGameFlag

            std::atomic<bool> g_Enabled{ false };
            std::atomic<HWND> g_Window{ nullptr };
            std::atomic<WNDPROC> g_PrevWndProc{ nullptr };
            std::atomic<bool> g_ForcedLogged{ false };
            std::atomic<bool> g_SwallowLogged{ false };
            std::atomic<bool> g_ActivateSwallowLogged{ false };
            std::atomic<long> g_SwallowCount{ 0 };
            std::atomic<long> g_CursorSuppressCount{ 0 };

            using PFN_PeekMessageA = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
            using PFN_ClipCursor = BOOL(WINAPI*)(const RECT*);
            using PFN_SetCursorPos = BOOL(WINAPI*)(int, int);
            using PFN_SetCursor = HCURSOR(WINAPI*)(HCURSOR);
            PFN_PeekMessageA g_RealPeekMessageA = nullptr;
            PFN_ClipCursor g_RealClipCursor = nullptr;
            PFN_SetCursorPos g_RealSetCursorPos = nullptr;
            PFN_SetCursor g_RealSetCursor = nullptr;

            template <typename T>
            bool ReadGameValue(uintptr_t address, T& out)
            {
                __try
                {
                    out = *reinterpret_cast<volatile const T*>(address);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // The shared SP predicate (fails closed). A non-zero net id alone
            // is not a network game: it stays set after one ends, and reading
            // it that way stood this patch down for the rest of the process.
            // A WM_ACTIVATEAPP(FALSE) after that paused the game for good
            // (mode-stress hang after mp_host steps, 2026-12-13).
            bool IsMultiplayerSession()
            {
                return !IsSinglePlayerSession();
            }

            bool IsFullscreen()
            {
                int fullscreen = 1;
                if (!ReadGameValue(g_FullscreenFlagAddr, fullscreen))
                    return true; // fail closed
                return fullscreen != 0;
            }

            bool PolicyActive()
            {
                return BackgroundRunPolicy::Active(
                    g_Enabled.load(std::memory_order_acquire),
                    IsMultiplayerSession(),
                    IsFullscreen());
            }

            void EnforceActiveFlag(HWND window)
            {
                int flag = 1;
                if (!ReadGameValue(g_AppActiveFlagAddr, flag))
                    return;
                if (!BackgroundRunPolicy::ShouldForceActiveFlag(
                        PolicyActive(), flag, IsIconic(window) != FALSE))
                    return;
                __try
                {
                    *reinterpret_cast<volatile int*>(g_AppActiveFlagAddr) = 1;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return;
                }
                if (!g_ForcedLogged.exchange(true))
                    Log(L"[BGRUN] app-active flag was 0 while unfocused; forced to 1 (no pause ran)\n");
            }

            bool CursorCallSuppressed()
            {
                const HWND window = g_Window.load(std::memory_order_acquire);
                const bool suppress = BackgroundRunPolicy::ShouldSuppressCursorCall(
                    g_Enabled.load(std::memory_order_acquire),
                    window != nullptr,
                    window != nullptr && GetForegroundWindow() == window);
                if (suppress)
                    g_CursorSuppressCount.fetch_add(1, std::memory_order_relaxed);
                return suppress;
            }

            BOOL WINAPI Hooked_ClipCursor(const RECT* rect)
            {
                if (CursorCallSuppressed())
                    return g_RealClipCursor ? g_RealClipCursor(nullptr) : TRUE; // release any clip
                return g_RealClipCursor ? g_RealClipCursor(rect) : FALSE;
            }

            BOOL WINAPI Hooked_SetCursorPos(int x, int y)
            {
                if (CursorCallSuppressed())
                    return TRUE;
                return g_RealSetCursorPos ? g_RealSetCursorPos(x, y) : FALSE;
            }

            HCURSOR WINAPI Hooked_SetCursor(HCURSOR cursor)
            {
                if (CursorCallSuppressed())
                    return nullptr;
                return g_RealSetCursor ? g_RealSetCursor(cursor) : nullptr;
            }

            LRESULT CALLBACK BackgroundRunWndProc(HWND h, UINT msg, WPARAM w, LPARAM l)
            {
                EnforceActiveFlag(h);
                if (BackgroundRunPolicy::ShouldSwallowMessage(
                        PolicyActive(), msg, static_cast<unsigned long long>(w)))
                {
                    g_SwallowCount.fetch_add(1, std::memory_order_relaxed);
                    if (msg == BackgroundRunPolicy::kWmActivate)
                    {
                        if (!g_ActivateSwallowLogged.exchange(true))
                            Log(L"[BGRUN] swallowed WM_ACTIVATE(WA_INACTIVE); render window stays active\n");
                    }
                    else if (!g_SwallowLogged.exchange(true))
                        Log(L"[BGRUN] swallowed WM_ACTIVATEAPP(FALSE); simulation stays running\n");
                    return 0;
                }
                const WNDPROC prev = g_PrevWndProc.load(std::memory_order_acquire);
                return prev ? CallWindowProcA(prev, h, msg, w, l) : DefWindowProcA(h, msg, w, l);
            }

            struct FindCtx
            {
                HWND found = nullptr;
            };

            BOOL CALLBACK FindGameWindowCb(HWND h, LPARAM context)
            {
                char title[256] = {};
                GetWindowTextA(h, title, sizeof(title));
                if (std::strstr(title, "Battlezone 98 Redux"))
                {
                    reinterpret_cast<FindCtx*>(context)->found = h;
                    return FALSE;
                }
                return TRUE;
            }

            void EnsureSubclassOnMainThread()
            {
                if (HWND existing = g_Window.load(std::memory_order_acquire))
                {
                    EnforceActiveFlag(existing);
                    return;
                }
                FindCtx ctx;
                EnumThreadWindows(GetCurrentThreadId(), FindGameWindowCb,
                                  reinterpret_cast<LPARAM>(&ctx));
                if (!ctx.found)
                    return;

                SetLastError(ERROR_SUCCESS);
                const auto prev = reinterpret_cast<WNDPROC>(
                    SetWindowLongPtrA(ctx.found, GWLP_WNDPROC,
                                      reinterpret_cast<LONG_PTR>(&BackgroundRunWndProc)));
                if (!prev && GetLastError() != ERROR_SUCCESS)
                {
                    Log(L"[BGRUN] failed to subclass game window error=%lu\n", GetLastError());
                    return;
                }
                g_PrevWndProc.store(prev, std::memory_order_release);
                g_Window.store(ctx.found, std::memory_order_release);
                Log(L"[BGRUN] game window subclassed hwnd=0x%p previous=0x%p\n", ctx.found, prev);
                EnforceActiveFlag(ctx.found);
            }

            BOOL WINAPI Hooked_PeekMessageA(LPMSG msg, HWND hwnd, UINT min, UINT max, UINT remove)
            {
                EnsureSubclassOnMainThread();
                return g_RealPeekMessageA ? g_RealPeekMessageA(msg, hwnd, min, max, remove) : FALSE;
            }

            bool PatchMainImport(const char* name, void* replacement, void** original)
            {
                return IatPatch::PatchImportFromAnyDll(
                           GetModuleHandleW(nullptr), name, replacement, original) ==
                       IatPatch::Result::Patched;
            }

            bool BindAddresses()
            {
                if (reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) != 0x00400000)
                {
                    Log(L"[BGRUN] Executable relocated; RunInBackground unavailable\n");
                    return false;
                }
                // Code rows verify their guard bytes (patches.json "expected").
                const HookEngine::EngineRow rows[] = {
                    { "BgRunWndProc", &g_WndProcAddr },
                    { "BgRunActivateBranch", &g_ActivateBranchAddr },
                    { "BgRunDeactivateBranch", &g_DeactivateBranchAddr },
                    { "BgRunDeactivateClear", &g_DeactivateClearAddr },
                    { "ProximityMineNetFlag", &g_MultiplayerGetterAddr },
                    { "AppActiveFlag", &g_AppActiveFlagAddr },
                    { "FullscreenFlag", &g_FullscreenFlagAddr },
                    { "IsNetGameFlag", &g_MultiplayerByteAddr },
                };
                if (!HookEngine::BindEngineRows("Background run", rows))
                    return false;
                // The guard bytes spell the flags as operands; the bound data
                // rows must be the same flags, so a ported build cannot hold
                // one flag while the WndProc tests another.
                struct Operand
                {
                    uint32_t at;
                    uint32_t want;
                    const char* name;
                };
                const Operand operands[] = {
                    { g_ActivateBranchAddr + 2, g_AppActiveFlagAddr, "activate branch" },
                    { g_DeactivateBranchAddr + 2, g_AppActiveFlagAddr, "deactivate branch" },
                    { g_DeactivateClearAddr + 2, g_AppActiveFlagAddr, "app-active flag clear" },
                    { g_MultiplayerGetterAddr + 4, g_MultiplayerByteAddr, "multiplayer getter" },
                };
                for (const Operand& op : operands)
                {
                    uint32_t value = 0;
                    if (!ReadGameValue(op.at, value) || value != op.want)
                    {
                        Log(L"[BGRUN] %hs operand 0x%08X is not the bound flag 0x%08X; RunInBackground stays off\n",
                            op.name, value, op.want);
                        return false;
                    }
                }
                return true;
            }
        }

        // [Testing] RunInBackground / OPENSHIM_RUN_IN_BACKGROUND. Default OFF.
        // OPENSHIM_NEVER_ACTIVATE turns it on too: a never-activated window gets
        // no WM_ACTIVATEAPP(TRUE) to raise the app-active flag, and the
        // GetActiveWindow seed in FUN_00435bc0 alone left a test run idling on
        // "Playing" (2026-11-12). Holding the flag here does not depend on it.
        void InstallBackgroundRunIfRequested()
        {
            if (!EnvFlagEnabled("OPENSHIM_RUN_IN_BACKGROUND") && !TestClientFlagEnabled("OPENSHIM_NEVER_ACTIVATE"))
                return;
            static bool attempted = false;
            if (attempted)
                return;
            attempted = true;

            if (!BindAddresses())
                return;

            // Cursor guards first so they are in place before the flag can rise.
            const bool clip = PatchMainImport("ClipCursor",
                reinterpret_cast<void*>(&Hooked_ClipCursor), reinterpret_cast<void**>(&g_RealClipCursor));
            const bool pos = PatchMainImport("SetCursorPos",
                reinterpret_cast<void*>(&Hooked_SetCursorPos), reinterpret_cast<void**>(&g_RealSetCursorPos));
            const bool cur = PatchMainImport("SetCursor",
                reinterpret_cast<void*>(&Hooked_SetCursor), reinterpret_cast<void**>(&g_RealSetCursor));
            if (!clip || !pos)
            {
                // Without the cursor guards the unfocused game would trap the
                // user's mouse, so refuse to enable. (SetCursor is cosmetic.)
                Log(L"[BGRUN] cursor guard import patch failed (ClipCursor=%d SetCursorPos=%d); RunInBackground stays off\n",
                    clip ? 1 : 0, pos ? 1 : 0);
                return;
            }
            const bool peek = PatchMainImport("PeekMessageA",
                reinterpret_cast<void*>(&Hooked_PeekMessageA), reinterpret_cast<void**>(&g_RealPeekMessageA));
            if (!peek)
            {
                Log(L"[BGRUN] PeekMessageA seam not installed; RunInBackground stays off\n");
                return;
            }
            g_Enabled.store(true, std::memory_order_release);
            Log(L"[BGRUN] enabled (single-player, windowed only): WM_ACTIVATEAPP(FALSE) and WM_ACTIVATE(WA_INACTIVE) swallowed, "
                L"cursor calls guarded (ClipCursor/SetCursorPos/SetCursor=%d) while unfocused\n",
                cur ? 1 : 0);
        }
    }
}
