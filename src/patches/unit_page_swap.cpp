// unit_page_swap.cpp
// BZR Open Shim - [Gameplay] ExtendedUnitCap, page 2 of the unit list (Alt).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Ported from OpenShim-Extended (psycho37089/OpenShim-Extended, 1.0.0.91 and
// later). Engine facts (GOG 2.2.301 decompile, battlezone98redux.exe-6777ca):
//   * Team+0 is the team slot array, one object pointer per slot, 0 = empty.
//     Team::SetSlot FUN_005e0f50 is `*(team + index*4) = value`; GetSlot
//     0x005E0F70 reads one back; FirstEmptySlot 0x005E0F90 scans a range.
//     ControlPanel::Render (FUN_004a08e0.c ~line 1667) draws the open unit
//     list by calling GetSlot for every index of the range, so swapping the
//     array is enough for the panel to draw the other page.
//   * GameObject::SetTeam FUN_004db650 picks the slot (FirstEmptySlot over
//     the class range +0x13C/+0x140) and stores it at +0x178, -1 when the
//     range is full; the destructor FUN_004db780 only clears the array entry
//     when +0x178 != -1. teamSlot -1 is therefore a native engine state, and
//     this patch keeps +0x178 and the array consistent:
//       - a unit taken off the panel gets +0x178 = -1, so its death cannot
//         free an entry that now belongs to the other page's unit;
//       - a unit put on the panel gets its new index in +0x178.
//   * Craft::Simulate FUN_004ab380 re-claims a free slot for any slotless
//     craft every tick (CraftSlotReclaimFirstEmptySlotCall). While page 2 is
//     shown, that call answers -1 for the swapped ranges so the parked page-1
//     units cannot fill the page's gaps; otherwise it is a pass-through.
//
// Differences from the fork:
//   * The key. The game reads its keyboard from WM_KEYDOWN/UP drained by its
//     own PeekMessageA loop (FUN_00619be0), not only through the window
//     procedure, so a WndProc-only swallow still let the stock ALT command
//     see every press. Both paths are filtered here (as quicksave.cpp and
//     hud_visibility.cpp do), and plain Alt is taken only while the panel's
//     ALT row holds no command (AltCommand 0, stock "No Action"), a second
//     page exists and no text field has focus, and the page flips on the
//     key-up only when no other key or mouse button came while Alt was held
//     (Alt+click and other chords never flip). Every other Alt reaches the
//     game unchanged.
//   * Runs where ExtendedUnitCap is active: single player, or a co-op map
//     whose host turned it on (CoopGameplay). Each machine swaps only its
//     own team's panel and its own objects' teamSlot; no peer mirrors the
//     slot array, so nothing here is sent or needs to match. Any other
//     network game keeps the stock single page.
//   * Turning the feature off, or leaving single player, restores page 1.
//   * The category menu reads "Offense 1/2" / "Offense 2/2"
//     (offense_overflow.cpp CategoryLabelDecide asks CategoryPage).

#include "unit_page_swap.h"

#include "bzr_hooks_internal.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "hud_gauge_overlay.h"
#include "hud_visibility.h"
#include "iat_patch.h"
#include "live_object_gate.h"
#include "openshim_events.h"
#include "openshim_l10n_text.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

using BZROpenShim::L10n::ShimText;

namespace BZROpenShim::UnitPageSwap
{
    namespace
    {
        constexpr char kComponent[] = "unitpage";

        constexpr size_t kArenaSlotSize = 0x400;
        constexpr size_t kObjClassOffset = 0xF8;     // GameObjectClass*
        constexpr size_t kObjSlotOffset = 0x178;     // GameObject::teamSlot
        constexpr size_t kObjTeamOffset = 0x17C;     // Team*
        constexpr size_t kClassMinOffset = 0x13C;    // categoryMin
        constexpr size_t kClassMaxOffset = 0x140;    // categoryMax
        constexpr size_t kAltCommandOffset = 0x112C; // ControlPanel ALT row command (rts_order_queue.cpp)
        constexpr uint32_t kReclaimCallOffset = 0x0D; // row start -> E8 of `call TeamFirstEmptySlot`
        constexpr DWORD kScanIntervalMs = 250;

        struct Range
        {
            int lo;
            int hi;
            const char* name;
        };
        // Menu items 0..2 of the category menu, in order.
        constexpr Range kRanges[] = {
            { 5, 14, "offense" },
            { 15, 24, "defense" },
            { 25, 34, "utility" },
        };
        constexpr int kCategoryCount = static_cast<int>(sizeof(kRanges) / sizeof(kRanges[0]));
        constexpr int kSlotsPerRange = 10;

        using FnFirstEmptySlot = int(__thiscall*)(void* team, int minSlot, int maxSlot);
        using FnGetTeam = void* (__cdecl*)();

        // Bound once on the frame thread.
        bool g_bound = false;
        bool g_bindFailed = false;
        FnGetTeam g_getTeam = nullptr;
        uint32_t g_controlPanel = 0;
        uint32_t g_reclaimRowAddr = 0;
        uint32_t g_firstEmptySlotAddr = 0;
        FnFirstEmptySlot g_originalFirstEmptySlot = nullptr;
        bool g_reclaimWired = false;

        // Frame thread state.
        bool g_page2 = false;
        bool g_swapped[kCategoryCount] = {};
        void* g_parked[kCategoryCount][kSlotsPerRange] = {};
        void* g_team = nullptr;
        DWORD g_lastScan = 0;
        int g_logBudget = 16;
        bool g_eventsWired = false;
        bool g_badgeWired = false;
        char g_badgeText[32] = {};

        // Read by the key filters and the label hooks (game thread too, but
        // kept atomic: the filters can run inside any pump).
        std::atomic<bool> g_active{ false };     // SP + ExtendedUnitCap + bound
        std::atomic<bool> g_available{ false };  // a second page exists (or is shown)
        std::atomic<int> g_categoryPage[kCategoryCount] = {};
        std::atomic<bool> g_pending{ false };
        std::atomic<bool> g_page2Shown{ false };

        // Key filters.
        using PFN_PeekMessageA = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
        PFN_PeekMessageA g_realPeekMessageA = nullptr;
        bool g_peekAttempted = false;
        HWND g_window = nullptr;
        WNDPROC g_prevWndProc = nullptr;
        bool g_subclassAttempted = false;
        bool g_altSwallowed = false; // the press's key-down was dropped; its key-up is ours too
        bool g_altChorded = false;   // another key or a mouse button came while it was held

        // --- guarded accessors ----------------------------------------------

        bool ReadBytesAt(uintptr_t addr, void* out, size_t size)
        {
            __try
            {
                std::memcpy(out, reinterpret_cast<const void*>(addr), size);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadInt(uintptr_t addr, int& value)
        {
            return ReadBytesAt(addr, &value, sizeof(value));
        }

        bool WriteInt(uintptr_t addr, int value)
        {
            __try
            {
                *reinterpret_cast<int*>(addr) = value;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool WritePointer(uintptr_t addr, void* value)
        {
            __try
            {
                *reinterpret_cast<void**>(addr) = value;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void* UserTeam()
        {
            if (!g_getTeam)
                return nullptr;
            __try
            {
                return g_getTeam();
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // A live arena object of `team` whose class range is exactly `range`.
        bool IsLiveObjectOfRange(void* obj, void* team, const Range& range, int* slotOut)
        {
            const uintptr_t base = reinterpret_cast<uintptr_t>(obj);
            if (base == 0 || (base & 3) != 0)
                return false;
            uintptr_t vtable = 0;
            uint32_t sequence = 0;
            if (!ReadBytesAt(base, &vtable, sizeof(vtable)) ||
                !ReadBytesAt(base + LiveObjectGate::kGameObjectSequenceOffset, &sequence, sizeof(sequence)) ||
                !LiveObjectGate::IsArenaSlotLive(vtable, Hooks::GetMainModuleBase(), sequence))
                return false;
            uintptr_t ownerTeam = 0;
            if (!ReadBytesAt(base + kObjTeamOffset, &ownerTeam, sizeof(ownerTeam)) ||
                ownerTeam != reinterpret_cast<uintptr_t>(team))
                return false;
            uintptr_t cls = 0;
            int cmin = 0;
            int cmax = 0;
            if (!ReadBytesAt(base + kObjClassOffset, &cls, sizeof(cls)) || cls == 0 ||
                !ReadInt(cls + kClassMinOffset, cmin) || !ReadInt(cls + kClassMaxOffset, cmax))
                return false;
            if (cmin != range.lo || cmax != range.hi)
                return false;
            return !slotOut || ReadInt(base + kObjSlotOffset, *slotOut);
        }

        // First live slotless unit of `team` in `range`, skipping `exclude`.
        void* FindSlotlessUnit(void* team, const Range& range, void* const* exclude, int excludeCount)
        {
            const uintptr_t arena = EngineGlobals::GameObjectArena();
            if (arena == 0)
                return nullptr;
            for (size_t i = 0; i < Hooks::kGameObjectArenaSlotCapacity; ++i)
            {
                void* obj = reinterpret_cast<void*>(arena + i * kArenaSlotSize);
                int slot = 0;
                if (!IsLiveObjectOfRange(obj, team, range, &slot) || slot != -1)
                    continue;
                bool excluded = false;
                for (int k = 0; k < excludeCount && !excluded; ++k)
                    excluded = exclude[k] == obj;
                if (!excluded)
                    return obj;
            }
            return nullptr;
        }

        // --- the swap -------------------------------------------------------

        struct SwapResult
        {
            int parked = 0;
            int shown = 0;
        };

        // Page 1 -> page 2 for one category: park the slotted units
        // (+0x178 = -1), then list slotless ones. Touches nothing when the
        // range has no slotless unit.
        SwapResult SwapToPage2(int category, void* team, const Range& range)
        {
            SwapResult result;
            if (FindSlotlessUnit(team, range, nullptr, 0) == nullptr)
                return result;
            const uintptr_t teamAddr = reinterpret_cast<uintptr_t>(team);
            // Every occupied entry must be a live unit of this exact range
            // (it is parked and restored); anything else would keep its
            // teamSlot while a page-2 unit takes its index, and its death
            // would then clear that unit's entry. Leave such a category on
            // page 1.
            for (int k = 0; k < kSlotsPerRange; ++k)
            {
                void* obj = nullptr;
                if (!ReadBytesAt(teamAddr + static_cast<size_t>(range.lo + k) * 4, &obj, sizeof(obj)))
                    return result;
                if (obj != nullptr && !IsLiveObjectOfRange(obj, team, range, nullptr))
                    return result;
            }
            for (int k = 0; k < kSlotsPerRange; ++k)
            {
                const uintptr_t entryAddr = teamAddr + static_cast<size_t>(range.lo + k) * 4;
                void* obj = nullptr;
                g_parked[category][k] = nullptr;
                if (!ReadBytesAt(entryAddr, &obj, sizeof(obj)) || obj == nullptr)
                    continue;
                // Checked above: a live unit of this range.
                g_parked[category][k] = obj;
                WriteInt(reinterpret_cast<uintptr_t>(obj) + kObjSlotOffset, -1);
                ++result.parked;
                WritePointer(entryAddr, nullptr);
            }
            for (int k = 0; k < kSlotsPerRange; ++k)
            {
                void* obj = FindSlotlessUnit(team, range, &g_parked[category][0], kSlotsPerRange);
                if (obj == nullptr)
                    break;
                const int index = range.lo + k;
                if (!WritePointer(teamAddr + static_cast<size_t>(index) * 4, obj) ||
                    !WriteInt(reinterpret_cast<uintptr_t>(obj) + kObjSlotOffset, index))
                    break;
                ++result.shown;
            }
            return result;
        }

        // Page 2 -> page 1 for one category: unlist the shown units, then put
        // every parked page-1 unit still alive back at its own index.
        int SwapToPage1(int category, void* team, const Range& range)
        {
            int restored = 0;
            const uintptr_t teamAddr = reinterpret_cast<uintptr_t>(team);
            for (int k = 0; k < kSlotsPerRange; ++k)
            {
                const uintptr_t entryAddr = teamAddr + static_cast<size_t>(range.lo + k) * 4;
                void* obj = nullptr;
                if (!ReadBytesAt(entryAddr, &obj, sizeof(obj)) || obj == nullptr)
                    continue;
                WriteInt(reinterpret_cast<uintptr_t>(obj) + kObjSlotOffset, -1);
                WritePointer(entryAddr, nullptr);
            }
            for (int k = 0; k < kSlotsPerRange; ++k)
            {
                void* obj = g_parked[category][k];
                g_parked[category][k] = nullptr;
                int slot = 0;
                if (obj == nullptr || !IsLiveObjectOfRange(obj, team, range, &slot))
                    continue; // died while parked
                if (slot != -1)
                {
                    ++restored; // the simulation already re-slotted it
                    continue;
                }
                const uintptr_t entryAddr = teamAddr + static_cast<size_t>(range.lo + k) * 4;
                void* current = nullptr;
                if (!ReadBytesAt(entryAddr, &current, sizeof(current)) || current != nullptr)
                    continue; // taken meanwhile: Craft::Simulate re-slots it
                if (WritePointer(entryAddr, obj) &&
                    WriteInt(reinterpret_cast<uintptr_t>(obj) + kObjSlotOffset, range.lo + k))
                    ++restored;
            }
            return restored;
        }

        void ForgetState()
        {
            for (int c = 0; c < kCategoryCount; ++c)
            {
                g_swapped[c] = false;
                for (int k = 0; k < kSlotsPerRange; ++k)
                    g_parked[c][k] = nullptr;
            }
            g_page2 = false;
            g_page2Shown.store(false, std::memory_order_release);
            g_team = nullptr;
        }

        void Log1(const char* fmt, int a, int b = 0)
        {
            if (g_logBudget <= 0)
                return;
            --g_logBudget;
            LogShimA(LogLevel::Info, kComponent, fmt, a, b);
        }

        void ShowPage1()
        {
            if (!g_page2)
                return;
            int restored = 0;
            void* team = g_team;
            if (team != nullptr && team == UserTeam())
            {
                for (int c = 0; c < kCategoryCount; ++c)
                {
                    if (g_swapped[c])
                        restored += SwapToPage1(c, team, kRanges[c]);
                }
            }
            ForgetState();
            Log1("[UNITPAGE] page 1 restored (%d unit(s))", restored);
        }

        void ShowPage2()
        {
            void* team = UserTeam();
            if (team == nullptr)
                return;
            ForgetState();
            g_team = team;
            int parked = 0;
            int shown = 0;
            for (int c = 0; c < kCategoryCount; ++c)
            {
                const SwapResult s = SwapToPage2(c, team, kRanges[c]);
                parked += s.parked;
                shown += s.shown;
                // SwapToPage2 parks nothing unless it has a unit to list.
                g_swapped[c] = s.shown > 0;
            }
            if (shown == 0)
            {
                ForgetState();
                return;
            }
            g_page2 = true;
            g_page2Shown.store(true, std::memory_order_release);
            Log1("[UNITPAGE] page 2 shown: %d unit(s) listed, %d parked", shown, parked);
        }

        // 4 Hz: which categories have a second page. Page 2 lists the
        // swapped categories; on page 1 a category pages when it has a live
        // slotless unit.
        void ScanAvailability()
        {
            void* team = UserTeam();
            bool any = false;
            for (int c = 0; c < kCategoryCount; ++c)
            {
                int page = 0;
                if (g_page2)
                    page = g_swapped[c] ? 2 : 0;
                else if (team != nullptr && FindSlotlessUnit(team, kRanges[c], nullptr, 0) != nullptr)
                    page = 1;
                g_categoryPage[c].store(page, std::memory_order_release);
                any = any || page > 0;
            }
            g_available.store(any, std::memory_order_release);
        }

        void ClearAvailability()
        {
            for (int c = 0; c < kCategoryCount; ++c)
                g_categoryPage[c].store(0, std::memory_order_release);
            g_available.store(false, std::memory_order_release);
        }

        // --- Craft::Simulate re-claim guard ----------------------------------

        bool SuppressReclaim(void* team, int minSlot, int maxSlot)
        {
            if (!g_page2 || team != g_team)
                return false;
            for (int c = 0; c < kCategoryCount; ++c)
            {
                if (g_swapped[c] && kRanges[c].lo == minSlot && kRanges[c].hi == maxSlot)
                    return true;
            }
            return false;
        }

        int __cdecl ReclaimGuardDecide(void* team, int minSlot, int maxSlot)
        {
            const int stock = g_originalFirstEmptySlot(team, minSlot, maxSlot);
            if (stock >= 0 && SuppressReclaim(team, minSlot, maxSlot))
                return -1;
            return stock;
        }

#if defined(_M_IX86)
        // In place of `call TeamFirstEmptySlot` at CraftSlotReclaimFirstEmptySlotCall
        // + 0x0D (thiscall: ecx = team, [esp+4] min, [esp+8] max, ret 8).
        __declspec(naked) void ReclaimGuardThunk()
        {
            __asm
            {
                push dword ptr [esp + 8]   // max
                push dword ptr [esp + 8]   // min (shifted by the first push)
                push ecx                   // team
                call ReclaimGuardDecide
                add esp, 0x0C
                ret 8
            }
        }
#endif

        bool WireReclaimRedirect()
        {
#if defined(_M_IX86)
            const uint32_t site = g_reclaimRowAddr + kReclaimCallOffset;
            uint8_t original[5] = {};
            if (!ReadBytesAt(site, original, sizeof(original)) || original[0] != 0xE8)
                return false;
            int32_t rel = 0;
            std::memcpy(&rel, original + 1, sizeof(rel));
            if (site + 5 + static_cast<uint32_t>(rel) != g_firstEmptySlotAddr)
                return false;
            HookEngine::PatchDef patch;
            patch.address = site;
            patch.type = HookEngine::PatchType::REL32;
            patch.name = "Craft::Simulate slot re-claim (unit page)";
            patch.verified = true;
            patch.expected_original.assign(original, original + sizeof(original));
            const int32_t newRel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&ReclaimGuardThunk)) -
                                   static_cast<int32_t>(site + 5);
            patch.payload.assign(5, 0);
            patch.payload[0] = 0xE8;
            std::memcpy(patch.payload.data() + 1, &newRel, sizeof(newRel));
            g_originalFirstEmptySlot = reinterpret_cast<FnFirstEmptySlot>(g_firstEmptySlotAddr);
            return HookEngine::ApplyPatch(patch);
#else
            return false;
#endif
        }

        // --- session change + HUD chip ---------------------------------------

        void __cdecl SessionEventSink(const OpenShimEvent& event, void*)
        {
            // A new or ended session owns new objects: never re-link the
            // previous scene's parked set.
            if (event.type == static_cast<uint32_t>(OpenShimEventType::SimSessionStarted) ||
                event.type == static_cast<uint32_t>(OpenShimEventType::SimSessionEnded))
            {
                ForgetState();
                ClearAvailability();
            }
        }

        void ResolveBadgeText()
        {
            try
            {
                const char* const text = ShimText("openshim_ui:unit_page_badge", "PAGE 2/2");
                strncpy_s(g_badgeText, (text != nullptr && text[0] != '\0') ? text : "PAGE 2/2", _TRUNCATE);
            }
            catch (...)
            {
                strncpy_s(g_badgeText, "PAGE 2/2", _TRUNCATE);
            }
        }

        // HUD frame: a small chip in the top-right corner while page 2 is up.
        bool PaintPageBadge(const HudGaugeOverlay::Frame& frame) noexcept
        {
            if (!g_page2Shown.load(std::memory_order_acquire) || g_badgeText[0] == '\0')
                return true;
            float textW = 0.0f;
            float textH = 0.0f;
            __try
            {
                frame.measure(frame.style, g_badgeText, &textW, &textH);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            if (!(textW > 0.0f) || !(textH > 0.0f) || frame.viewW <= 0 || frame.viewH <= 0)
                return true;
            const int margin = static_cast<int>(static_cast<float>(frame.viewH) * 0.03f) + 2;
            const int height = static_cast<int>(2.1f * textH);
            const int x2 = frame.viewW - margin;
            const int y1 = margin;
            const int x1 = x2 - static_cast<int>(textW + 2.0f * textH);
            const int y2 = y1 + height;
            if (x1 < 0 || y2 >= frame.viewH)
                return true;
            return HudGaugeOverlay::DrawPanelText(frame, x1, y1, x2, y2, 0x8C000000u, (x1 + x2) / 2,
                                                  y1 + (height - static_cast<int>(textH)) / 2, g_badgeText,
                                                  0xFFD1FFD1u, 1);
        }

        // --- key filters ------------------------------------------------------

        bool AltRowEmpty()
        {
            int command = -1;
            return g_controlPanel != 0 && ReadInt(g_controlPanel + kAltCommandOffset, command) && command == 0;
        }

        bool IsChordMessage(UINT msg)
        {
            switch (msg)
            {
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
            case WM_LBUTTONDOWN:
            case WM_RBUTTONDOWN:
            case WM_MBUTTONDOWN:
            case WM_XBUTTONDOWN:
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
                return true;
            default:
                return false;
            }
        }

        // True when the message must be dropped. A plain Alt press (no
        // Ctrl/Shift/Win) is taken only while the ALT row is empty, a second
        // page exists and no text field has focus: its key-down, repeats
        // and key-up are dropped, and the page flips on the key-up unless
        // another key or a mouse button came in between (Alt used as a
        // modifier, e.g. Alt+click, never flips). GetKeyState still reads
        // Alt as held for those chords. Every other message passes.
        bool FilterKeyMessage(UINT msg, WPARAM wParam, LPARAM lParam)
        {
            if (wParam != VK_MENU || (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN && msg != WM_KEYUP &&
                                      msg != WM_SYSKEYUP))
            {
                if (g_altSwallowed && IsChordMessage(msg))
                    g_altChorded = true;
                return false;
            }
            if (msg == WM_KEYUP || msg == WM_SYSKEYUP)
            {
                if (!g_altSwallowed)
                    return false;
                g_altSwallowed = false;
                if (!g_altChorded)
                    g_pending.store(true, std::memory_order_release);
                g_altChorded = false;
                return true;
            }
            const bool autorepeat = (static_cast<unsigned long>(lParam) & (1UL << 30)) != 0;
            if (autorepeat)
                return g_altSwallowed;
            // A fresh press: whatever an earlier press left (its key-up went
            // to another window) is forgotten.
            g_altSwallowed = false;
            g_altChorded = false;
            if (GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_SHIFT) < 0 || GetKeyState(VK_LWIN) < 0 ||
                GetKeyState(VK_RWIN) < 0)
                return false;
            if (!g_active.load(std::memory_order_acquire) || !g_available.load(std::memory_order_acquire) ||
                !AltRowEmpty() || HudVisibility::TextEditorFocused())
                return false;
            g_altSwallowed = true;
            return true;
        }

        LRESULT CALLBACK PageWndProc(HWND h, UINT msg, WPARAM w, LPARAM l)
        {
            if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATEAPP && w == FALSE))
            {
                // The key-up of a held Alt goes to the other window.
                g_altSwallowed = false;
                g_altChorded = false;
            }
            if (FilterKeyMessage(msg, w, l))
                return 0;
            return g_prevWndProc ? CallWindowProcA(g_prevWndProc, h, msg, w, l) : DefWindowProcA(h, msg, w, l);
        }

        BOOL WINAPI PagePeekMessageA(LPMSG msg, HWND hwnd, UINT minFilter, UINT maxFilter, UINT remove)
        {
            for (;;)
            {
                const BOOL got = g_realPeekMessageA ? g_realPeekMessageA(msg, hwnd, minFilter, maxFilter, remove)
                                                    : FALSE;
                if (!got || !msg || (remove & PM_REMOVE) == 0 ||
                    !FilterKeyMessage(msg->message, msg->wParam, msg->lParam))
                    return got;
            }
        }

        BOOL CALLBACK FindGameWindowCb(HWND h, LPARAM context)
        {
            char title[256] = {};
            GetWindowTextA(h, title, sizeof(title));
            if (std::strstr(title, "Battlezone 98 Redux"))
            {
                *reinterpret_cast<HWND*>(context) = h;
                return FALSE;
            }
            return TRUE;
        }

        void EnsureKeyFilters()
        {
            if (!g_peekAttempted)
            {
                g_peekAttempted = true;
                const IatPatch::Result result = IatPatch::PatchImportFromAnyDll(
                    GetModuleHandleW(nullptr), "PeekMessageA", reinterpret_cast<void*>(&PagePeekMessageA),
                    reinterpret_cast<void**>(&g_realPeekMessageA));
                if (result != IatPatch::Result::Patched)
                    LogShimA(LogLevel::Warn, kComponent,
                             "[UNITPAGE] PeekMessageA import not patched; Alt may also reach the ALT row");
            }
            if (g_window || g_subclassAttempted)
                return;
            HWND found = nullptr;
            EnumThreadWindows(GetCurrentThreadId(), FindGameWindowCb, reinterpret_cast<LPARAM>(&found));
            if (!found)
                return; // window not created yet; retried next tick
            g_subclassAttempted = true;
            SetLastError(ERROR_SUCCESS);
            const auto prev = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrA(found, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&PageWndProc)));
            if (!prev && GetLastError() != ERROR_SUCCESS)
            {
                LogShimA(LogLevel::Warn, kComponent, "[UNITPAGE] could not subclass the game window (error=%lu)",
                         GetLastError());
                return;
            }
            g_prevWndProc = prev;
            g_window = found;
            LogShimA(LogLevel::Info, kComponent,
                     "[UNITPAGE] Alt flips the unit list page while the ALT row is empty (hwnd=%p)", found);
        }

        bool Bind()
        {
            if (g_bound)
                return true;
            if (g_bindFailed)
                return false;
            uint32_t getTeam = 0;
            const HookEngine::EngineRow rows[] = {
                { "HudFadeGetTeam", &getTeam },
                { "ControlPanelGlobal", &g_controlPanel },
                { "CraftSlotReclaimFirstEmptySlotCall", &g_reclaimRowAddr },
                { "TeamFirstEmptySlot", &g_firstEmptySlotAddr },
            };
            if (!HookEngine::BindEngineRows("Unit list page 2", rows) || getTeam == 0 || g_controlPanel == 0)
            {
                g_bindFailed = true;
                LogShimA(LogLevel::Warn, kComponent, "[UNITPAGE] engine rows did not bind; page 2 off");
                return false;
            }
            g_getTeam = reinterpret_cast<FnGetTeam>(getTeam);
            // Without the re-claim guard page 2 would fill with page-1 units;
            // fail closed.
            g_reclaimWired = WireReclaimRedirect();
            if (!g_reclaimWired)
            {
                g_bindFailed = true;
                LogShimA(LogLevel::Warn, kComponent,
                         "[UNITPAGE] Craft::Simulate slot re-claim call not as expected; page 2 off");
                return false;
            }
            g_bound = true;
            return true;
        }
    }

    int CategoryPage(int item)
    {
        if (item < 0 || item >= kCategoryCount || !g_active.load(std::memory_order_acquire))
            return 0;
        return g_categoryPage[item].load(std::memory_order_acquire);
    }

    bool PageKeyArmed()
    {
        return g_active.load(std::memory_order_acquire) && g_available.load(std::memory_order_acquire) &&
               g_window != nullptr;
    }

    const char* AltRowLabelText()
    {
        static char buffer[64] = {};
        try
        {
            const char* const text = ShimText("openshim_ui:unit_page_alt_label", "Change Page");
            if (text != nullptr && text[0] != '\0')
            {
                strncpy_s(buffer, text, _TRUNCATE);
                return buffer;
            }
        }
        catch (...)
        {
        }
        return "Change Page";
    }

    void Tick()
    {
        // ExtendedUnitCap's active flag already carries the session gate
        // (single player, or the co-op host's choice).
        const bool wanted = Hooks::OffenseOverflowExtendsAutoGroup();
        if (!wanted)
        {
            // Feature off or not allowed in this session: never leave page 2 up.
            if (g_page2)
                ShowPage1();
            if (g_active.exchange(false, std::memory_order_acq_rel))
                ClearAvailability();
            g_pending.store(false, std::memory_order_release);
            return;
        }
        if (!Bind())
            return;
        if (!g_eventsWired)
            g_eventsWired = SubscribeEvents(&SessionEventSink, nullptr);
        if (!g_badgeWired && HudGaugeOverlay::Ensure())
        {
            ResolveBadgeText();
            HudGaugeOverlay::SetPainter(HudGaugeOverlay::Slot::UnitPage, &PaintPageBadge);
            g_badgeWired = true;
        }
        EnsureKeyFilters();
        g_active.store(true, std::memory_order_release);

        // A team change (new mission without a session event) drops page 2.
        if (g_page2 && g_team != UserTeam())
        {
            ForgetState();
            g_lastScan = 0;
        }

        if (g_pending.exchange(false, std::memory_order_acq_rel))
        {
            if (g_page2)
                ShowPage1();
            else
                ShowPage2();
            g_lastScan = 0;
        }

        const DWORD now = GetTickCount();
        if (g_lastScan == 0 || now - g_lastScan >= kScanIntervalMs)
        {
            g_lastScan = now;
            ScanAvailability();
        }
    }
}
