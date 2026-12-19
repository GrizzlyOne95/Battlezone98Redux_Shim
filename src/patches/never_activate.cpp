// never_activate.cpp
// BZR Open Shim - OPENSHIM_NEVER_ACTIVATE: keep a test client from taking the
// foreground or keyboard focus from whoever is at the desk.
#include "bzr_hooks.h"
#include "bzr_options_ui.h"
#include "iat_patch.h"
#include "never_activate_policy.h"
#include "patcher.h"
#include <Windows.h>
#include <TlHelp32.h>
#include <intrin.h>
#include <winternl.h>

namespace BZROpenShim
{
    namespace
    {
        // OPENSHIM_NEVER_ACTIVATE=1 (environment, or [Environment] in
        // openshim.ini) stops the game window taking the foreground or
        // keyboard focus. NEVER_CAPTURE_MOUSE covers the cursor only.
        //
        // The first version patched only the executable's IAT. Ogre's window is
        // created and restyled inside RenderSystem_Direct3D11.dll / OgreMain.dll,
        // and DXGI shows and raises windows from inside the system, so none of
        // that went through the hooked imports. This version patches the user32
        // imports of EVERY loaded module (including the api-ms/ext-ms
        // forwarders user32 sits behind), and any module loaded later:
        //   * a loader DLL-notification callback patches new modules as they load;
        //   * every InstallNeverActivateHooks call re-sweeps, which also repairs
        //     a module the callback saw before the loader had snapped its imports.
        // The shim's own module and user32 itself are left alone, so the hooks'
        // calls to the real functions never recurse.
        //
        // Hooked: ShowWindow, ShowWindowAsync (activating commands ->
        // SHOWNOACTIVATE), SetForegroundWindow / BringWindowToTop /
        // SetActiveWindow / SwitchToThisWindow / AllowSetForegroundWindow
        // (no-ops), SetWindowPos (SWP_NOACTIVATE added), CreateWindowExA/W
        // (a visible top-level window is created hidden, then shown with
        // SW_SHOWNOACTIVATE), SetFocus (blocked unless the target's top-level
        // window already is the foreground window).
        //
        // OS auto-activation: when the user's foreground window closes or
        // minimizes, Windows activates the next top-level window in z-order,
        // which is our bottom-most game window. Top-level windows therefore get
        // WS_EX_NOACTIVATE at creation (plus WS_EX_APPWINDOW to keep the taskbar
        // button), and SetWindowLongA/W re-add it whenever GWL_EXSTYLE is written.
        // The GetActiveWindow fake below is a pure hook answer and does not depend
        // on real activation, so it is unaffected.
        //
        // Z-order: SHOWNOACTIVATE / NOACTIVATE still put a window on top, over
        // the user's fullscreen app, so every show and every SetWindowPos z-order
        // request on a top-level window ends at HWND_BOTTOM, and WS_EX_TOPMOST is
        // stripped at creation. A bottom window still renders and simulates; the
        // game's IsIconic gates (exe 0x004346A0, 0x00435BC0) skip only minimized ones.
        //
        // Simulation: the single-player sim is gated on an app-active flag
        // (exe 0x008EAAA4) seeded from GetActiveWindow() == its window and flipped
        // by WM_ACTIVATEAPP. Activation is blocked, so the flag would stay 0 and
        // the sim would idle. Only the EXECUTABLE's GetActiveWindow import reports
        // the game window; focus (GetFocus), keyboard and raw mouse stay real.
        // That seed alone proved unreliable, so this mode also enables
        // RunInBackground (background_run.cpp), which holds the flag up.
        //
        // A physical click on the game window (WH_GETMESSAGE hook; button physically
        // down and the game window is the one under the cursor, so harness
        // PostMessage clicks do not count, even while the user is clicking
        // elsewhere) clears WS_EX_NOACTIVATE, activates the window, and stands down
        // every suppression for the rest of the session.
        //
        // Off by default; with the flag unset no import is touched.

        namespace Policy = NeverActivatePolicy;

        enum Slot
        {
            kShowWindow,
            kShowWindowAsync,
            kSetForegroundWindow,
            kBringWindowToTop,
            kSetActiveWindow,
            kSetWindowPos,
            kSwitchToThisWindow,
            kAllowSetForegroundWindow,
            kCreateWindowExA,
            kCreateWindowExW,
            kSetFocus,
            kGetActiveWindow,
            kSetWindowLongA,
            kSetWindowLongW,
            kSlotCount
        };

        const char* const kNames[kSlotCount] = {
            "ShowWindow", "ShowWindowAsync", "SetForegroundWindow", "BringWindowToTop",
            "SetActiveWindow", "SetWindowPos", "SwitchToThisWindow", "AllowSetForegroundWindow",
            "CreateWindowExA", "CreateWindowExW", "SetFocus", "GetActiveWindow",
            "SetWindowLongA", "SetWindowLongW"};

        using FnShowWindow = BOOL(WINAPI*)(HWND, int);
        using FnSetWindowPos = BOOL(WINAPI*)(HWND, HWND, int, int, int, int, UINT);
        using FnCreateWindowExA = HWND(WINAPI*)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
        using FnCreateWindowExW = HWND(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
        using FnSetFocus = HWND(WINAPI*)(HWND);
        using FnGetActiveWindow = HWND(WINAPI*)();
        using FnBoolHwnd = BOOL(WINAPI*)(HWND);
        using FnSetWindowLong = LONG(WINAPI*)(HWND, int, LONG);

        void* s_hooks[kSlotCount] = {};
        void* s_real[kSlotCount] = {};
        HMODULE s_self = nullptr;
        bool s_requested = false;
        bool s_initialized = false;
        void* s_notificationCookie = nullptr;
        volatile long s_logged[kSlotCount] = {};
        volatile long s_sweepLogBudget = 6;
        volatile long s_noActivateLogged = 0;
        volatile long s_userActivated = 0; // a physical click on the game window lifts every suppression
        volatile long s_clickRejectLogged = 0;
        HHOOK s_msgHook = nullptr;
        DWORD s_msgHookThread = 0;
        HMODULE s_exe = nullptr;
        HWND volatile s_gameWindow = nullptr;
        volatile long s_gameWindowIsOgre = 0;

        bool IsTopLevel(HWND hwnd)
        {
            return hwnd && (static_cast<std::uint32_t>(GetWindowLongW(hwnd, GWL_STYLE)) & Policy::kWsChild) == 0;
        }

        // Sends a top-level window to the bottom of the z-order without
        // activating it. SW_SHOWNOACTIVATE / SWP_NOACTIVATE alone still put it
        // on top, over whatever the user is looking at. Calls the real function.
        void PushToBottom(HWND hwnd)
        {
            if (!IsTopLevel(hwnd) || !s_real[kSetWindowPos])
                return;
            reinterpret_cast<FnSetWindowPos>(s_real[kSetWindowPos])(
                hwnd, reinterpret_cast<HWND>(Policy::kHwndBottom), 0, 0, 0, 0, Policy::BottomPushFlags());
        }

        void InstallMessageHook(HWND hwnd); // defined after Note/Log helpers

        // Remembers the game window (the Ogre render window) so the exe's
        // GetActiveWindow import can report it. Only top-level windows count.
        void MaybeRecordGameWindow(HWND hwnd)
        {
            if (!IsTopLevel(hwnd))
                return;
            char cls[64] = {};
            GetClassNameA(hwnd, cls, sizeof(cls));
            const bool isOgre = strncmp(cls, "Ogre", 4) == 0;
            if (Policy::ShouldRecordGameWindow(s_gameWindow != nullptr, s_gameWindowIsOgre != 0, isOgre))
            {
                s_gameWindow = hwnd;
                s_gameWindowIsOgre = isOgre ? 1 : 0;
            }
            if (s_gameWindow == hwnd)
                InstallMessageHook(hwnd);
        }

        // One-shot per API: names the module and offset of the first caller so a
        // later run identifies the culprit.
        void Note(Slot slot, const char* what, void* returnAddress)
        {
            if (InterlockedExchange(&s_logged[slot], 1) != 0)
                return;
            wchar_t path[MAX_PATH] = L"?";
            DWORD offset = 0;
            HMODULE module = nullptr;
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(returnAddress), &module) &&
                module)
            {
                wchar_t full[MAX_PATH] = {};
                if (GetModuleFileNameW(module, full, MAX_PATH))
                {
                    const wchar_t* base = wcsrchr(full, L'\\');
                    wcsncpy_s(path, base ? base + 1 : full, _TRUNCATE);
                }
                offset = static_cast<DWORD>(reinterpret_cast<const char*>(returnAddress) -
                                            reinterpret_cast<const char*>(module));
            }
            Log(L"[NOACTIVATE] Never-activate mode; suppressed %hs (caller %ls+0x%X)\n", what, path, offset);
        }

        void NoteExStyleApplied()
        {
            if (InterlockedExchange(&s_noActivateLogged, 1) == 0)
                Log(L"[NOACTIVATE] WS_EX_NOACTIVATE applied to game window\n");
        }

        // The user physically clicked the game window: allow activation from now on.
        void ActivateForUser(HWND game)
        {
            if (InterlockedExchange(&s_userActivated, 1) != 0)
                return;
            if (s_real[kSetWindowLongW])
            {
                const LONG ex = GetWindowLongW(game, GWL_EXSTYLE);
                reinterpret_cast<FnSetWindowLong>(s_real[kSetWindowLongW])(
                    game, GWL_EXSTYLE, ex & ~static_cast<LONG>(Policy::kWsExNoActivate));
            }
            if (s_real[kSetForegroundWindow])
                reinterpret_cast<FnBoolHwnd>(s_real[kSetForegroundWindow])(game);
            Log(L"[NOACTIVATE] user clicked the game window; activation allowed\n");
        }

        // WH_GETMESSAGE on the game's UI thread. Hardware clicks and posted
        // messages both arrive here; only a button that is physically down
        // while the game window is the window under the cursor counts.
        //
        // The cursor test was once "inside the game window's rectangle". The
        // game window sits at the bottom of the z-order, under whatever the
        // user is working in, so its rectangle usually covers the cursor. A
        // harness click (BZRWindowInput Click, PostMessage) landing while the
        // user pressed a button in their own window (taskbar, Discord, the
        // Claude app) passed all three tests; ActivateForUser then called the
        // real SetForegroundWindow from this module (which the IAT sweep skips)
        // and lifted every suppression, so the game's own SetForegroundWindow
        // (exe+0x218EF7) kept the foreground against the watchdog.
        LRESULT CALLBACK GetMessageProc(int code, WPARAM wParam, LPARAM lParam)
        {
            const HWND game = s_gameWindow;
            if (code == HC_ACTION && wParam == PM_REMOVE && lParam && game && !s_userActivated)
            {
                const MSG* msg = reinterpret_cast<const MSG*>(lParam);
                if (Policy::IsButtonDownMessage(msg->message))
                {
                    POINT pt = {};
                    HWND under = nullptr;
                    if (GetCursorPos(&pt))
                        under = WindowFromPoint(pt);
                    const bool overGame = under && GetAncestor(under, GA_ROOT) == game;
                    const bool isGame = msg->hwnd && GetAncestor(msg->hwnd, GA_ROOT) == game;
                    const bool down = (GetAsyncKeyState(Policy::ButtonVirtualKey(msg->message)) & 0x8000) != 0;
                    if (Policy::IsUserClick(msg->message, isGame, overGame, down))
                        ActivateForUser(game);
                    else if (isGame && down && !overGame &&
                             InterlockedExchange(&s_clickRejectLogged, 1) == 0)
                        Log(L"[NOACTIVATE] ignored a click on the game window while the button was down over another window\n");
                }
            }
            return CallNextHookEx(nullptr, code, wParam, lParam);
        }

        void InstallMessageHook(HWND hwnd)
        {
            const DWORD tid = GetWindowThreadProcessId(hwnd, nullptr);
            if (!tid || tid == s_msgHookThread || !s_self)
                return;
            if (s_msgHook)
                UnhookWindowsHookEx(s_msgHook);
            s_msgHook = SetWindowsHookExW(WH_GETMESSAGE, &GetMessageProc, s_self, tid);
            s_msgHookThread = s_msgHook ? tid : 0;
        }

        BOOL WINAPI ShowWindowHook(HWND hwnd, int cmd)
        {
            if (!Policy::ShouldSuppress(s_userActivated != 0))
                return reinterpret_cast<FnShowWindow>(s_real[kShowWindow])(hwnd, cmd);
            const int mapped = Policy::NoActivateShowCommand(cmd);
            if (mapped != cmd)
                Note(kShowWindow, "ShowWindow activation", _ReturnAddress());
            const BOOL result = reinterpret_cast<FnShowWindow>(s_real[kShowWindow])(hwnd, mapped);
            if (Policy::ShowCommandNeedsBottomPush(mapped))
            {
                MaybeRecordGameWindow(hwnd);
                PushToBottom(hwnd);
            }
            return result;
        }

        BOOL WINAPI ShowWindowAsyncHook(HWND hwnd, int cmd)
        {
            if (!Policy::ShouldSuppress(s_userActivated != 0))
                return reinterpret_cast<FnShowWindow>(s_real[kShowWindowAsync])(hwnd, cmd);
            const int mapped = Policy::NoActivateShowCommand(cmd);
            if (mapped != cmd)
                Note(kShowWindowAsync, "ShowWindowAsync activation", _ReturnAddress());
            const BOOL result = reinterpret_cast<FnShowWindow>(s_real[kShowWindowAsync])(hwnd, mapped);
            if (Policy::ShowCommandNeedsBottomPush(mapped))
                PushToBottom(hwnd);
            return result;
        }

        BOOL WINAPI SetForegroundWindowHook(HWND hwnd)
        {
            if (!Policy::ShouldSuppress(s_userActivated != 0))
                return reinterpret_cast<FnBoolHwnd>(s_real[kSetForegroundWindow])(hwnd);
            Note(kSetForegroundWindow, "SetForegroundWindow", _ReturnAddress());
            return TRUE;
        }

        BOOL WINAPI BringWindowToTopHook(HWND hwnd)
        {
            if (!Policy::ShouldSuppress(s_userActivated != 0))
                return reinterpret_cast<FnBoolHwnd>(s_real[kBringWindowToTop])(hwnd);
            Note(kBringWindowToTop, "BringWindowToTop", _ReturnAddress());
            return TRUE;
        }

        HWND WINAPI SetActiveWindowHook(HWND hwnd)
        {
            if (!Policy::ShouldSuppress(s_userActivated != 0))
                return reinterpret_cast<FnSetFocus>(s_real[kSetActiveWindow])(hwnd);
            Note(kSetActiveWindow, "SetActiveWindow", _ReturnAddress());
            return GetActiveWindow(); // SetActiveWindow returns the previous active window
        }

        void WINAPI SwitchToThisWindowHook(HWND hwnd, BOOL altTab)
        {
            if (!Policy::ShouldSuppress(s_userActivated != 0))
            {
                reinterpret_cast<void(WINAPI*)(HWND, BOOL)>(s_real[kSwitchToThisWindow])(hwnd, altTab);
                return;
            }
            Note(kSwitchToThisWindow, "SwitchToThisWindow", _ReturnAddress());
        }

        BOOL WINAPI AllowSetForegroundWindowHook(DWORD pid)
        {
            if (!Policy::ShouldSuppress(s_userActivated != 0))
                return reinterpret_cast<BOOL(WINAPI*)(DWORD)>(s_real[kAllowSetForegroundWindow])(pid);
            Note(kAllowSetForegroundWindow, "AllowSetForegroundWindow", _ReturnAddress());
            return TRUE;
        }

        BOOL WINAPI SetWindowPosHook(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags)
        {
            if (!Policy::ShouldSuppress(s_userActivated != 0))
                return reinterpret_cast<FnSetWindowPos>(s_real[kSetWindowPos])(hwnd, after, x, y, cx, cy, flags);
            if (!(flags & Policy::kSwpNoActivate))
                Note(kSetWindowPos, "SetWindowPos activation", _ReturnAddress());
            flags = Policy::NoActivateWindowPosFlags(flags);
            const bool topLevel = IsTopLevel(hwnd);
            const HWND rewritten = reinterpret_cast<HWND>(
                Policy::RewriteInsertAfter(reinterpret_cast<std::uintptr_t>(after), flags, topLevel));
            if (rewritten != after)
                Note(kSetWindowPos, "SetWindowPos z-order raise", _ReturnAddress());
            const BOOL result = reinterpret_cast<FnSetWindowPos>(s_real[kSetWindowPos])(hwnd, rewritten, x, y, cx, cy, flags);
            if (Policy::SetPosNeedsBottomPush(flags, topLevel))
                PushToBottom(hwnd);
            return result;
        }

        HWND WINAPI CreateWindowExAHook(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int w, int h,
                                        HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
        {
            const bool defer = Policy::ShouldDeferVisibleCreate(style);
            if (defer)
            {
                Note(kCreateWindowExA, "CreateWindowExA WS_VISIBLE activation", _ReturnAddress());
                style = Policy::StyleWithoutVisible(style);
            }
            ex = Policy::StyleExWithoutTopmost(ex);
            const DWORD exA = Policy::CreateExStyle(ex, style, parent != nullptr);
            if (exA != ex)
                NoteExStyleApplied();
            ex = exA;
            HWND hwnd = reinterpret_cast<FnCreateWindowExA>(s_real[kCreateWindowExA])(
                ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
            if (hwnd && defer)
            {
                MaybeRecordGameWindow(hwnd);
                reinterpret_cast<FnShowWindow>(s_real[kShowWindow])(hwnd, Policy::DeferredShowCommand(style));
                PushToBottom(hwnd);
            }
            return hwnd;
        }

        HWND WINAPI CreateWindowExWHook(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int w, int h,
                                        HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
        {
            const bool defer = Policy::ShouldDeferVisibleCreate(style);
            if (defer)
            {
                Note(kCreateWindowExW, "CreateWindowExW WS_VISIBLE activation", _ReturnAddress());
                style = Policy::StyleWithoutVisible(style);
            }
            ex = Policy::StyleExWithoutTopmost(ex);
            const DWORD exW = Policy::CreateExStyle(ex, style, parent != nullptr);
            if (exW != ex)
                NoteExStyleApplied();
            ex = exW;
            HWND hwnd = reinterpret_cast<FnCreateWindowExW>(s_real[kCreateWindowExW])(
                ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
            if (hwnd && defer)
            {
                MaybeRecordGameWindow(hwnd);
                reinterpret_cast<FnShowWindow>(s_real[kShowWindow])(hwnd, Policy::DeferredShowCommand(style));
                PushToBottom(hwnd);
            }
            return hwnd;
        }

        // Keeps WS_EX_NOACTIVATE on top-level windows when the caller rewrites
        // GWL_EXSTYLE. (SetWindowLongPtr is only a macro on 32-bit; no export.)
        LONG SetWindowLongImpl(Slot slot, HWND hwnd, int index, LONG value)
        {
            if (index == Policy::kGwlExStyle && Policy::ShouldSuppress(s_userActivated != 0))
            {
                const LONG fixedValue = static_cast<LONG>(
                    Policy::SetWindowLongValue(index, static_cast<std::uint32_t>(value), IsTopLevel(hwnd)));
                if (fixedValue != value)
                {
                    NoteExStyleApplied();
                    value = fixedValue;
                }
            }
            return reinterpret_cast<FnSetWindowLong>(s_real[slot])(hwnd, index, value);
        }

        LONG WINAPI SetWindowLongAHook(HWND hwnd, int index, LONG value)
        {
            return SetWindowLongImpl(kSetWindowLongA, hwnd, index, value);
        }

        LONG WINAPI SetWindowLongWHook(HWND hwnd, int index, LONG value)
        {
            return SetWindowLongImpl(kSetWindowLongW, hwnd, index, value);
        }

        HWND WINAPI SetFocusHook(HWND hwnd)
        {
            if (hwnd && Policy::ShouldSuppress(s_userActivated != 0))
            {
                const HWND root = GetAncestor(hwnd, GA_ROOT);
                const HWND foreground = GetForegroundWindow();
                if (Policy::ShouldBlockSetFocus(true, reinterpret_cast<std::uintptr_t>(root ? root : hwnd),
                                                reinterpret_cast<std::uintptr_t>(foreground)))
                {
                    Note(kSetFocus, "SetFocus on a background window", _ReturnAddress());
                    return GetFocus();
                }
            }
            return reinterpret_cast<FnSetFocus>(s_real[kSetFocus])(hwnd);
        }

        // Installed on the executable's own import only. The game's app-active
        // flag (exe 0x008EAAA4) is seeded from GetActiveWindow() == its window;
        // a never-activated window would otherwise leave the sim idle.
        HWND WINAPI GetActiveWindowHook()
        {
            const HWND real = reinterpret_cast<FnGetActiveWindow>(s_real[kGetActiveWindow])();
            const HWND game = s_gameWindow;
            const HWND reported = reinterpret_cast<HWND>(Policy::ReportedActiveWindow(
                reinterpret_cast<std::uintptr_t>(real), reinterpret_cast<std::uintptr_t>(game), game && IsWindow(game)));
            if (reported != real)
                Note(kGetActiveWindow, "GetActiveWindow reported the game window as active", _ReturnAddress());
            return reported;
        }

        // Patches one module; returns the number of imports it covers.
        int PatchModule(HMODULE module)
        {
            if (!module || module == s_self)
                return 0;
            int count = 0;
            for (int i = 0; i < kSlotCount; ++i)
            {
                if (i == kGetActiveWindow && module != s_exe)
                    continue; // Ogre/DXGI keep the real answer
                IatPatch::Result r = IatPatch::PatchImport(module, "user32.dll", kNames[i], s_hooks[i], nullptr);
                if (r == IatPatch::Result::NotFound)
                    r = IatPatch::PatchImportFromAnyDll(module, kNames[i], s_hooks[i], nullptr);
                if (r == IatPatch::Result::Patched)
                    ++count;
            }
            return count;
        }

        // PatchModule for a module taken from a snapshot. The Toolhelp list is a
        // copy; it keeps nothing loaded, and a module such as PSAPI.DLL can
        // unload between the snapshot and the read of its PE header (an access
        // violation on MEM_FREE in about one launch in four). Hold a loader
        // reference across the patch and skip a module that is already gone.
        // The executable never unloads, so it is patched without a reference.
        // Returns -1 for a module that was no longer loaded.
        int PatchSnapshotModule(HMODULE module)
        {
            if (module == s_exe)
                return PatchModule(module);
            const HMODULE held = IatPatch::AcquireModuleReference(module);
            if (!held)
                return -1;
            const int count = PatchModule(held);
            IatPatch::ReleaseModuleReference(held);
            return count;
        }

        // Re-patching an already patched slot returns Patched without a write, so
        // the sweep reports slots covered, not slots newly written.
        int SweepAllModules(int* modulesSeen, int* modulesGone)
        {
            HANDLE snap = INVALID_HANDLE_VALUE;
            for (int attempt = 0; attempt < 5; ++attempt)
            {
                snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
                if (snap != INVALID_HANDLE_VALUE || GetLastError() != ERROR_BAD_LENGTH)
                    break;
            }
            if (snap == INVALID_HANDLE_VALUE)
                return 0;
            const HMODULE user32 = GetModuleHandleW(L"user32.dll");
            int total = 0;
            int seen = 0;
            int gone = 0;
            MODULEENTRY32W entry = {};
            entry.dwSize = sizeof(entry);
            for (BOOL ok = Module32FirstW(snap, &entry); ok; ok = Module32NextW(snap, &entry))
            {
                const HMODULE module = reinterpret_cast<HMODULE>(entry.modBaseAddr);
                if (module == user32)
                    continue;
                const int covered = PatchSnapshotModule(module);
                if (covered < 0)
                {
                    ++gone;
                    continue;
                }
                ++seen;
                total += covered;
            }
            CloseHandle(snap);
            if (modulesSeen)
                *modulesSeen = seen;
            if (modulesGone)
                *modulesGone = gone;
            return total;
        }

        struct DllNotificationData
        {
            ULONG Flags;
            const UNICODE_STRING* FullDllName;
            const UNICODE_STRING* BaseDllName;
            PVOID DllBase;
            ULONG SizeOfImage;
        };
        using FnDllNotification = void(CALLBACK*)(ULONG, const DllNotificationData*, PVOID);
        using FnLdrRegisterDllNotification = LONG(NTAPI*)(ULONG, FnDllNotification, PVOID, PVOID*);

        // Runs under the loader lock: patch only, no logging, no allocation.
        // No loader reference is taken here (the lock is already held, so the
        // module cannot unload underneath this call); the header reads are
        // SEH-guarded in IatPatch regardless.
        void CALLBACK OnDllNotification(ULONG reason, const DllNotificationData* data, PVOID)
        {
            if (reason == 1 /* LDR_DLL_NOTIFICATION_REASON_LOADED */ && data && data->DllBase)
            {
                const HMODULE module = reinterpret_cast<HMODULE>(data->DllBase);
                if (module != GetModuleHandleW(L"user32.dll"))
                    PatchModule(module);
            }
        }
    }

    void InstallNeverActivateHooks()
    {
        if (!s_initialized)
        {
            s_initialized = true;
            s_requested = TestClientFlagEnabled("OPENSHIM_NEVER_ACTIVATE");
            if (!s_requested)
                return; // flag unset: no hooks, no retry
            Log(L"[NOACTIVATE] OPENSHIM_NEVER_ACTIVATE: window never takes foreground or focus (test clients only)\n");

            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&InstallNeverActivateHooks), &s_self);

            s_exe = GetModuleHandleW(nullptr);
            const HMODULE user32 = LoadLibraryW(L"user32.dll");
            void* const hooks[kSlotCount] = {
                reinterpret_cast<void*>(&ShowWindowHook), reinterpret_cast<void*>(&ShowWindowAsyncHook),
                reinterpret_cast<void*>(&SetForegroundWindowHook), reinterpret_cast<void*>(&BringWindowToTopHook),
                reinterpret_cast<void*>(&SetActiveWindowHook), reinterpret_cast<void*>(&SetWindowPosHook),
                reinterpret_cast<void*>(&SwitchToThisWindowHook), reinterpret_cast<void*>(&AllowSetForegroundWindowHook),
                reinterpret_cast<void*>(&CreateWindowExAHook), reinterpret_cast<void*>(&CreateWindowExWHook),
                reinterpret_cast<void*>(&SetFocusHook),
                reinterpret_cast<void*>(&GetActiveWindowHook),
                reinterpret_cast<void*>(&SetWindowLongAHook), reinterpret_cast<void*>(&SetWindowLongWHook)};
            bool resolved = user32 != nullptr;
            for (int i = 0; i < kSlotCount; ++i)
            {
                s_hooks[i] = hooks[i];
                s_real[i] = user32 ? reinterpret_cast<void*>(GetProcAddress(user32, kNames[i])) : nullptr;
                // The hooks that forward to the real function need a target.
                if (!s_real[i] && (i == kShowWindow || i == kShowWindowAsync || i == kSetWindowPos ||
                                   i == kCreateWindowExA || i == kCreateWindowExW || i == kSetFocus ||
                                   i == kGetActiveWindow || i == kSetWindowLongA || i == kSetWindowLongW))
                    resolved = false;
            }
            if (!resolved)
            {
                Log(L"[NOACTIVATE] could not resolve user32 exports; hooks NOT installed\n");
                s_requested = false;
                return;
            }

            if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
            {
                const auto reg = reinterpret_cast<FnLdrRegisterDllNotification>(
                    reinterpret_cast<void*>(GetProcAddress(ntdll, "LdrRegisterDllNotification")));
                if (reg && reg(0, &OnDllNotification, nullptr, &s_notificationCookie) == 0)
                    Log(L"[NOACTIVATE] DLL-notification hook registered for later-loaded modules\n");
                else
                    Log(L"[NOACTIVATE] DLL-notification hook unavailable; relying on periodic sweeps\n");
            }
        }
        if (!s_requested)
            return;

        int modules = 0;
        int gone = 0;
        const int covered = SweepAllModules(&modules, &gone);
        if (InterlockedDecrement(&s_sweepLogBudget) >= 0)
            Log(L"[NOACTIVATE] sweep: %d user32 imports covered across %d modules (%d unloaded before patching)\n",
                covered, modules, gone);
    }
}
