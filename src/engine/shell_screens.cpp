// shell_screens.cpp
// BZR Open Shim - OpenShim's own shell screens: a detour on the shell's
// screen factory that builds registered screens the way stock screens are
// built, plus a small widget kit over the stock cUI constructors.
//
// HOW A STOCK SCREEN IS BUILT (GOG 2.2.301, ShellScreenFactory 0x007C7AD0)
//
//   factory(manager, id):
//     ShellFactoryTick()                 bump the screen-creation counter
//     manager+0x18 = 0
//     screen = new cUI_X                 every one derives from cUI_View and
//                                        starts with the Top Screen ctor
//                                        (UiTopScreenCtor 0x007D0FA0): stock
//                                        background + four border views
//     screen+0x138 = manager             (0x005DF1F0)
//     if alert pending && id != 0x1D:    attach the GameAlert dialog
//        manager+0x24 = manager+0x28 = 0; ShellShowPendingAlert(screen, manager)
//
// The shell later deletes the screen through vtable slot 0 and updates it
// every frame through slot 13 (+0x34, which calls slot 13 on each child).
// cUI_View already implements every slot, so an OpenShim screen is a plain
// 0x144-byte cUI_View with its own copy of the cUI_View vtable in which only
// four slots differ:
//   slot 0  deleting dtor: tells the registered screen it is closing, then
//           runs cUI_View's
//   slot 2  char dispatcher (0x007D2420): offers a typed character to the
//           screen's onChar first, then runs cUI_View's
//   slot 5  OnKey: the stock handler cUI_OptionsParent and cUI_Load share
//           (UiScreenEscBackKey 0x00788E70), which runs Back on Esc
//   slot 13 per-frame update (0x007D37F0): runs cUI_View's, then the
//           screen's tick
//
// Navigation is the stock pair the shell's own buttons use, both __thiscall
// on the manager each screen stores at +0x138: ShellRequestScreen(id) pushes
// id on the history vector, ShellBackScreen() pops it. An OpenShim id on the
// history stack is rebuilt by this detour whenever the shell comes back to
// it, so Back from a stock screen opened over an OpenShim one works too.

#include "shell_screens.h"
#include "boot_stall_log.h"
#include "BZROpenShim.h"
#include "render_profile_runtime.h"
#include "terrain_proxy.h"
#include "soak_telemetry.h"
#include "mode_stress_driver.h"
#include "benchmark_mode.h"
#include "ui_controller.h"
#include "ui_screen_fit.h"

#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"
#include "patches.h"

#include <windows.h>

#include <cstring>
#include <cmath>
#include <filesystem>
#include <string>

namespace BZROpenShim
{
    namespace Hooks
    {
        bool VtableTypeNameMatches(uintptr_t vtableAddress, const char* expectedName);
        void* ResolveOgreProcRaw(const char* name);
    }
}

namespace BZROpenShim::ShellScreens
{
    const ButtonSkin kSkinTopCorner = { "topcorner.png", "topcrnhv.png", "topcrnck.png" };
    const ButtonSkin kSkinToMainMenu = { "tomnoff.png", "tomnon.png", "tomnclk.png" };

    namespace
    {
        constexpr size_t kUiViewVtableSlots = 15;
        constexpr size_t kVtableSlotDeletingDtor = 0;
        constexpr size_t kVtableSlotChar = 2;
        constexpr size_t kVtableSlotOnKey = 5;
        constexpr size_t kVtableSlotUpdate = 13;
        constexpr size_t kScreenManagerOffset = 0x138;
        constexpr size_t kManagerCreatingFlagOffset = 0x18;
        constexpr size_t kManagerAlertByteA = 0x24;
        constexpr size_t kManagerAlertByteB = 0x28;
        constexpr int kAlertDialogScreenId = 0x1D;  // cUI_AlertDlgBox never gets the pending alert
        constexpr size_t kFactoryDetourLen = 10;    // push ebp; mov ebp,esp; push -1; push imm32
        constexpr size_t kMaxScreens = 64; // 33 registered in 1.0.0.85; 32 dropped LanMultiplayer

        using FnFactory = void* (__thiscall*)(void* manager, int id);
        using FnRequest = void(__thiscall*)(void* manager, int id);
        using FnBack = void(__thiscall*)(void* manager);
        using FnTick = void(__cdecl*)();
        using FnShowAlert = void(__cdecl*)(void* screen, void* manager);
        using FnTopScreenCtor = void* (__thiscall*)(void* self);
        using FnDeletingDtor = void* (__thiscall*)(void* self, unsigned flags);
        using FnGameNew = void* (__cdecl*)(size_t size);
        using FnStockUpdate = void(__thiscall*)(void* self);
        using FnStockChar = uint8_t(__thiscall*)(void* self, uint8_t ch);

        uint32_t g_FactoryAddr = 0;
        uint32_t g_RequestAddr = 0;
        uint32_t g_BackAddr = 0;
        uint32_t g_TickAddr = 0;
        uint32_t g_ShowAlertAddr = 0;
        uint32_t g_TopScreenCtorAddr = 0;
        uint32_t g_EscBackKeyAddr = 0;
        uint32_t g_AlertCheckAddr = 0;
        uint32_t g_UiViewVtableAddr = 0;
        const uint8_t* g_AlertPendingFlag = nullptr;
        FnGameNew g_GameNew = nullptr;

        InlineDetour32 g_FactoryDetour = {};
        FnFactory g_FactoryOriginal = nullptr;
        void* g_LastBuiltScreen = nullptr;  // main thread only
        uint32_t g_LastBuiltId = 0;
        FnDeletingDtor g_StockDeletingDtor = nullptr;
        FnStockUpdate g_StockUpdate = nullptr;
        FnStockChar g_StockChar = nullptr;
        bool g_TickFaultLogged = false;
        bool g_CharFaultLogged = false;

        // [0] is the RTTI locator copied from the stock table, so the screen
        // still identifies as cUI_View to anything that checks.
        uintptr_t g_ScreenVtable[1 + kUiViewVtableSlots] = {};

        ScreenDef g_Defs[kMaxScreens] = {};
        size_t g_DefCount = 0;

        struct StockObserver
        {
            uint32_t id;
            StockBuiltFn built;
        };
        constexpr size_t kMaxStockObservers = 16;
        StockObserver g_StockObservers[kMaxStockObservers] = {};
        size_t g_StockObserverCount = 0;

        struct LiveEntry
        {
            uint32_t id;
            void* screen;
            void* panel;
            float scale;
        };
        LiveEntry g_Live[kMaxScreens] = {};

        bool g_Bound = false;
        bool g_BindAttempted = false;
        bool g_DetourInstalled = false;

        // #1408: registration/bind run on the patch thread while the factory
        // hook and screen callbacks run on the main UI thread. One SRWLOCK
        // guards the bind state, the screen-def table and the stock-observer
        // table. It is never held across InstallInlineDetour32 (which takes
        // CodePatchLock, already held by RetryDeferredRuntimeHooks when it
        // registers screens), and callbacks/builds always run on copies
        // taken under the lock, never under it.
        SRWLOCK g_TablesLock = SRWLOCK_INIT;

        void* __fastcall CustomScreenDeletingDtor(void* self, void* /*edx*/, unsigned flags);
        void __fastcall CustomScreenUpdate(void* self, void* /*edx*/);
        uint8_t __fastcall CustomScreenChar(void* self, void* /*edx*/, uint8_t ch);
        void* __fastcall ShellFactoryHook(void* manager, void* /*edx*/, int id);

        // Caller holds g_TablesLock exclusively.
        bool BindShellRowsLocked()
        {
            if (g_BindAttempted)
                return g_Bound;
            g_BindAttempted = true;

            const HookEngine::EngineRow rows[] = {
                { "ShellScreenFactory", &g_FactoryAddr },
                { "ShellRequestScreen", &g_RequestAddr },
                { "ShellBackScreen", &g_BackAddr },
                { "ShellFactoryTick", &g_TickAddr },
                { "ShellShowPendingAlert", &g_ShowAlertAddr },
                { "ShellFactoryAlertCheck", &g_AlertCheckAddr },
                { "UiTopScreenCtor", &g_TopScreenCtorAddr },
                { "UiScreenEscBackKey", &g_EscBackKeyAddr },
                { "UiViewVtable", &g_UiViewVtableAddr },
            };
            if (!HookEngine::BindEngineRows("OpenShim shell screens", rows))
                return false;
            if (!Hooks::VtableTypeNameMatches(g_UiViewVtableAddr, ".?AVcUI_View@@"))
            {
                Log(L"[SHELLUI] cUI_View vtable RTTI mismatch; OpenShim screens stand down\n");
                return false;
            }

            // movzx edx, byte ptr [flag] -- the operand is the alert-pending byte.
            g_AlertPendingFlag = reinterpret_cast<const uint8_t*>(
                static_cast<uintptr_t>(*reinterpret_cast<const uint32_t*>(g_AlertCheckAddr + 3)));

            // Screens are freed by the shell with the game's operator delete,
            // so they are allocated with the game's operator new.
            HMODULE crt = GetModuleHandleW(L"MSVCR120.dll");
            g_GameNew = crt ? reinterpret_cast<FnGameNew>(GetProcAddress(crt, "??2@YAPAXI@Z")) : nullptr;
            if (!g_GameNew)
            {
                Log(L"[SHELLUI] game operator new not found; OpenShim screens stand down\n");
                return false;
            }

            const uintptr_t* stock = reinterpret_cast<const uintptr_t*>(static_cast<uintptr_t>(g_UiViewVtableAddr));
            g_ScreenVtable[0] = stock[-1];
            std::memcpy(&g_ScreenVtable[1], stock, sizeof(uintptr_t) * kUiViewVtableSlots);
            g_StockDeletingDtor = reinterpret_cast<FnDeletingDtor>(stock[kVtableSlotDeletingDtor]);
            g_ScreenVtable[1 + kVtableSlotDeletingDtor] = reinterpret_cast<uintptr_t>(&CustomScreenDeletingDtor);
            g_ScreenVtable[1 + kVtableSlotOnKey] = g_EscBackKeyAddr;
            g_StockUpdate = reinterpret_cast<FnStockUpdate>(stock[kVtableSlotUpdate]);
            g_StockChar = reinterpret_cast<FnStockChar>(stock[kVtableSlotChar]);
            g_ScreenVtable[1 + kVtableSlotUpdate] = reinterpret_cast<uintptr_t>(&CustomScreenUpdate);
            g_ScreenVtable[1 + kVtableSlotChar] = reinterpret_cast<uintptr_t>(&CustomScreenChar);

            g_Bound = g_BzrFn_OverlayCtor && g_BzrFn_LabelCtor && g_BzrFn_ButtonCtor &&
                      g_BzrFn_AddChild && g_BzrFn_SetOnClick && g_BzrFn_SetOnHover;
            if (!g_Bound)
                Log(L"[SHELLUI] stock widget bindings unavailable; OpenShim screens stand down\n");
            return g_Bound;
        }

        bool BindShellRows()
        {
            AcquireSRWLockExclusive(&g_TablesLock);
            const bool bound = BindShellRowsLocked();
            ReleaseSRWLockExclusive(&g_TablesLock);
            return bound;
        }

        bool EnsureFactoryDetour()
        {
            {
                AcquireSRWLockShared(&g_TablesLock);
                const bool installed = g_DetourInstalled;
                ReleaseSRWLockShared(&g_TablesLock);
                if (installed)
                    return true;
            }
            if (!BindShellRows())
                return false;

            // The row's guard has already verified these bytes. The detour
            // install runs WITHOUT g_TablesLock: InstallInlineDetour32 takes
            // CodePatchLock, which RetryDeferredRuntimeHooks already holds
            // on the patch thread when it registers screens, so holding the
            // tables lock across it would invert that order (#1408). The
            // installer is idempotent under CodePatchLock, so two racing
            // callers still install exactly once.
            const uint8_t* live = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(g_FactoryAddr));
            if (!InstallInlineDetour32(g_FactoryDetour, g_FactoryAddr,
                                       reinterpret_cast<void*>(&ShellFactoryHook),
                                       kFactoryDetourLen, live, kFactoryDetourLen,
                                       PublishTrampolineSlot(g_FactoryOriginal)))
            {
                Log(L"[SHELLUI] could not detour the screen factory at 0x%08X\n", g_FactoryAddr);
                return false;
            }
            const bool installed = g_FactoryOriginal != nullptr;
            {
                AcquireSRWLockExclusive(&g_TablesLock);
                g_DetourInstalled = installed;
                ReleaseSRWLockExclusive(&g_TablesLock);
            }
            Log(L"[SHELLUI] screen factory detoured at 0x%08X\n", g_FactoryAddr);
            return installed;
        }

        // Copies under the shared lock: callers invoke build/tick/char/closed
        // callbacks from the copy after releasing it, so a concurrent
        // RegisterScreen can neither tear the def nor deadlock against a
        // callback that registers a screen (#1408).
        bool CopyDef(uint32_t id, ScreenDef& out)
        {
            AcquireSRWLockShared(&g_TablesLock);
            bool found = false;
            for (size_t i = 0; i < g_DefCount; ++i)
            {
                if (g_Defs[i].id == id)
                {
                    out = g_Defs[i];
                    found = true;
                    break;
                }
            }
            ReleaseSRWLockShared(&g_TablesLock);
            return found;
        }

        void SetLive(uint32_t id, void* screen)
        {
            for (auto& entry : g_Live)
            {
                if (entry.id == id)
                {
                    entry.screen = screen;
                    entry.panel = nullptr;
                    entry.scale = 1.0f;
                    return;
                }
            }
            for (auto& entry : g_Live)
            {
                if (entry.id == 0)
                {
                    entry = { id, screen, nullptr, 1.0f };
                    return;
                }
            }
        }

        // The build runs under SEH so a fault in a screen's widget code
        // leaves the shell with a usable (if bare) screen instead of taking
        // the game down inside the factory.
        bool RunBuildGuarded(BuildFn build, void* screen, DWORD& faultCode)
        {
            faultCode = 0;
            __try
            {
                return build(screen);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                faultCode = GetExceptionCode();
                return false;
            }
        }

        void* CreateCustomScreen(void* manager, const ScreenDef& def, int id)
        {
            reinterpret_cast<FnTick>(static_cast<uintptr_t>(g_TickAddr))();
            *(reinterpret_cast<uint8_t*>(manager) + kManagerCreatingFlagOffset) = 0;
            Log(L"[SHELLUI] creating screen %hs (id 0x%08X)\n", def.name, def.id);

            void* memory = g_GameNew(kUiViewSize);
            if (!memory)
                return nullptr;
            std::memset(memory, 0, kUiViewSize);
            void* screen = reinterpret_cast<FnTopScreenCtor>(static_cast<uintptr_t>(g_TopScreenCtorAddr))(memory);
            *reinterpret_cast<uintptr_t*>(screen) = reinterpret_cast<uintptr_t>(&g_ScreenVtable[1]);
            *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(screen) + kScreenManagerOffset) = manager;
            SetLive(def.id, screen);

            if (def.build)
            {
                DWORD fault = 0;
                if (!RunBuildGuarded(def.build, screen, fault))
                {
                    if (fault)
                        Log(L"[SHELLUI] %hs build faulted (0x%08X); screen left bare\n", def.name, fault);
                    else
                        Log(L"[SHELLUI] %hs build incomplete; screen left as built\n", def.name);
                }
            }

            if (*g_AlertPendingFlag && id != kAlertDialogScreenId)
            {
                *(reinterpret_cast<uint8_t*>(manager) + kManagerAlertByteA) = 0;
                *(reinterpret_cast<uint8_t*>(manager) + kManagerAlertByteB) = 0;
                reinterpret_cast<FnShowAlert>(static_cast<uintptr_t>(g_ShowAlertAddr))(screen, manager);
            }
            return screen;
        }

        bool RunStockObserverGuarded(StockBuiltFn built, void* screen, DWORD& faultCode)
        {
            faultCode = 0;
            __try
            {
                built(screen);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                faultCode = GetExceptionCode();
                return false;
            }
        }

        void NotifyStockObservers(void* screen, int id)
        {
            if (!screen)
                return;
            // Snapshot the matching observers under the lock; the callbacks
            // run after releasing it, so one that registers a screen or an
            // observer cannot deadlock against the table it was read from
            // (#1408).
            StockBuiltFn matching[kMaxStockObservers] = {};
            size_t matchingCount = 0;
            AcquireSRWLockShared(&g_TablesLock);
            for (size_t i = 0; i < g_StockObserverCount; ++i)
            {
                if (g_StockObservers[i].id == static_cast<uint32_t>(id))
                    matching[matchingCount++] = g_StockObservers[i].built;
            }
            ReleaseSRWLockShared(&g_TablesLock);
            for (size_t i = 0; i < matchingCount; ++i)
            {
                DWORD fault = 0;
                if (!RunStockObserverGuarded(matching[i], screen, fault))
                    Log(L"[SHELLUI] observer for stock screen 0x%X faulted (0x%08X); screen left as built\n",
                        static_cast<uint32_t>(id), fault);
            }
        }

        void* __fastcall ShellFactoryHook(void* manager, void* /*edx*/, int id)
        {
            NoteBootDone();
            // First main-thread seam with a live Ogre Root on the menus.
            InstallFrameCaptureListener();
            // Before any screen (the main menu first) asks for an OpenShim
            // texture or the TRO banner movie by bare name.
            EnsureOpenShimUiResourceLocation();
            // ResourceGroupManager installers latched by the patch thread;
            // the factory hook is a main-thread seam (#1409).
            RunPendingOgreInstallersOnMainThread();
            SoakTelemetryRenderTick();
            ModeStressRenderTick();
            Benchmark::RenderTick();
            UiControllerRenderTick();
            ScreenDef def{};
            const bool custom = CopyDef(static_cast<uint32_t>(id), def);
            void* screen = custom ? CreateCustomScreen(manager, def, id) : g_FactoryOriginal(manager, id);
            if (!custom)
                NotifyStockObservers(screen, id);
            g_LastBuiltScreen = screen;
            g_LastBuiltId = static_cast<uint32_t>(id);
            return screen;
        }

        bool DefForScreen(void* self, ScreenDef& out)
        {
            for (const auto& entry : g_Live)
                if (entry.screen == self && entry.id != 0)
                    return CopyDef(entry.id, out);
            return false;
        }

        // The callbacks run under SEH, as the build does: a fault logs once
        // and the frame continues rather than taking the game down.
        bool RunTickGuarded(TickFn tick, void* screen, DWORD& faultCode)
        {
            faultCode = 0;
            __try
            {
                tick(screen);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                faultCode = GetExceptionCode();
                return false;
            }
        }

        bool RunCharGuarded(CharFn onChar, void* screen, uint8_t ch, bool& consumed, DWORD& faultCode)
        {
            faultCode = 0;
            consumed = false;
            __try
            {
                consumed = onChar(screen, ch);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                faultCode = GetExceptionCode();
                return false;
            }
        }

        void __fastcall CustomScreenUpdate(void* self, void* /*edx*/)
        {
            g_StockUpdate(self);
            ScreenDef def{};
            if (!DefForScreen(self, def) || !def.tick)
                return;
            DWORD fault = 0;
            if (!RunTickGuarded(def.tick, self, fault) && !g_TickFaultLogged)
            {
                g_TickFaultLogged = true;
                Log(L"[SHELLUI] %hs tick faulted (0x%08X); further faults are not logged\n",
                    def.name, fault);
            }
        }

        uint8_t __fastcall CustomScreenChar(void* self, void* /*edx*/, uint8_t ch)
        {
            ScreenDef def{};
            if (DefForScreen(self, def) && def.onChar)
            {
                bool consumed = false;
                DWORD fault = 0;
                if (!RunCharGuarded(def.onChar, self, ch, consumed, fault))
                {
                    if (!g_CharFaultLogged)
                    {
                        g_CharFaultLogged = true;
                        Log(L"[SHELLUI] %hs char handler faulted (0x%08X); further faults are not logged\n",
                            def.name, fault);
                    }
                }
                else if (consumed)
                    return 1;
            }
            return g_StockChar(self, ch);
        }

        void* __fastcall CustomScreenDeletingDtor(void* self, void* /*edx*/, unsigned flags)
        {
            for (auto& entry : g_Live)
            {
                if (entry.screen != self)
                    continue;
                entry.screen = nullptr;
                entry.panel = nullptr;
                ScreenDef def{};
                if (CopyDef(entry.id, def))
                {
                    Log(L"[SHELLUI] closing screen %hs\n", def.name);
                    if (def.closed)
                        def.closed(self);
                }
            }
            return g_StockDeletingDtor(self, flags);
        }

        void* ScreenManager(void* screen)
        {
            if (!screen)
                return nullptr;
            return *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(screen) + kScreenManagerOffset);
        }

        void __cdecl ButtonHoverNoop(void* /*param*/)
        {
        }

        void* AllocWidget(size_t size)
        {
            void* memory = g_GameNew ? g_GameNew(size) : nullptr;
            if (memory)
                std::memset(memory, 0, size);
            return memory;
        }

        struct ClientExtent { LONG width = 0, height = 0; };
        BOOL CALLBACK ReadClientExtent(HWND window, LPARAM param)
        {
            DWORD process = 0;
            GetWindowThreadProcessId(window, &process);
            RECT rect{};
            if (process == GetCurrentProcessId() && IsWindowVisible(window) && GetClientRect(window, &rect))
            {
                auto& best = *reinterpret_cast<ClientExtent*>(param);
                if (static_cast<int64_t>(rect.right) * rect.bottom > static_cast<int64_t>(best.width) * best.height)
                    best = {rect.right, rect.bottom};
            }
            return TRUE;
        }

        int FloatBits(float value)
        {
            int bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            return bits;
        }
    }

    bool IsAvailable()
    {
        return BindShellRows();
    }

    bool RegisterScreen(const ScreenDef& def)
    {
        if (!EnsureFactoryDetour())
            return false;
        // Duplicate/capacity check and append are one critical section: two
        // racing registrants used to double-increment past the table (#1408).
        int outcome = 0; // 0 added, 1 duplicate, 2 table full, 3 id below range
        {
            AcquireSRWLockExclusive(&g_TablesLock);
            bool duplicate = false;
            for (size_t i = 0; i < g_DefCount; ++i)
                if (g_Defs[i].id == def.id)
                    duplicate = true;
            if (duplicate)
                outcome = 1;
            else if (def.id < kCustomScreenIdBase)
                outcome = 3;
            else if (g_DefCount >= kMaxScreens)
                outcome = 2;
            else
                g_Defs[g_DefCount++] = def;
            ReleaseSRWLockExclusive(&g_TablesLock);
        }
        if (outcome == 1)
            return true;
        if (outcome != 0)
        {
            Log(L"[SHELLUI] cannot register screen %hs (id 0x%08X): %ls\n", def.name, def.id,
                outcome == 3 ? L"id below the custom range" : L"screen table full");
            return false;
        }
        Log(L"[SHELLUI] registered screen %hs (id 0x%08X)\n", def.name, def.id);
        return true;
    }

    bool ObserveStockScreen(uint32_t stockId, StockBuiltFn built)
    {
        if (!built || stockId >= kCustomScreenIdBase || !EnsureFactoryDetour())
            return false;
        int outcome = 0; // 0 added, 1 duplicate, 2 table full
        {
            AcquireSRWLockExclusive(&g_TablesLock);
            bool duplicate = false;
            for (size_t i = 0; i < g_StockObserverCount; ++i)
                if (g_StockObservers[i].id == stockId && g_StockObservers[i].built == built)
                    duplicate = true;
            if (duplicate)
                outcome = 1;
            else if (g_StockObserverCount >= kMaxStockObservers)
                outcome = 2;
            else
                g_StockObservers[g_StockObserverCount++] = { stockId, built };
            ReleaseSRWLockExclusive(&g_TablesLock);
        }
        if (outcome == 1)
            return true;
        if (outcome == 2)
        {
            Log(L"[SHELLUI] cannot observe stock screen 0x%X: observer table full\n", stockId);
            return false;
        }
        Log(L"[SHELLUI] observing stock screen 0x%X\n", stockId);
        return true;
    }

    bool RequestScreen(void* fromScreen, uint32_t id)
    {
        void* manager = ScreenManager(fromScreen);
        AcquireSRWLockShared(&g_TablesLock);
        const bool bound = g_Bound;
        ReleaseSRWLockShared(&g_TablesLock);
        if (!bound || !manager)
            return false;
        reinterpret_cast<FnRequest>(static_cast<uintptr_t>(g_RequestAddr))(manager, static_cast<int>(id));
        return true;
    }

    bool Back(void* fromScreen)
    {
        void* manager = ScreenManager(fromScreen);
        AcquireSRWLockShared(&g_TablesLock);
        const bool bound = g_Bound;
        ReleaseSRWLockShared(&g_TablesLock);
        if (!bound || !manager)
            return false;
        reinterpret_cast<FnBack>(static_cast<uintptr_t>(g_BackAddr))(manager);
        return true;
    }

    void* LiveScreen(uint32_t id)
    {
        for (const auto& entry : g_Live)
            if (entry.id == id)
                return entry.screen;
        return nullptr;
    }

    uint32_t BuiltScreenId(void* screen)
    {
        return screen && screen == g_LastBuiltScreen ? g_LastBuiltId : 0;
    }

    void* AddPanel(void* container, void* layoutParent, const char* name, const Rect& r,
                   const char* texture, uint32_t flags)
    {
        if (!container || !g_Bound)
            return nullptr;
        void* memory = AllocWidget(kUiViewSize);
        if (!memory)
            return nullptr;
        Rect fitted = r;
        LiveEntry* owner = nullptr;
        for (auto& entry : g_Live)
            if (entry.screen == container &&
                (entry.id == kOptionsHubScreenId ||
                 (entry.id >= kOptionsCategoryScreenIdBase && entry.id < kOptionsCategoryScreenIdBase + kOptionsCategoryScreenIdCount)))
                owner = &entry;
        if (owner && !layoutParent && (flags & 0x40))
        {
            float width = 0, height = 0;
            if (ClientSize(width, height))
            {
                owner->scale = UiScreenFit::Calculate(width, height).RelativeToHeight(height);
                fitted = {r.x * owner->scale, (1080.0f - r.h * owner->scale) * .5f,
                          r.w * owner->scale, r.h * owner->scale};
            }
        }
        else
        {
            const float scale = WidgetLayoutScale(layoutParent);
            fitted = {r.x * scale, r.y * scale, r.w * scale, r.h * scale};
        }
        void* view = g_BzrFn_OverlayCtor(memory, name, fitted.x, fitted.y, fitted.w, fitted.h, flags, layoutParent, 0);
        if (!view)
            return nullptr;
        if (g_BzrFn_UiSetActive)
            g_BzrFn_UiSetActive(view, 1);
        if (texture && *texture && g_BzrFn_SetTextureOff)
            g_BzrFn_SetTextureOff(view, texture);
        g_BzrFn_AddChild(container, view, 0);
        if (owner) owner->panel = view;
        return view;
    }

    void* AddLabel(void* container, void* layoutParent, const char* name, const Rect& r,
                   const char* text, uint32_t flags)
    {
        if (!container || !g_Bound)
            return nullptr;
        void* memory = AllocWidget(kUiTextSize);
        if (!memory)
            return nullptr;
        const float scale = WidgetLayoutScale(layoutParent);
        void* label = g_BzrFn_LabelCtor(memory, name, r.x * scale, r.y * scale, r.w * scale, r.h * scale,
                                      flags, layoutParent, 0);
        if (!label)
            return nullptr;
        g_BzrFn_AddChild(container, label, 0);
        // Native fonts already use min(viewport width/640, height/480).
        // Unlike view bounds they therefore already follow this 4:3 fit;
        // applying the layout correction again would shrink the text twice.
        SetLabelText(label, text);
        if (g_BzrFn_UiSetActive)
            g_BzrFn_UiSetActive(label, 1);
        return label;
    }

    static bool ReflowPanelGuarded(void* panel, const Rect& rect, uint32_t argb, uint32_t reflow)
    {
        __try
        {
            auto* bytes = static_cast<uint8_t*>(panel);
            // Released cUI_View ctor: original design bounds +0xEC; RGBA
            // ColourValue +0x104. Its reflow recalculates the actual viewport
            // bounds and updates the owned ManualObject's existing section.
            std::memcpy(bytes + 0xEC, &rect, sizeof(rect));
            // This stock DX11 UI material applies the native BGRA correction
            // to Ogre-generated ManualObject colors too. Compensate only our
            // owned preview producer; leave shared materials/shaders intact.
            const float rgba[] = {(argb & 255) / 255.0f, ((argb >> 8) & 255) / 255.0f,
                                  ((argb >> 16) & 255) / 255.0f, (argb >> 24) / 255.0f};
            std::memcpy(bytes + 0x104, rgba, sizeof(rgba));
            reinterpret_cast<void(__thiscall*)(void*)>(reflow)(panel);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    bool SetPanelRectColor(void* panel, const Rect& rect, uint32_t argb)
    {
        if (!IsCompatibleGameVersion() ||
            RenderProfiles::IdentifyActiveRenderSystem() != 1) return false;
        static uint32_t reflow = 0;
        static const bool bound = [] {
            const HookEngine::EngineRow rows[] = {{"UiViewReflow", &reflow}};
            return HookEngine::BindEngineRows("UI preview quad", rows);
        }();
        if (!bound || !panel || !std::isfinite(rect.x) || !std::isfinite(rect.y) ||
            !std::isfinite(rect.w) || !std::isfinite(rect.h) || rect.w <= 0 || rect.h <= 0 ||
            rect.x < -65535 || rect.y < -65535 || rect.x + rect.w > 65535 || rect.y + rect.h > 65535)
            return false;
        const float scale = WidgetLayoutScale(panel);
        const Rect fitted{rect.x * scale, rect.y * scale, rect.w * scale, rect.h * scale};
        return ReflowPanelGuarded(panel, fitted, argb, reflow);
    }

    namespace
    {
        using SliderCtor=void*(__thiscall*)(void*,const char*,float,float,float,float,uint32_t,void*);
        using SliderSet=void(__thiscall*)(void*,float);
        using SliderGet=float(__thiscall*)(void*);
        uint32_t g_SliderCtor=0,g_SliderSet=0,g_SliderGet=0;
    }
    bool SlidersAvailable()
    {
        static int bound=0;
        if(!bound)
        {
            const HookEngine::EngineRow rows[]={{"UiSliderCtor",&g_SliderCtor},{"UiSliderSetValue",&g_SliderSet},{"UiSliderValue",&g_SliderGet}};
            bound=HookEngine::BindEngineRows("Menu RGB sliders",rows)?1:-1;
        }
        return bound>0;
    }
    void* AddSlider(void* container,void* layoutParent,const char* name,const Rect& rect,float maximum,float value)
    {
        if(!container||!g_Bound||!SlidersAvailable()||!std::isfinite(maximum)||maximum<=0||maximum>255||
            !std::isfinite(value)||value<0||value>maximum)return nullptr;
        void* memory=AllocWidget(0x164); // released constructor call sites allocate this exact size
        if(!memory)return nullptr;
        const float scale=WidgetLayoutScale(layoutParent);
        void* slider=reinterpret_cast<SliderCtor>(g_SliderCtor)(memory,name,rect.x*scale,rect.y*scale,rect.w*scale,rect.h*scale,kControlFlags,layoutParent);
        if(!slider)return nullptr;
        *reinterpret_cast<float*>(static_cast<uint8_t*>(slider)+0x14C)=maximum;
        reinterpret_cast<SliderSet>(g_SliderSet)(slider,value);
        g_BzrFn_AddChild(container,slider,0);
        if(g_BzrFn_UiSetActive)g_BzrFn_UiSetActive(slider,1);
        return slider;
    }
    bool SetSliderValue(void* slider,float value)
    {
        if(!slider||!SlidersAvailable()||!std::isfinite(value)||value<0||value>255)return false;
        reinterpret_cast<SliderSet>(g_SliderSet)(slider,value);return true;
    }
    float SliderValue(void* slider)
    {
        return slider&&SlidersAvailable()?reinterpret_cast<SliderGet>(g_SliderGet)(slider):-1;
    }

    void* AddButton(void* container, void* layoutParent, const char* name, const Rect& r,
                    const char* text, const ButtonSkin& skin, float textScale,
                    float textOffset, void(__cdecl* onClick)(), HoverFn onHover)
    {
        if (!container || !g_Bound)
            return nullptr;
        void* memory = AllocWidget(kUiButtonSize);
        if (!memory)
            return nullptr;
        const float scale = WidgetLayoutScale(layoutParent);
        void* button = g_BzrFn_ButtonCtor(memory, name, r.x * scale, r.y * scale, r.w * scale, r.h * scale,
                                        kControlFlags, layoutParent, FloatBits(textOffset * scale), 0);
        if (!button)
            return nullptr;
        if (skin.off && g_BzrFn_SetTextureOff) g_BzrFn_SetTextureOff(button, skin.off);
        if (skin.over && g_BzrFn_SetTextureOver) g_BzrFn_SetTextureOver(button, skin.over);
        if (skin.on && g_BzrFn_SetTextureOn) g_BzrFn_SetTextureOn(button, skin.on);
        if (g_BzrFn_SetButtonLabel)
            g_BzrFn_SetButtonLabel(button, text ? text : "");
        if (g_BzrFn_SetButtonTextScale)
            g_BzrFn_SetButtonTextScale(button, textScale);
        // The shell calls a child button's hover and click slots unchecked.
        g_BzrFn_SetOnClick(button, reinterpret_cast<void*>(onClick));
        g_BzrFn_SetOnHover(button, onHover ? reinterpret_cast<void*>(onHover)
                                           : reinterpret_cast<void*>(&ButtonHoverNoop));
        g_BzrFn_AddChild(container, button, 0);
        // The ctor leaves the button input-inactive until SetActive runs, as
        // every injected button in this codebase has found.
        if (g_BzrFn_UiSetActive)
            g_BzrFn_UiSetActive(button, 1);
        return button;
    }

    bool ClientSize(float& width, float& height)
    {
        ClientExtent extent;
        EnumWindows(ReadClientExtent, reinterpret_cast<LPARAM>(&extent));
        if (extent.width <= 0 || extent.height <= 0) return false;
        width = static_cast<float>(extent.width);
        height = static_cast<float>(extent.height);
        return true;
    }

    float WidgetLayoutScale(void* widget)
    {
        __try
        {
            for (int depth = 0; widget && depth < 16; ++depth)
            {
                for (const auto& entry : g_Live)
                    if (entry.screen && entry.panel == widget) return entry.scale;
                widget = *reinterpret_cast<void**>(static_cast<uint8_t*>(widget) + 0x13C);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        return 1.0f;
    }

    float ActiveLayoutScale()
    {
        for (const auto& entry : g_Live)
            if (entry.screen && entry.panel) return entry.scale;
        return 1.0f;
    }

    bool CursorDesignPoint(float& x, float& y)
    {
        HWND window = GetForegroundWindow();
        POINT cursor = {};
        RECT client = {};
        if (!window || !GetCursorPos(&cursor) || !ScreenToClient(window, &cursor) ||
            !GetClientRect(window, &client) || client.bottom <= 0)
            return false;
        const float contentScale = ActiveLayoutScale();
        const float scale = static_cast<float>(client.bottom) / 1080.0f * contentScale;
        const float offsetX = (static_cast<float>(client.right) - 1440.0f * scale) * 0.5f;
        const float offsetY = (static_cast<float>(client.bottom) - 1080.0f * scale) * 0.5f;
        x = (static_cast<float>(cursor.x) - offsetX) / scale;
        y = (static_cast<float>(cursor.y) - offsetY) / scale;
        return true;
    }

    void SetLabelText(void* label, const char* text)
    {
        if (!label || !g_BzrFn_SetTooltip)
            return;
        g_BzrFn_SetTooltip(label, text ? text : "");
        if (g_BzrFn_LabelState)
            g_BzrFn_LabelState(label, reinterpret_cast<void*>(1));
    }

    namespace
    {
        std::filesystem::path GameDirectory()
        {
            wchar_t modulePath[MAX_PATH] = {};
            const DWORD length = GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
            if (length == 0 || length >= MAX_PATH)
                return {};
            return std::filesystem::path(modulePath).parent_path();
        }
    }

    bool IsTextureDeployed(const char* textureName)
    {
        if (!textureName || !*textureName)
            return false;
        const std::filesystem::path gameDir = GameDirectory();
        if (gameDir.empty())
            return false;
        std::error_code ec;
        // openshim\ui is the home since the move, but a file there counts only
        // once Ogre can find it by bare name. The legacy folder is still
        // accepted for one release so an install the new DLL reaches before
        // its installer or asset sync does keeps its art.
        if (EnsureOpenShimUiResourceLocation() &&
            std::filesystem::exists(gameDir / "openshim" / "ui" / textureName, ec) && !ec)
            return true;
        ec.clear();
        const std::filesystem::path legacy =
            gameDir / "BZ_ASSETS_CORE" / "common" / "ui" / "CustomWidgets" / textureName;
        return std::filesystem::exists(legacy, ec) && !ec;
    }

    bool EnsureOpenShimUiResourceLocation()
    {
        static bool s_Registered = false;
        static bool s_Usable = false;
        static bool s_LoggedMissingDir = false;
        static bool s_LoggedResolveFailure = false;
        if (s_Registered)
            return s_Usable;

        const std::filesystem::path gameDir = GameDirectory();
        if (gameDir.empty())
            return false;
        const std::filesystem::path uiDir = gameDir / "openshim" / "ui";
        std::error_code ec;
        if (!std::filesystem::is_directory(uiDir, ec))
        {
            // The asset sync may still create it later in this session, so
            // this is retried on the next call rather than given up on.
            if (!s_LoggedMissingDir)
            {
                s_LoggedMissingDir = true;
                Log(L"[SHELLUI] %ls not found; OpenShim UI images resolve only from the legacy folder\n",
                    uiDir.c_str());
            }
            return false;
        }

        using FnGetResourceGroupManager = void*(__cdecl*)();
        using FnAddResourceLocation = void(__thiscall*)(void*, const std::string&, const std::string&,
                                                        const std::string&, bool, bool);
        auto getResourceGroupManager = reinterpret_cast<FnGetResourceGroupManager>(
            Hooks::ResolveOgreProcRaw("?getSingletonPtr@ResourceGroupManager@Ogre@@SAPAV12@XZ"));
        auto addResourceLocation = reinterpret_cast<FnAddResourceLocation>(
            Hooks::ResolveOgreProcRaw(
                "?addResourceLocation@ResourceGroupManager@Ogre@@QAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@00_N1@Z"));
        if (!getResourceGroupManager || !addResourceLocation)
        {
            if (!s_LoggedResolveFailure)
            {
                s_LoggedResolveFailure = true;
                Log(L"[SHELLUI] openshim\\ui resource location: Ogre exports unresolved "
                    L"(getSingletonPtr=%hs addResourceLocation=%hs)\n",
                    getResourceGroupManager ? "ok" : "null",
                    addResourceLocation ? "ok" : "null");
            }
            return false;
        }

        // Same group the engine's own bare-name lookups use: widget textures
        // and the banner movie (SetMovie FUN_007d3850 calls
        // OgreTheoraVideoManager::createClip with DEFAULT_RESOURCE_GROUP_NAME).
        const std::string dir = uiDir.string();
        const std::string type = "FileSystem";
        const std::string group = "General";
        try
        {
            void* manager = getResourceGroupManager();
            if (!manager)
                return false;  // Ogre not up yet; retried on the next call.
            addResourceLocation(manager, dir, type, group, false, false);
        }
        catch (...)
        {
            // Same reasoning as the lobby flag preview location: Ogre throws
            // across a toolset boundary (MSVC120 vs v143). Give up for the
            // session rather than throwing on every texture probe.
            s_Registered = true;
            Log(L"[SHELLUI] openshim\\ui resource location: addResourceLocation threw dir=%hs group=%hs\n",
                dir.c_str(), group.c_str());
            return false;
        }

        s_Registered = true;
        s_Usable = true;
        Log(L"[SHELLUI] registered OpenShim UI resource location dir=%hs group=%hs\n",
            dir.c_str(), group.c_str());
        return true;
    }
}
