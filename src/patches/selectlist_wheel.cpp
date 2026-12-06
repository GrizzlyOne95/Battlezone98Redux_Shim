// Mouse wheel scrolls the hovered shell list (Instant Action, custom campaign,
// load/save and other cUI_Selectlist lists).
//
// Stock routes WM_MOUSEWHEEL through the UI root (0x00918320) to the active
// screen's wheel slot (+0x0C). Every screen except cUI_Multiplayer_Create
// keeps cUI_View's handler (0x007D23B0), which only forwards the delta to its
// children. cUI_Selectlist inherits that same handler, so a list never
// scrolls: only Create Game overrides the slot (0x00799770) and scrolls its
// own map list, never forwarding to children.
//
// This file replaces slot 3 of the cUI_Selectlist class vtable (0x008A08B0)
// with a handler that, when the list is visible and the stored cursor
// position (root +0x1C/+0x20, the same ints the mouse-down hit test uses) is
// inside its rect, calls the stock ScrollUp (0x007CB500) / ScrollDown
// (0x007CB540) once per 120-unit notch. Anything else falls through to the
// stock handler. Create Game is untouched: its override never reaches a list.
//
// Config: [General] MissionListWheelScroll (default 1);
// OPENSHIM_DISABLE_MISSION_LIST_WHEEL_SCROLL=1 turns it off.
#include "selectlist_wheel.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "shim_log.h"

#include <Windows.h>

#include <cstdint>

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "SelectlistWheel";

        constexpr uint32_t kWheelSlotOffset = 0x0C;  // vtable slot 3
        constexpr uint32_t kViewRectX = 0x04;        // floats, screen space
        constexpr uint32_t kViewRectY = 0x08;
        constexpr uint32_t kViewRectW = 0x0C;
        constexpr uint32_t kViewRectH = 0x10;
        constexpr uint32_t kViewVisible = 0xE9;      // byte, read by 0x007D3360
        constexpr uint32_t kRootMouseX = 0x1C;       // ints, stored by 0x007C6290
        constexpr uint32_t kRootMouseY = 0x20;
        constexpr int kWheelNotch = 120;
        constexpr int kMaxStepsPerEvent = 10;

        using FnWheel = bool(__fastcall*)(void* self, void* edx, int delta);
        using FnScroll = void(__fastcall*)(void* self, void* edx);

        uint32_t g_SelectlistVtable = 0;
        uint32_t g_StockWheelAddr = 0;
        uint32_t g_ScrollUpAddr = 0;
        uint32_t g_ScrollDownAddr = 0;
        uint32_t g_RootGlobal = 0;
        bool g_Installed = false;

        template <typename T>
        T Field(const void* base, uint32_t offset)
        {
            return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(base) + offset);
        }

        // 1 = scrolled, 0 = not for this list, -1 = faulted.
        int TryScrollHovered(void* self, int delta)
        {
            __try
            {
                if (!Field<uint8_t>(self, kViewVisible))
                    return 0;
                const void* root = *reinterpret_cast<void* const*>(static_cast<uintptr_t>(g_RootGlobal));
                if (!root)
                    return 0;
                const float x = static_cast<float>(Field<int>(root, kRootMouseX));
                const float y = static_cast<float>(Field<int>(root, kRootMouseY));
                const float left = Field<float>(self, kViewRectX);
                const float top = Field<float>(self, kViewRectY);
                // Same inclusive test as the stock hit test 0x007D2810.
                if (x < left || x > left + Field<float>(self, kViewRectW) ||
                    y < top || y > top + Field<float>(self, kViewRectH))
                    return 0;

                int steps = (delta < 0 ? -delta : delta) / kWheelNotch;
                if (steps < 1)
                    steps = 1;
                if (steps > kMaxStepsPerEvent)
                    steps = kMaxStepsPerEvent;
                const FnScroll scroll = reinterpret_cast<FnScroll>(
                    static_cast<uintptr_t>(delta > 0 ? g_ScrollUpAddr : g_ScrollDownAddr));
                for (int i = 0; i < steps; ++i)
                    scroll(self, nullptr);
                return 1;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        bool __fastcall SelectlistWheelHook(void* self, void* edx, int delta)
        {
            if (self && delta != 0)
            {
                const int result = TryScrollHovered(self, delta);
                if (result > 0)
                    return true;
                if (result < 0)
                {
                    static bool s_logged = false;
                    if (!s_logged)
                    {
                        s_logged = true;
                        LogShimA(LogLevel::Warn, kComponent,
                                 "[SelectlistWheel] scroll faulted; passing the wheel to the stock handler");
                    }
                }
            }
            return reinterpret_cast<FnWheel>(static_cast<uintptr_t>(g_StockWheelAddr))(self, edx, delta);
        }

        // Default ON: only an explicit off (env or ini) disables it.
        bool ShouldEnable()
        {
            if (EnvFlagEnabled("OPENSHIM_DISABLE_MISSION_LIST_WHEEL_SCROLL"))
                return false;
            bool enabled = true;
            return !TryGetUserConfigBool("General", "MissionListWheelScroll", enabled) || enabled;
        }
    }

    void InitializeSelectlistWheel()
    {
        if (g_Installed || !ShouldEnable())
            return;

        const HookEngine::EngineRow rows[] = {
            {"SelectlistVtable", &g_SelectlistVtable},
            {"UiViewOnWheel", &g_StockWheelAddr},
            {"ResDropListScrollUp", &g_ScrollUpAddr},
            {"ResDropListScrollDown", &g_ScrollDownAddr},
            {"UiPerfShellWrapperGlobal", &g_RootGlobal},
        };
        if (!HookEngine::BindEngineRows("SelectlistWheel", rows))
            return;  // BindEngineRows logged the reason once.

        if (!Hooks::VtableTypeNameMatches(g_SelectlistVtable, ".?AVcUI_Selectlist@@"))
        {
            LogShimA(LogLevel::Warn, kComponent, "[SelectlistWheel] stands down: vtable 0x%08X is not cUI_Selectlist",
                     g_SelectlistVtable);
            return;
        }

        const uintptr_t slot = static_cast<uintptr_t>(g_SelectlistVtable) + kWheelSlotOffset;
        void* current = nullptr;
        __try
        {
            current = *reinterpret_cast<void**>(slot);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            current = nullptr;
        }
        void* const hook = reinterpret_cast<void*>(SelectlistWheelHook);
        if (current != hook && current != reinterpret_cast<void*>(static_cast<uintptr_t>(g_StockWheelAddr)))
        {
            LogShimA(LogLevel::Warn, kComponent,
                     "[SelectlistWheel] stands down: wheel slot 0x%08X holds 0x%08X, expected 0x%08X",
                     static_cast<uint32_t>(slot), static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)),
                     g_StockWheelAddr);
            return;
        }
        if (current != hook && !Hooks::WritePointerValue(slot, hook))
        {
            LogShimA(LogLevel::Warn, kComponent, "[SelectlistWheel] stands down: could not write the wheel slot");
            return;
        }
        g_Installed = true;
        LogShimA(LogLevel::Info, kComponent, "[SelectlistWheel] installed: cUI_Selectlist wheel slot 0x%08X hooked",
                 static_cast<uint32_t>(slot));
    }
}
