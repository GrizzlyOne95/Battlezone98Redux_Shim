// bz2_control_scheme.cpp
// BZR Open Shim - Full Battlezone II / BZCC control scheme parity.
// [Gameplay] Bz2ControlScheme, default OFF (opt-in, switchable in Options -> Controls).
// Pure rules: include/bz2_control_scheme_policy.h
// Unit tests: tests/bz2_control_scheme_policy_tests.cpp
//
// Fully separated from stock BZ98 Redux: when OFF, all hooks pass straight
// through, the engine reads the stock input.map again and its key tables are
// live-reloaded on the next frame. F1-F10 groups the scheme formed are kept.
//
// Key bindings live in input_bz2.map next to input.map and gamekey_bz2.map
// next to gamekey.map. Each is generated once from the player's stock map
// (Policy::BuildBz2InputMapText / BuildBz2GameKeyMapText: R = radar, Enter-only
// chat-to-all) and never overwritten, except by Options -> Controls Reset,
// which rebuilds both; Options -> Controls edits them while the scheme is on.
//
// Engine touch points (all bound via scripts/patches.json rows, fail-closed):
//   * Bz2InputMapName* (six imm32 operands that point at the "input.map"
//     string 0x0088CBF0: ReadMappingTable, the temp.map copy, the
//     WriteInputMapKey and reader paths): repointed at "input_bz2.map" while
//     the scheme is on, restored when off; ReadMappingTable then re-runs.
//   * Bz2GameKeyMapName / DirPush / TableInit + ReloadGameKeyMap (0x00620980):
//     the "gamekey.map" push is repointed the same way; the 0x1000-byte table
//     is cleared before the loader re-runs. Both maps switch together or not
//     at all.
//   * ContextualHud::RegisterCommandPanelRenderScope (ControlPanel::Render 0x004A08E0):
//     - Swaps MENU_ITEM[0..8] (0x008E7990), SAT_IDX (0x008E7BE4) and NAV_IDX
//       (0x008E7BF4) to BZ2 layout (1 Recycler, 2 Factory, 3 Armory, 4 Satellite,
//       5 Nav Beacons; Offense/Defense/Utility/Constructor decoupled into F1-F10)
//       for the duration of Render only, restored unconditionally in __finally.
//     - Intercepts group_select_0..9 (F1-F10, from the key map) for BZ2 additive
//       toggle and Ctrl+F1-F10 move / Split Group member list, plus ` (~) for
//       Nav / Select Single.
//   * ControlPanelUpdateMenuItems (0x004A6F70, JMP5 detour):
//     - Remaps unit command ModeList at ControlPanel +0x113C to the BZ2 Craft
//       list (1 Go, 2 Go To Nav, 3 class role, 4 Hold, 5 Pick Me Up, 6 Hunt,
//       0 Recycle; BZ98-only commands in 7/8, then free slots). Producer/
//       Armory/Rig build menus are untouched.
//   * Frame tick: L toggles headlights and ` opens Nav / Select Single; the
//     only keys read natively, because no input.map command exists for them.
//
// Multiplayer: everything here is local. Group arrays (+0x18C/+0xFC4) are read
// and written only by ControlPanel methods and the savegame load/save; the
// ModeList at +0x113C is rebuilt from the unit every Render; orders still go
// out through the stock ControlPanel dispatch. Nothing is sent or CRC'd.
#include "bz2_control_scheme_policy.h"
#include "coop_gameplay_gate.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "contextual_hud.h"
#include "engine_globals.h"
#include "game_state.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace BZROpenShim::Hooks
{
    namespace
    {
        namespace Policy = Bz2ControlSchemePolicy;

        using FnGetObj = void*(__cdecl*)(uint32_t handle);
        using FnGetHandle = uint32_t(__thiscall*)(void* obj);
        using FnCanCommand = bool(__thiscall*)(void* obj);
        using FnGetClass = void*(__thiscall*)(void* sub);
        using FnGetTeam = void*(__cdecl*)();
        using FnSelectNone = void(__thiscall*)(void* panel);
        using FnSetSelected = void(__thiscall*)(void* obj, bool on);
        using FnPlaySound = int(__cdecl*)(const char* filename, uint32_t, uint32_t, uint32_t);
        using FnUpdateMenuItems = void(__thiscall*)(void* panel);
        using FnFontDraw = void(__cdecl*)(void* font, void* pane, int x, int y, const char* text);
        using FnTextHeight = float(__cdecl*)(void* font, const char* text);
        using FnTextMeasure = void(__cdecl*)(void* font, const char* text, float* outW, float* outH);
        using FnFillRect = void(__cdecl*)(void* pane, int x1, int y1, int x2, int y2, uint32_t argb, uint32_t flags);

        // ControlPanel field offsets (verified in FUN_004a08e0 / FUN_004a6f00 / FUN_004a6f70).
        constexpr size_t kSelectListOffset = 0x1C;
        constexpr size_t kSelectNumOffset = 0x188;
        constexpr size_t kGroupListOffset = 0x18C;
        constexpr size_t kGroupStride = 0x16C;
        constexpr size_t kGroupNumOffset = 0xFC4;
        constexpr size_t kModeListOffset = 0x113C;
        constexpr size_t kCurrentItemOffset = 0x117C;
        constexpr size_t kItemSelectedOffset = 0x1188;
        constexpr size_t kItemEverAvailableOffset = 0x1190;
        constexpr size_t kPanelStateOffset = 0x11A0; // 2 = Root menu ("Unit Types")
        constexpr size_t kCanCommandSlot = 14;
        constexpr size_t kClassOdfOffset = 0x30;
        constexpr size_t kClassOdfChars = 8;
        constexpr size_t kClassUnitNameOffset = 0x64;
        constexpr size_t kClassUnitNameChars = 0x20;
        constexpr uint32_t kKeyCapArgb = 0xFFFFFFFFu;
        constexpr uint32_t kKeyGlyphArgb = 0xFF000000u;
        constexpr uint32_t kGroupRowTextArgb = 0xFF28FF28u;
        constexpr float kKeyCapZStep = 0.01f;

        // Offsets from HudFadeCommandInputs (0x00919870) in native-input-actions.csv.
        constexpr size_t kInpCmdMulti = 0x05;       // 0x00919875
        constexpr size_t kInpMenuBack = 0x1B;       // 0x0091988B
        constexpr size_t kInpGroupSelect0 = 0x20;   // 0x00919890..0x00919899
        constexpr size_t kInpSuppressed = 0x88;     // 0x009198F8 (chat/text input suppressed)

        constexpr ULONGLONG kAutoGroupPeriodMs = 250;
        constexpr int kMaxInstallAttempts = 40;

        // Bound engine addresses.
        uint32_t g_ControlPanelAddr = 0;
        uint32_t g_ControlPanelVtableAddr = 0;
        uint32_t g_MenuItemsAddr = 0;
        uint32_t g_SatIdxAddr = 0;
        uint32_t g_NavIdxAddr = 0;
        uint32_t g_InputsAddr = 0;
        uint32_t g_EditModeFlagAddr = 0;
        uint32_t g_GetObjAddr = 0;
        uint32_t g_GetTeamAddr = 0;
        uint32_t g_TeamGetSlotAddr = 0;
        uint32_t g_SelectNoneAddr = 0;
        uint32_t g_SetSelectedAddr = 0;
        uint32_t g_PlaySoundAddr = 0;
        uint32_t g_UpdateMenuItemsAddr = 0;
        // Optional root-menu post-draw rows (F1-F10 list in lower half of left Command Panel).
        uint32_t g_PanelPaneAddr = 0;
        uint32_t g_PanelFontAddr = 0;
        uint32_t g_PanelAltLayoutAddr = 0;
        uint32_t g_PanelAnchorsAddr = 0;
        uint32_t g_PanelKeyInsetAddr = 0;
        uint32_t g_PanelFontDrawAddr = 0;
        uint32_t g_PanelTextHeightAddr = 0;
        uint32_t g_PanelTextMeasureAddr = 0;
        uint32_t g_PanelFillAddr = 0;
        uint32_t g_SpriteZAddr = 0;
        uint32_t g_UnitNameGuardAddr = 0;
        bool g_PanelDrawReady = false;
        std::atomic<bool> g_PostDrawPending{ false };

        FnGetObj g_FnGetObj = nullptr;
        FnGetTeam g_FnGetTeam = nullptr;
        FnSelectNone g_FnSelectNone = nullptr;
        FnSetSelected g_FnSetSelected = nullptr;
        FnPlaySound g_FnPlaySound = nullptr;
        FnUpdateMenuItems g_OrigUpdateMenuItems = nullptr;

        uint8_t* g_UpdateMenuItemsTrampoline = nullptr;

        bool g_ConfigRead = false;
        bool g_Enabled = false;
        bool g_HooksReady = false;
        std::atomic<bool> g_ScopePending{ false };
        std::atomic<bool> g_ScopeInstalled{ false };
        std::atomic<bool> g_Active{ false };
        std::atomic<bool> g_ClearEverAvailablePending{ false };
        std::atomic<bool> g_GravePressedPending{ false };
        std::atomic<int> g_MemberGroup{ -1 };
        int g_InstallAttempts = 0;
        ULONGLONG g_LastAutoGroupTick = 0;
        volatile long g_LogBudget = 32;

        // Per-frame guard so UpdateMenuItemsHook remaps once per Render call
        // even though ControlPanel::Render calls FUN_004a6f70 twice.
        bool g_RemappedThisFrame = false;

        enum class MemberMode
        {
            None,
            SplitGroup,
            SelectSingle,
        };
        MemberMode g_MemberMode = MemberMode::None;
        uint32_t g_SelectSingleHandles[Policy::kMemberMenuCapacity] = {};
        int g_SelectSingleCount = 0;

        // Saved state for BeforeRender / AfterRender scope (frame thread only).
        struct RenderScopeSave
        {
            bool active = false;
            Policy::MenuItemEntry stockMenu[Policy::kRootMenuCount] = {};
            int32_t stockSatIdx = 8;
            int32_t stockNavIdx = 3;
            bool slotsSwapped = false;
            void* team = nullptr;
            void* savedTeamSlots[Policy::kMemberMenuCapacity] = {};
        };
        RenderScopeSave g_RenderSave;

        // Edge tracking for the two natively read keys (frame thread only).
        struct KeyEdgeState
        {
            bool keyL = false;
            bool keyGrave = false;
        };
        KeyEdgeState g_PrevKeys;

        // ---- input_bz2.map redirect state -----------------------------------
        // Six imm32 operands that hold the address of the "input.map" string.
        constexpr int kMapNameSiteCount = 6;
        const char* const kMapNameSiteRows[kMapNameSiteCount] = {
            "Bz2InputMapNameReadMappingTable",
            "Bz2InputMapNameCopyFromTemp",
            "Bz2InputMapNameWriteKeyPrimary",
            "Bz2InputMapNameWriteKeySecondary",
            "Bz2InputMapNameReadKeyPrimary",
            "Bz2InputMapNameReadKeySecondary",
        };
        constexpr size_t kMapNameImmOffset[kMapNameSiteCount] = { 6, 1, 1, 1, 1, 1 };
        constexpr char kBz2InputMapFileName[] = "input_bz2.map";
        constexpr char kStockInputMapFileName[] = "input.map";
        // Static storage: the engine keeps reading this string while redirected.
        char g_Bz2InputMapName[sizeof(kBz2InputMapFileName)] = "input_bz2.map";
        uint32_t g_MapNameSites[kMapNameSiteCount] = {};
        uint32_t g_MapDirPushPrimary = 0;   // push <config dir>, tried first
        uint32_t g_MapDirPushSecondary = 0; // push <fallback dir>
        uint32_t g_MapLoadedCmp = 0;        // cmp dword [loaded flag], 0
        uint32_t g_StockMapNameImm = 0;     // original operand value ("input.map")
        uint32_t g_MapDirPrimaryAddr = 0;
        uint32_t g_MapDirSecondaryAddr = 0;
        uint32_t g_MapLoadedFlagAddr = 0;
        bool g_MapRedirected = false;
        bool g_MapFailed = false;
        std::string g_ActiveMapPath;

        // gamekey.map has one name operand; its loader (ReloadGameKeyMap,
        // 0x00620980) reads only the fallback dir and fills a 0x1000-byte
        // key -> action table it never clears, so a live swap clears it first.
        constexpr char kBz2GameKeyMapFileName[] = "gamekey_bz2.map";
        constexpr char kStockGameKeyMapFileName[] = "gamekey.map";
        constexpr size_t kGameKeyTableBytes = 0x1000;
        char g_Bz2GameKeyMapName[sizeof(kBz2GameKeyMapFileName)] = "gamekey_bz2.map";
        uint32_t g_GameKeyNameSite = 0;       // push "gamekey.map"
        uint32_t g_GameKeyDirPush = 0;        // push <fallback dir>
        uint32_t g_GameKeyTableInit = 0;      // mov byte [ecx+table], 0x0B
        uint32_t g_GameKeyLoaderAddr = 0;     // ReloadGameKeyMap
        uint32_t g_StockGameKeyNameImm = 0;
        uint32_t g_GameKeyDirAddr = 0;
        uint32_t g_GameKeyTableAddr = 0;
        std::string g_ActiveGameKeyMapPath;

        void LogBudgeted(const wchar_t* fmt, ...)
        {
            if (InterlockedDecrement(&g_LogBudget) < 0)
                return;
            wchar_t buffer[384];
            va_list args;
            va_start(args, fmt);
            _vsnwprintf_s(buffer, _TRUNCATE, fmt, args);
            va_end(args);
            Log(L"%ls", buffer);
        }

        // ---- fault-safe memory helpers (no C++ objects inside __try) --------

        void* ReadPtr(uintptr_t addr)
        {
            if (addr < 0x10000)
                return nullptr;
            __try { return *reinterpret_cast<void* const*>(addr); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
        }

        bool ReadBytes(uintptr_t addr, void* out, size_t size)
        {
            if (addr < 0x10000)
                return false;
            __try { std::memcpy(out, reinterpret_cast<const void*>(addr), size); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        bool WriteBytes(uintptr_t addr, const void* data, size_t size)
        {
            if (addr < 0x10000)
                return false;
            __try { std::memcpy(reinterpret_cast<void*>(addr), data, size); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        void* SafeGetObj(uint32_t handle)
        {
            if (!g_FnGetObj || handle == 0)
                return nullptr;
            __try { return g_FnGetObj(handle); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
        }

        uint32_t SafeGetHandle(void* obj)
        {
            const auto fn = reinterpret_cast<FnGetHandle>(g_GameObjectGetHandleAddr);
            if (!fn || !obj)
                return 0;
            __try { return fn(obj); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
        }

        bool SafeCanCommand(void* obj)
        {
            void* vtable = ReadPtr(reinterpret_cast<uintptr_t>(obj));
            void* fn = vtable ? ReadPtr(reinterpret_cast<uintptr_t>(vtable) + kCanCommandSlot * sizeof(void*)) : nullptr;
            if (!fn)
                return false;
            __try { return reinterpret_cast<FnCanCommand>(fn)(obj); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        void SafeSetSelected(void* obj, bool on)
        {
            if (!g_FnSetSelected || !obj)
                return;
            __try { g_FnSetSelected(obj, on); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        void SafeSelectNone(void* panel)
        {
            if (!g_FnSelectNone || !panel)
                return;
            __try { g_FnSelectNone(panel); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        // Clears the game-key table and re-runs the stock gamekey loader (which
        // re-adds the hardcoded Esc entry). False on a fault or a missing file.
        bool SafeReloadGameKeyTable()
        {
            if (!g_GameKeyLoaderAddr || g_GameKeyTableAddr < 0x10000)
                return false;
            __try
            {
                std::memset(reinterpret_cast<void*>(g_GameKeyTableAddr), 0, kGameKeyTableBytes);
                return reinterpret_cast<int(__cdecl*)()>(g_GameKeyLoaderAddr)() != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        void SafePlaySound(const char* wav)
        {
            if (!g_FnPlaySound || !wav)
                return;
            __try { g_FnPlaySound(wav, 0, 0, 0); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        bool SafeReadOdf(void* obj, char out[kClassOdfChars + 1])
        {
            out[0] = '\0';
            if (!obj)
                return false;
            void* sub = reinterpret_cast<uint8_t*>(obj) + kGameObjectClassSubObjOffset;
            void* vtable = ReadPtr(reinterpret_cast<uintptr_t>(sub));
            void* fn = vtable ? ReadPtr(reinterpret_cast<uintptr_t>(vtable)) : nullptr;
            if (!fn)
                return false;
            void* cls = nullptr;
            __try { cls = reinterpret_cast<FnGetClass>(fn)(sub); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            if (!cls)
                return false;
            char raw[kClassOdfChars] = {};
            if (!ReadBytes(reinterpret_cast<uintptr_t>(cls) + kClassOdfOffset, raw, sizeof(raw)))
                return false;
            size_t len = 0;
            while (len < kClassOdfChars && raw[len] != '\0')
            {
                out[len] = raw[len];
                ++len;
            }
            out[len] = '\0';
            return len > 0;
        }

        bool SafeReadDisplayName(void* obj, uintptr_t& outClassKey, char out[kClassUnitNameChars + 1])
        {
            outClassKey = 0;
            out[0] = '\0';
            if (!obj)
                return false;
            void* sub = reinterpret_cast<uint8_t*>(obj) + kGameObjectClassSubObjOffset;
            void* vtable = ReadPtr(reinterpret_cast<uintptr_t>(sub));
            void* fn = vtable ? ReadPtr(reinterpret_cast<uintptr_t>(vtable)) : nullptr;
            if (!fn)
                return false;
            void* cls = nullptr;
            __try { cls = reinterpret_cast<FnGetClass>(fn)(sub); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            if (!cls)
                return false;
            outClassKey = reinterpret_cast<uintptr_t>(cls);
            char raw[kClassUnitNameChars] = {};
            if (ReadBytes(outClassKey + kClassUnitNameOffset, raw, sizeof(raw)))
            {
                size_t len = 0;
                for (size_t i = 0; i < kClassUnitNameChars && raw[i] != '\0'; ++i)
                {
                    const unsigned char ch = static_cast<unsigned char>(raw[i]);
                    if (ch >= 0x20 && ch < 0x7F)
                        out[len++] = raw[i];
                }
                while (len > 0 && out[len - 1] == ' ')
                    --len;
                out[len] = '\0';
            }
            if (out[0] == '\0')
            {
                char odf[kClassOdfChars + 1] = {};
                if (SafeReadOdf(obj, odf))
                    strncpy_s(out, kClassUnitNameChars + 1, odf, _TRUNCATE);
                else
                    strncpy_s(out, kClassUnitNameChars + 1, "Unit", _TRUNCATE);
            }
            return true;
        }

        Policy::HandleList ReadLiveGroup(uintptr_t panelBase, int g);

        // Draws active F1-F10 groups in the unused lower rows (5..9) of the
        // left Command Panel whenever the root menu (panelState == 2) is shown.
        void Bz2RootPanelPostDraw(void* panel, float)
        {
            if (!g_Active.load(std::memory_order_acquire) || !g_PanelDrawReady)
                return;
            if (reinterpret_cast<uintptr_t>(panel) != g_ControlPanelAddr)
                return;

            int32_t panelState = 0;
            uint8_t altLayout = 1;
            int32_t inset = 0;
            void* pane = nullptr;
            void* font = nullptr;
            if (!ReadBytes(g_ControlPanelAddr + kPanelStateOffset, &panelState, sizeof(panelState)) ||
                panelState != 2)
                return;
            if (!ReadBytes(g_PanelAltLayoutAddr, &altLayout, 1) || altLayout != 0)
                return;
            if (!ReadBytes(g_PanelKeyInsetAddr, &inset, sizeof(inset)))
                return;
            pane = ReadPtr(g_PanelPaneAddr);
            font = ReadPtr(g_PanelFontAddr);
            if (!pane || !font)
                return;

            struct GroupRow
            {
                int group = 0;
                int count = 0;
                bool mixed = false;
                char name[kClassUnitNameChars + 1] = {};
            };
            GroupRow rows[Policy::kGroupCount] = {};
            int rowCount = 0;

            for (int g = 0; g < Policy::kGroupCount; ++g)
            {
                Policy::HandleList grp = ReadLiveGroup(g_ControlPanelAddr, g);
                if (grp.count <= 0)
                    continue;
                GroupRow r = {};
                r.group = g;
                r.count = grp.count;
                uintptr_t firstCls = 0;
                for (int i = 0; i < grp.count; ++i)
                {
                    uintptr_t cls = 0;
                    char nm[kClassUnitNameChars + 1] = {};
                    if (SafeReadDisplayName(SafeGetObj(grp.handles[i]), cls, nm))
                    {
                        if (firstCls == 0)
                        {
                            firstCls = cls;
                            std::memcpy(r.name, nm, sizeof(r.name));
                        }
                        else if (cls != firstCls)
                        {
                            r.mixed = true;
                        }
                    }
                }
                if (r.name[0] == '\0')
                    strncpy_s(r.name, "Unit", _TRUNCATE);
                rows[rowCount++] = r;
            }

            if (rowCount == 0)
                return;

            // Rows 5..9 (the 5 free rows beneath 1 Recycler .. 5 Nav Beacons).
            constexpr int kFirstFreeRow = 5;
            constexpr int kFreeRowCount = 5;
            int32_t anchors[kFreeRowCount * 2] = {};
            if (!ReadBytes(g_PanelAnchorsAddr + kFirstFreeRow * 8, anchors, sizeof(anchors)))
                return;

            const auto fontDraw = reinterpret_cast<FnFontDraw>(g_PanelFontDrawAddr);
            const auto textHeight = reinterpret_cast<FnTextHeight>(g_PanelTextHeightAddr);
            const auto textMeasure = reinterpret_cast<FnTextMeasure>(g_PanelTextMeasureAddr);
            const auto fillRect = reinterpret_cast<FnFillRect>(g_PanelFillAddr);
            auto* const fontColour = reinterpret_cast<uint32_t*>(font);
            auto* const spriteZ = reinterpret_cast<float*>(g_SpriteZAddr);

            uint32_t savedColour = 0;
            float savedZ = 0.0f;
            bool colourSaved = false;
            bool zSaved = false;

            __try
            {
                savedColour = *fontColour;
                colourSaved = true;
                savedZ = *spriteZ;
                zSaved = true;

                const int drawCount = (rowCount <= kFreeRowCount) ? rowCount : (kFreeRowCount - 1);
                for (int i = 0; i < drawCount; ++i)
                {
                    const int ax = anchors[i * 2];
                    const int ay = anchors[i * 2 + 1];
                    char keyBuf[8] = {};
                    _snprintf_s(keyBuf, _TRUNCATE, "F%d", rows[i].group + 1);
                    char labelBuf[64] = {};
                    _snprintf_s(labelBuf, _TRUNCATE, "%dx %s%s",
                                rows[i].count, rows[i].name, rows[i].mixed ? "+" : "");

                    float keyW = 0.0f, keyH = 0.0f;
                    textMeasure(font, keyBuf, &keyW, &keyH);
                    const float lineH = textHeight(font, labelBuf);
                    const int capH = static_cast<int>(lineH + 2.0f);
                    const int capW = static_cast<int>(keyW + 6.0f);
                    const int capRight = ax - inset;
                    const int capLeft = capRight - capW;
                    const int capTop = ay - capH / 2;
                    const int capBot = capTop + capH;

                    // White key cap one z-step behind black key text.
                    *spriteZ = savedZ + kKeyCapZStep;
                    fillRect(pane, capLeft, capTop, capRight, capBot, kKeyCapArgb, 0);
                    *spriteZ = savedZ;

                    *fontColour = kKeyGlyphArgb;
                    fontDraw(font, pane, capLeft + (capW - static_cast<int>(keyW)) / 2,
                             ay - static_cast<int>(keyH / 2.0f), keyBuf);

                    *fontColour = kGroupRowTextArgb;
                    fontDraw(font, pane, ax, ay - static_cast<int>(lineH / 2.0f), labelBuf);
                }

                if (rowCount > kFreeRowCount)
                {
                    const int ax = anchors[(kFreeRowCount - 1) * 2];
                    const int ay = anchors[(kFreeRowCount - 1) * 2 + 1];
                    char moreBuf[48] = {};
                    _snprintf_s(moreBuf, _TRUNCATE, "+%d more (F1-F10)", rowCount - drawCount);
                    const float lineH = textHeight(font, moreBuf);
                    *fontColour = kGroupRowTextArgb;
                    fontDraw(font, pane, ax, ay - static_cast<int>(lineH / 2.0f), moreBuf);
                }
            }
            __finally
            {
                if (colourSaved)
                    *fontColour = savedColour;
                if (zSaved)
                    *spriteZ = savedZ;
            }
        }

        bool ControlPanelIdentityOk()
        {
            const uintptr_t vtable = reinterpret_cast<uintptr_t>(ReadPtr(g_ControlPanelAddr));
            return vtable != 0 && vtable == g_ControlPanelVtableAddr &&
                   VtableTypeNameMatches(vtable, ".?AVControlPanel@@");
        }

        bool IsWorldInteractive()
        {
            if (!SatelliteWorldIsLive())
                return false;
            if (IsPauseMenuOpen())
                return false;
            const ShellUiState ui = ReadShellUiState();
            if (!ui.readable)
                return false;
            if (ui.wrapperActive && ui.screenPresent && IsNonGameplayScreenType(ui.screenType))
                return false;
            if (g_EditModeFlagAddr)
            {
                uint8_t editFlag = 0;
                if (ReadBytes(g_EditModeFlagAddr, &editFlag, 1) && editFlag != 0)
                    return false;
            }
            return true;
        }

        bool IsGameWindowForeground()
        {
            HWND fg = GetForegroundWindow();
            if (!fg)
                return false;
            DWORD pid = 0;
            GetWindowThreadProcessId(fg, &pid);
            return pid == GetCurrentProcessId();
        }

        // ---- ControlPanel handle list helpers -------------------------------

        Policy::HandleList ReadLiveGroup(uintptr_t panelBase, int g)
        {
            Policy::HandleList out = {};
            int32_t n = 0;
            if (!ReadBytes(panelBase + kGroupNumOffset + static_cast<size_t>(g) * 4, &n, sizeof(n)))
                return out;
            if (n <= 0)
                return out;
            if (n > Policy::kGroupCapacity)
                n = Policy::kGroupCapacity;
            uint32_t raw[Policy::kGroupCapacity] = {};
            if (!ReadBytes(panelBase + kGroupListOffset + static_cast<size_t>(g) * kGroupStride,
                           raw, static_cast<size_t>(n) * 4))
                return out;
            for (int i = 0; i < n; ++i)
            {
                void* obj = SafeGetObj(raw[i]);
                if (obj && SafeCanCommand(obj))
                    out.AppendUnique(raw[i]);
            }
            return out;
        }

        void WriteGroup(uintptr_t panelBase, int g, const Policy::HandleList& list)
        {
            const int32_t count = list.count;
            if (count > 0)
            {
                WriteBytes(panelBase + kGroupListOffset + static_cast<size_t>(g) * kGroupStride,
                           list.handles, static_cast<size_t>(count) * 4);
            }
            WriteBytes(panelBase + kGroupNumOffset + static_cast<size_t>(g) * 4, &count, sizeof(count));
        }

        Policy::HandleList ReadLiveSelection(uintptr_t panelBase)
        {
            Policy::HandleList out = {};
            int32_t n = 0;
            if (!ReadBytes(panelBase + kSelectNumOffset, &n, sizeof(n)) || n <= 0)
                return out;
            if (n > Policy::kGroupCapacity)
                n = Policy::kGroupCapacity;
            uint32_t raw[Policy::kGroupCapacity] = {};
            if (!ReadBytes(panelBase + kSelectListOffset, raw, static_cast<size_t>(n) * 4))
                return out;
            for (int i = 0; i < n; ++i)
            {
                void* obj = SafeGetObj(raw[i]);
                if (obj && SafeCanCommand(obj))
                    out.AppendUnique(raw[i]);
            }
            return out;
        }

        bool IsBaseBuildingObject(void* team, void* obj)
        {
            if (!team || !obj)
                return false;
            void* slots[3] = {};
            if (!ReadBytes(reinterpret_cast<uintptr_t>(team) + 4, slots, sizeof(slots)))
                return false;
            return obj == slots[0] || obj == slots[1] || obj == slots[2];
        }

        bool IsSelectionBaseBuilding(void* team, const Policy::HandleList& sel)
        {
            if (!team || sel.count <= 0)
                return false;
            void* first = SafeGetObj(sel.handles[0]);
            return IsBaseBuildingObject(team, first);
        }

        void ApplySelectionToPanel(uintptr_t panelBase,
                                   const Policy::HandleList& prev,
                                   const Policy::HandleList& next)
        {
            for (int i = 0; i < prev.count; ++i)
            {
                if (!next.Contains(prev.handles[i]))
                {
                    if (void* obj = SafeGetObj(prev.handles[i]))
                        SafeSetSelected(obj, false);
                }
            }
            for (int i = 0; i < next.count; ++i)
            {
                if (!prev.Contains(next.handles[i]))
                {
                    if (void* obj = SafeGetObj(next.handles[i]))
                        SafeSetSelected(obj, true);
                }
            }
            if (next.count > 0)
            {
                WriteBytes(panelBase + kSelectListOffset, next.handles, static_cast<size_t>(next.count) * 4);
            }
            const int32_t count = next.count;
            WriteBytes(panelBase + kSelectNumOffset, &count, sizeof(count));
            const int32_t neg1 = -1;
            const uint32_t zero = 0;
            WriteBytes(panelBase + kCurrentItemOffset, &neg1, sizeof(neg1));
            WriteBytes(panelBase + kItemSelectedOffset, &zero, sizeof(zero));
        }

        void ClearMemberMode()
        {
            g_MemberMode = MemberMode::None;
            g_MemberGroup.store(-1, std::memory_order_release);
            g_SelectSingleCount = 0;
        }

        // ---- 4 Hz BZ2 auto-grouper (slots 4..34 -> F1..F10) -----------------

        void RunAutoGroupScan()
        {
            if (!g_Active.load(std::memory_order_acquire) || !g_HooksReady || !IsWorldInteractive())
                return;
            if (!g_FnGetTeam || !ControlPanelIdentityOk())
                return;

            void* team = nullptr;
            __try { team = g_FnGetTeam(); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return; }
            if (!team)
                return;

            const uintptr_t panelBase = g_ControlPanelAddr;
            Policy::HandleList groups[Policy::kGroupCount];
            char groupOdfBuf[Policy::kGroupCount][kClassOdfChars + 1] = {};
            const char* groupOdfs[Policy::kGroupCount] = {};
            bool groupHomo[Policy::kGroupCount] = {};
            int groupCounts[Policy::kGroupCount] = {};

            for (int g = 0; g < Policy::kGroupCount; ++g)
            {
                int32_t rawN = 0;
                ReadBytes(panelBase + kGroupNumOffset + static_cast<size_t>(g) * 4, &rawN, sizeof(rawN));
                groups[g] = ReadLiveGroup(panelBase, g);
                if (groups[g].count != rawN)
                    WriteGroup(panelBase, g, groups[g]);

                groupCounts[g] = groups[g].count;
                groupHomo[g] = true;
                for (int i = 0; i < groups[g].count; ++i)
                {
                    char odf[kClassOdfChars + 1] = {};
                    if (SafeReadOdf(SafeGetObj(groups[g].handles[i]), odf))
                    {
                        if (groupOdfBuf[g][0] == '\0')
                            std::memcpy(groupOdfBuf[g], odf, sizeof(odf));
                        else if (!Policy::OdfEqualsIgnoreCase(groupOdfBuf[g], odf))
                            groupHomo[g] = false;
                    }
                }
                groupOdfs[g] = groupOdfBuf[g][0] ? groupOdfBuf[g] : nullptr;
            }

            // Scan Team slots 4..34 (Constructor, Offense, Defense, Utility).
            void* teamSlots[Policy::kMaxMobileUnitTeamSlot - Policy::kMinMobileUnitTeamSlot + 1] = {};
            if (!ReadBytes(reinterpret_cast<uintptr_t>(team) + static_cast<size_t>(Policy::kMinMobileUnitTeamSlot) * 4,
                           teamSlots, sizeof(teamSlots)))
                return;

            for (size_t i = 0; i < sizeof(teamSlots) / sizeof(teamSlots[0]); ++i)
            {
                void* obj = teamSlots[i];
                if (!obj || !SafeCanCommand(obj))
                    continue;
                const uint32_t handle = SafeGetHandle(obj);
                if (handle == 0)
                    continue;

                bool alreadyGrouped = false;
                for (int g = 0; g < Policy::kGroupCount; ++g)
                {
                    if (groups[g].Contains(handle))
                    {
                        alreadyGrouped = true;
                        break;
                    }
                }
                if (alreadyGrouped)
                    continue;

                char odf[kClassOdfChars + 1] = {};
                SafeReadOdf(obj, odf);
                const int slot = Policy::PickAutoGroupSlot(odf, groupOdfs, groupHomo, groupCounts);
                if (slot < 0)
                    continue;

                if (groups[slot].AppendUnique(handle))
                {
                    WriteGroup(panelBase, slot, groups[slot]);
                    groupCounts[slot] = groups[slot].count;
                    if (groupCounts[slot] == 1 && odf[0] != '\0')
                    {
                        std::memcpy(groupOdfBuf[slot], odf, sizeof(odf));
                        groupOdfs[slot] = groupOdfBuf[slot];
                        groupHomo[slot] = true;
                    }
                    LogBudgeted(L"[BZ2CTRL] auto-grouped teamSlot=%d handle=0x%08X odf=%hs -> F%d (count=%d)\n",
                                static_cast<int>(Policy::kMinMobileUnitTeamSlot + i),
                                handle, odf[0] ? odf : "?", slot + 1, groupCounts[slot]);
                }
            }
        }

        // ---- ControlPanel::Render scope (BeforeRender / AfterRender) --------

        bool Bz2BeforeRender(void* panel)
        {
            g_RenderSave.active = false;
            g_RenderSave.slotsSwapped = false;
            g_RemappedThisFrame = false;

            if (!g_Active.load(std::memory_order_acquire) || !g_HooksReady)
                return false;
            if (reinterpret_cast<uintptr_t>(panel) != g_ControlPanelAddr)
                return false;
            if (!IsWorldInteractive())
                return false;

            const uintptr_t panelBase = g_ControlPanelAddr;

            // Clear stale stock itemEverAvailable bits once when entering BZ2 mode.
            if (g_ClearEverAvailablePending.exchange(false, std::memory_order_acq_rel))
            {
                const uint32_t zero = 0;
                const int32_t neg1 = -1;
                WriteBytes(panelBase + kItemEverAvailableOffset, &zero, sizeof(zero));
                WriteBytes(panelBase + kCurrentItemOffset, &neg1, sizeof(neg1));
                WriteBytes(panelBase + kItemSelectedOffset, &zero, sizeof(zero));
                ClearMemberMode();
            }

            void* team = nullptr;
            if (g_FnGetTeam)
            {
                __try { team = g_FnGetTeam(); }
                __except (EXCEPTION_EXECUTE_HANDLER) { team = nullptr; }
            }

            // 1. Intercept F1-F10 group_select_0..9 for BZ2 Toggle / Ctrl+Move / Split.
            if (g_InputsAddr)
            {
                uint8_t groupKeys[Policy::kGroupCount] = {};
                if (ReadBytes(g_InputsAddr + kInpGroupSelect0, groupKeys, sizeof(groupKeys)))
                {
                    int pressedGroup = -1;
                    for (int g = 0; g < Policy::kGroupCount; ++g)
                    {
                        if (groupKeys[g] != 0)
                        {
                            pressedGroup = g;
                            const uint8_t z = 0;
                            WriteBytes(g_InputsAddr + kInpGroupSelect0 + static_cast<size_t>(g), &z, 1);
                            break;
                        }
                    }

                    if (pressedGroup >= 0)
                    {
                        const bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
                        Policy::HandleList sel = ReadLiveSelection(panelBase);
                        const bool baseSel = IsSelectionBaseBuilding(team, sel);

                        Policy::HandleList groups[Policy::kGroupCount];
                        for (int g = 0; g < Policy::kGroupCount; ++g)
                            groups[g] = ReadLiveGroup(panelBase, g);

                        if (ctrlDown || (g_MemberMode == MemberMode::SplitGroup && sel.count > 0 && !baseSel))
                        {
                            // In BZ2, base buildings cannot be moved into F-groups.
                            Policy::HandleList movable = baseSel ? Policy::HandleList{} : sel;
                            const Policy::MoveResult res = Policy::ApplyGroupMove(pressedGroup, movable, groups);
                            if (res == Policy::MoveResult::Moved)
                            {
                                for (int g = 0; g < Policy::kGroupCount; ++g)
                                    WriteGroup(panelBase, g, groups[g]);
                                ClearMemberMode();
                                SafePlaySound("mnu_clik.wav");
                            }
                            else if (res == Policy::MoveResult::EnterSplitGroup)
                            {
                                SafeSelectNone(panel);
                                g_MemberMode = MemberMode::SplitGroup;
                                g_MemberGroup.store(pressedGroup, std::memory_order_release);
                                const int32_t zeroItem = 0;
                                const uint32_t bit0 = 1u;
                                WriteBytes(panelBase + kCurrentItemOffset, &zeroItem, sizeof(zeroItem));
                                WriteBytes(panelBase + kItemSelectedOffset, &bit0, sizeof(bit0));
                                SafePlaySound("mnu_next.wav");
                            }
                        }
                        else
                        {
                            ClearMemberMode();
                            Policy::HandleList nextSel = sel;
                            const Policy::ToggleResult res = Policy::ApplyGroupToggle(groups[pressedGroup], baseSel, nextSel);
                            if (res == Policy::ToggleResult::AddGroup)
                            {
                                ApplySelectionToPanel(panelBase, sel, nextSel);
                                SafePlaySound("mnu_next.wav");
                            }
                            else if (res == Policy::ToggleResult::DeselectGroup)
                            {
                                ApplySelectionToPanel(panelBase, sel, nextSel);
                                SafePlaySound("mnu_back.wav");
                            }
                        }
                    }
                }
            }

            // 2. Handle ` (~) press: Nav Beacons (root) or Select Single (>1 selected).
            if (g_GravePressedPending.exchange(false, std::memory_order_acq_rel))
            {
                Policy::HandleList sel = ReadLiveSelection(panelBase);
                int32_t curItem = -1;
                ReadBytes(panelBase + kCurrentItemOffset, &curItem, sizeof(curItem));

                if (sel.count == 0 && curItem < 0 && team)
                {
                    // Check if any nav beacon exists in Team slots 35..44.
                    void* navs[10] = {};
                    bool hasNav = false;
                    if (ReadBytes(reinterpret_cast<uintptr_t>(team) + 35 * 4, navs, sizeof(navs)))
                    {
                        for (void* n : navs)
                        {
                            if (n != nullptr) { hasNav = true; break; }
                        }
                    }
                    if (hasNav)
                    {
                        ClearMemberMode();
                        const int32_t navRow = Policy::kBz2NavRow;
                        const uint32_t navBit = 1u << Policy::kBz2NavRow;
                        WriteBytes(panelBase + kCurrentItemOffset, &navRow, sizeof(navRow));
                        WriteBytes(panelBase + kItemSelectedOffset, &navBit, sizeof(navBit));
                        SafePlaySound("mnu_next.wav");
                    }
                }
                else if (sel.count > 1 && !IsSelectionBaseBuilding(team, sel))
                {
                    g_SelectSingleCount = (sel.count < Policy::kMemberMenuCapacity) ? sel.count : Policy::kMemberMenuCapacity;
                    for (int i = 0; i < g_SelectSingleCount; ++i)
                        g_SelectSingleHandles[i] = sel.handles[i];
                    SafeSelectNone(panel);
                    g_MemberMode = MemberMode::SelectSingle;
                    g_MemberGroup.store(-1, std::memory_order_release);
                    const int32_t zeroItem = 0;
                    const uint32_t bit0 = 1u;
                    WriteBytes(panelBase + kCurrentItemOffset, &zeroItem, sizeof(zeroItem));
                    WriteBytes(panelBase + kItemSelectedOffset, &bit0, sizeof(bit0));
                    SafePlaySound("mnu_next.wav");
                }
            }

            // 3. Check if an active SplitGroup / SelectSingle member list should close.
            if (g_MemberMode != MemberMode::None)
            {
                int32_t curItem = -1;
                int32_t selNum = 0;
                uint8_t menuBack = 0;
                ReadBytes(panelBase + kCurrentItemOffset, &curItem, sizeof(curItem));
                ReadBytes(panelBase + kSelectNumOffset, &selNum, sizeof(selNum));
                uint8_t multi = 0;
                if (g_InputsAddr)
                {
                    ReadBytes(g_InputsAddr + kInpMenuBack, &menuBack, 1);
                    ReadBytes(g_InputsAddr + kInpCmdMulti, &multi, 1); // LeftShift in input_bz2.map
                }

                if (menuBack != 0 || curItem != 0 || (g_MemberMode == MemberMode::SelectSingle && selNum > 0 && multi == 0))
                {
                    ClearMemberMode();
                }
            }

            // 4. Save stock MENU_ITEM[0..8], SAT_IDX, NAV_IDX and swap to BZ2 layout.
            if (!ReadBytes(g_MenuItemsAddr, g_RenderSave.stockMenu, sizeof(g_RenderSave.stockMenu)) ||
                !ReadBytes(g_SatIdxAddr, &g_RenderSave.stockSatIdx, sizeof(g_RenderSave.stockSatIdx)) ||
                !ReadBytes(g_NavIdxAddr, &g_RenderSave.stockNavIdx, sizeof(g_RenderSave.stockNavIdx)))
            {
                return false;
            }

            Policy::MenuItemEntry bz2Menu[Policy::kRootMenuCount] = {};
            int32_t bz2SatIdx = Policy::kBz2SatelliteRow;
            int32_t bz2NavIdx = Policy::kBz2NavRow;
            Policy::BuildBz2RootMenu(g_RenderSave.stockMenu, bz2Menu, bz2SatIdx, bz2NavIdx);

            // If SplitGroup or SelectSingle is open, temporarily overlay row 0 -> Team slots 5..14
            // with the member objects so stock ControlPanel renders and handles 1-0 clicks natively.
            if (g_MemberMode != MemberMode::None && team)
            {
                void* memberObjs[Policy::kMemberMenuCapacity] = {};
                int memberCount = 0;

                if (g_MemberMode == MemberMode::SplitGroup)
                {
                    const int g = g_MemberGroup.load(std::memory_order_acquire);
                    if (g >= 0 && g < Policy::kGroupCount)
                    {
                        Policy::HandleList grp = ReadLiveGroup(panelBase, g);
                        for (int i = 0; i < grp.count && memberCount < Policy::kMemberMenuCapacity; ++i)
                        {
                            if (void* obj = SafeGetObj(grp.handles[i]))
                                memberObjs[memberCount++] = obj;
                        }
                    }
                }
                else if (g_MemberMode == MemberMode::SelectSingle)
                {
                    for (int i = 0; i < g_SelectSingleCount && memberCount < Policy::kMemberMenuCapacity; ++i)
                    {
                        void* obj = SafeGetObj(g_SelectSingleHandles[i]);
                        if (obj && SafeCanCommand(obj))
                            memberObjs[memberCount++] = obj;
                    }
                }

                if (memberCount > 0 &&
                    ReadBytes(reinterpret_cast<uintptr_t>(team) + 5 * 4,
                              g_RenderSave.savedTeamSlots, sizeof(g_RenderSave.savedTeamSlots)))
                {
                    g_RenderSave.team = team;
                    g_RenderSave.slotsSwapped = WriteBytes(reinterpret_cast<uintptr_t>(team) + 5 * 4,
                                                           memberObjs, sizeof(memberObjs));
                    if (g_RenderSave.slotsSwapped)
                    {
                        bz2Menu[0] = g_RenderSave.stockMenu[Policy::kStockOffenseRow];
                    }
                }
                else
                {
                    ClearMemberMode();
                }
            }

            if (!WriteBytes(g_MenuItemsAddr, bz2Menu, sizeof(bz2Menu)) ||
                !WriteBytes(g_SatIdxAddr, &bz2SatIdx, sizeof(bz2SatIdx)) ||
                !WriteBytes(g_NavIdxAddr, &bz2NavIdx, sizeof(bz2NavIdx)))
            {
                // Roll back partially written state.
                WriteBytes(g_MenuItemsAddr, g_RenderSave.stockMenu, sizeof(g_RenderSave.stockMenu));
                WriteBytes(g_SatIdxAddr, &g_RenderSave.stockSatIdx, sizeof(g_RenderSave.stockSatIdx));
                WriteBytes(g_NavIdxAddr, &g_RenderSave.stockNavIdx, sizeof(g_RenderSave.stockNavIdx));
                if (g_RenderSave.slotsSwapped && g_RenderSave.team)
                {
                    WriteBytes(reinterpret_cast<uintptr_t>(g_RenderSave.team) + 5 * 4,
                               g_RenderSave.savedTeamSlots, sizeof(g_RenderSave.savedTeamSlots));
                    g_RenderSave.slotsSwapped = false;
                }
                return false;
            }

            g_RenderSave.active = true;
            return true;
        }

        void Bz2AfterRender(void*)
        {
            if (!g_RenderSave.active)
                return;
            WriteBytes(g_MenuItemsAddr, g_RenderSave.stockMenu, sizeof(g_RenderSave.stockMenu));
            WriteBytes(g_SatIdxAddr, &g_RenderSave.stockSatIdx, sizeof(g_RenderSave.stockSatIdx));
            WriteBytes(g_NavIdxAddr, &g_RenderSave.stockNavIdx, sizeof(g_RenderSave.stockNavIdx));
            if (g_RenderSave.slotsSwapped && g_RenderSave.team)
            {
                WriteBytes(reinterpret_cast<uintptr_t>(g_RenderSave.team) + 5 * 4,
                           g_RenderSave.savedTeamSlots, sizeof(g_RenderSave.savedTeamSlots));
            }
            g_RenderSave.slotsSwapped = false;
            g_RenderSave.active = false;
        }

        // ---- ControlPanel::UpdateMenuItems detour (0x004A6F70) --------------

        void __fastcall UpdateMenuItemsHook(void* panel, void*)
        {
            if (g_Active.load(std::memory_order_acquire) && !g_RemappedThisFrame &&
                reinterpret_cast<uintptr_t>(panel) == g_ControlPanelAddr)
            {
                Policy::ModeListData in = {};
                if (ReadBytes(g_ControlPanelAddr + kModeListOffset, &in, sizeof(in)))
                {
                    Policy::ModeListData out = {};
                    if (Policy::RemapUnitModeListToBz2(in, out))
                    {
                        WriteBytes(g_ControlPanelAddr + kModeListOffset, &out, sizeof(out));
                    }
                    g_RemappedThisFrame = true;
                }
            }
            if (g_OrigUpdateMenuItems)
                g_OrigUpdateMenuItems(panel);
        }

        // ---- Native keys without an input.map command ----------------------

        void TickBz2NativeKeys()
        {
            if (!g_InputsAddr || !IsWorldInteractive() || !IsGameWindowForeground())
            {
                g_PrevKeys = {};
                return;
            }

            // Do not react while chat or text entry suppresses game input.
            uint32_t suppressed = 0;
            if (ReadBytes(g_InputsAddr + kInpSuppressed, &suppressed, sizeof(suppressed)) && suppressed != 0)
            {
                g_PrevKeys = {};
                return;
            }

            const bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool altDown = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;

            // L -> headlights toggle (BZ2; BZ98 has no headlight command).
            const bool lDown = (GetAsyncKeyState('L') & 0x8000) != 0;
            const bool lRising = lDown && !g_PrevKeys.keyL;
            g_PrevKeys.keyL = lDown;
            if (lRising && !ctrlDown && !altDown)
                TogglePlayerHeadlightsFromHotkey();

            // ` (~) -> Nav Beacons (root) or Select Single (>1 unit selected),
            // handled in Bz2BeforeRender.
            const bool graveDown = (GetAsyncKeyState(VK_OEM_3) & 0x8000) != 0;
            const bool graveRising = graveDown && !g_PrevKeys.keyGrave;
            g_PrevKeys.keyGrave = graveDown;
            if (graveRising && !ctrlDown && !altDown)
                g_GravePressedPending.store(true, std::memory_order_release);
        }

        // ---- input_bz2.map redirect -----------------------------------------

        bool ReadCString(uintptr_t addr, char* out, size_t cap)
        {
            if (!ReadBytes(addr, out, cap))
                return false;
            out[cap - 1] = '\0';
            return true;
        }

        // Binds the operand sites and checks every one still points at the
        // stock "input.map" string. All or nothing.
        bool BindInputMapRedirect()
        {
            const HookEngine::EngineRow rows[] = {
                { kMapNameSiteRows[0], &g_MapNameSites[0] },
                { kMapNameSiteRows[1], &g_MapNameSites[1] },
                { kMapNameSiteRows[2], &g_MapNameSites[2] },
                { kMapNameSiteRows[3], &g_MapNameSites[3] },
                { kMapNameSiteRows[4], &g_MapNameSites[4] },
                { kMapNameSiteRows[5], &g_MapNameSites[5] },
                { "Bz2InputMapDirPushPrimary", &g_MapDirPushPrimary },
                { "Bz2InputMapDirPushSecondary", &g_MapDirPushSecondary },
                { "Bz2InputMapLoadedFlagCmp", &g_MapLoadedCmp },
                { "Bz2GameKeyMapName", &g_GameKeyNameSite },
                { "Bz2GameKeyMapDirPush", &g_GameKeyDirPush },
                { "Bz2GameKeyTableInit", &g_GameKeyTableInit },
                { "ReloadGameKeyMap", &g_GameKeyLoaderAddr },
            };
            if (!HookEngine::BindEngineRows("BZ2 control scheme (key maps)", rows))
                return false;

            uint32_t stockImm = 0;
            for (int i = 0; i < kMapNameSiteCount; ++i)
            {
                uint32_t imm = 0;
                if (!ReadBytes(g_MapNameSites[i] + kMapNameImmOffset[i], &imm, sizeof(imm)) ||
                    (i > 0 && imm != stockImm))
                {
                    Log(L"[BZ2CTRL] input map operand mismatch at 0x%08X\n", g_MapNameSites[i]);
                    return false;
                }
                stockImm = imm;
            }
            char name[sizeof(kStockInputMapFileName)] = {};
            if (!ReadCString(stockImm, name, sizeof(name)) || std::strcmp(name, kStockInputMapFileName) != 0)
            {
                Log(L"[BZ2CTRL] input map operand 0x%08X is not \"input.map\"\n", stockImm);
                return false;
            }
            if (!ReadBytes(g_MapDirPushPrimary + 1, &g_MapDirPrimaryAddr, sizeof(uint32_t)) ||
                !ReadBytes(g_MapDirPushSecondary + 1, &g_MapDirSecondaryAddr, sizeof(uint32_t)) ||
                !ReadBytes(g_MapLoadedCmp + 2, &g_MapLoadedFlagAddr, sizeof(uint32_t)))
            {
                return false;
            }

            uint32_t gameKeyImm = 0;
            char gameKeyName[sizeof(kStockGameKeyMapFileName)] = {};
            if (!ReadBytes(g_GameKeyNameSite + 1, &gameKeyImm, sizeof(gameKeyImm)) ||
                !ReadCString(gameKeyImm, gameKeyName, sizeof(gameKeyName)) ||
                std::strcmp(gameKeyName, kStockGameKeyMapFileName) != 0)
            {
                Log(L"[BZ2CTRL] gamekey map operand 0x%08X is not \"gamekey.map\"\n", gameKeyImm);
                return false;
            }
            if (!ReadBytes(g_GameKeyDirPush + 1, &g_GameKeyDirAddr, sizeof(uint32_t)) ||
                !ReadBytes(g_GameKeyTableInit + 2, &g_GameKeyTableAddr, sizeof(uint32_t)))
            {
                return false;
            }
            g_StockGameKeyNameImm = gameKeyImm;
            g_StockMapNameImm = stockImm;
            return true;
        }

        std::string MapDirectory(uint32_t dirAddr)
        {
            char dir[MAX_PATH] = {};
            if (!dirAddr || !ReadCString(dirAddr, dir, sizeof(dir)) || dir[0] == '\0')
                return {};
            std::string out = dir;
            if (out.back() != '\\' && out.back() != '/')
                out += '\\';
            return out;
        }

        bool FileExistsA(const std::string& path)
        {
            const DWORD attrs = GetFileAttributesA(path.c_str());
            return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
        }

        bool ReadWholeFile(const std::string& path, std::string& out)
        {
            HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                return false;
            LARGE_INTEGER size = {};
            bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20);
            if (ok)
            {
                out.resize(static_cast<size_t>(size.QuadPart));
                DWORD read = 0;
                ok = ReadFile(h, &out[0], static_cast<DWORD>(out.size()), &read, nullptr) && read == out.size();
            }
            CloseHandle(h);
            return ok;
        }

        using MapTransform = std::string (*)(const std::string&);

        // Writes `target` from `source` through `transform` via a temp file.
        // Without `replace` an existing target wins, also one that appears
        // meanwhile.
        bool WriteDerivedMapFile(const std::string& source, const std::string& target,
                                 MapTransform transform, bool replace)
        {
            std::string text;
            if (!ReadWholeFile(source, text))
            {
                Log(L"[BZ2CTRL] could not read %hs\n", source.c_str());
                return false;
            }
            text = transform(text);
            const std::string temp = target + ".openshim.tmp";
            HANDLE h = CreateFileA(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE)
            {
                Log(L"[BZ2CTRL] could not create %hs (error %lu)\n", temp.c_str(), GetLastError());
                return false;
            }
            DWORD written = 0;
            const bool wrote = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
                               written == text.size();
            CloseHandle(h);
            const DWORD moveFlags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
            if (!wrote || !MoveFileExA(temp.c_str(), target.c_str(), moveFlags))
            {
                const DWORD err = GetLastError();
                DeleteFileA(temp.c_str());
                if (!replace && FileExistsA(target))
                    return true;
                Log(L"[BZ2CTRL] could not write %hs (error %lu)\n", target.c_str(), err);
                return false;
            }
            Log(L"[BZ2CTRL] %hs %hs from %hs\n", replace ? "rebuilt" : "created", target.c_str(), source.c_str());
            return true;
        }

        // Finds `bz2Name` in the first of `dirs` that has it (the engine's
        // search order) or creates it next to the first `stockName` found.
        // Never replaces an existing file.
        bool EnsureDerivedMapFile(const std::string* dirs, size_t dirCount, const char* stockName,
                                  const char* bz2Name, MapTransform transform, std::string& outPath)
        {
            for (size_t i = 0; i < dirCount; ++i)
            {
                if (!dirs[i].empty() && FileExistsA(dirs[i] + bz2Name))
                {
                    outPath = dirs[i] + bz2Name;
                    return true;
                }
            }
            for (size_t i = 0; i < dirCount; ++i)
            {
                if (dirs[i].empty() || !FileExistsA(dirs[i] + stockName))
                    continue;
                if (!WriteDerivedMapFile(dirs[i] + stockName, dirs[i] + bz2Name, transform, false))
                    return false;
                outPath = dirs[i] + bz2Name;
                return true;
            }
            Log(L"[BZ2CTRL] no %hs found to derive %hs from\n", stockName, bz2Name);
            return false;
        }

        // First stock map in the engine's search order, or empty.
        std::string FindStockMap(const std::string* dirs, size_t dirCount, const char* stockName)
        {
            for (size_t i = 0; i < dirCount; ++i)
            {
                if (!dirs[i].empty() && FileExistsA(dirs[i] + stockName))
                    return dirs[i] + stockName;
            }
            return {};
        }

        // The engine formats "<folder><map name>" into 260-byte stack buffers
        // (0x620010, 0x61F1C0, 0x61F650). The BZ2 names are longer than the
        // stock ones, so refuse a folder whose path would no longer fit.
        bool Bz2MapPathsFit(const std::string* dirs, size_t dirCount, const char* bz2Name)
        {
            for (size_t i = 0; i < dirCount; ++i)
            {
                if (!dirs[i].empty() && dirs[i].size() + std::strlen(bz2Name) + 1 > 259)
                {
                    Log(L"[BZ2CTRL] map folder path too long for %hs (%u chars); scheme unavailable\n",
                        bz2Name, static_cast<unsigned>(dirs[i].size()));
                    return false;
                }
            }
            return true;
        }

        bool EnsureBz2MapFiles(std::string& inputPath, std::string& gameKeyPath)
        {
            const std::string inputDirs[2] = { MapDirectory(g_MapDirPrimaryAddr), MapDirectory(g_MapDirSecondaryAddr) };
            const std::string gameKeyDirs[1] = { MapDirectory(g_GameKeyDirAddr) };
            if (!Bz2MapPathsFit(inputDirs, 2, kBz2InputMapFileName) ||
                !Bz2MapPathsFit(gameKeyDirs, 1, kBz2GameKeyMapFileName))
                return false;
            return EnsureDerivedMapFile(inputDirs, 2, kStockInputMapFileName, kBz2InputMapFileName,
                                        &Policy::BuildBz2InputMapText, inputPath) &&
                   EnsureDerivedMapFile(gameKeyDirs, 1, kStockGameKeyMapFileName, kBz2GameKeyMapFileName,
                                        &Policy::BuildBz2GameKeyMapText, gameKeyPath);
        }

        // Points both map-name operand sets at the BZ2 names (on) or the stock
        // strings (off).
        bool WriteMapNameOperands(bool bz2)
        {
            const uint32_t inputValue = bz2 ? static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_Bz2InputMapName))
                                            : g_StockMapNameImm;
            const uint32_t gameKeyValue = bz2 ? static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_Bz2GameKeyMapName))
                                              : g_StockGameKeyNameImm;
            for (int i = 0; i < kMapNameSiteCount; ++i)
            {
                if (!WritePatchBytes(g_MapNameSites[i] + kMapNameImmOffset[i],
                                     reinterpret_cast<const uint8_t*>(&inputValue), sizeof(inputValue)))
                {
                    return false;
                }
            }
            return WritePatchBytes(g_GameKeyNameSite + 1, reinterpret_cast<const uint8_t*>(&gameKeyValue),
                                   sizeof(gameKeyValue));
        }

        bool InputMapTablesLoaded()
        {
            uint32_t loaded = 0;
            return g_MapLoadedFlagAddr && ReadBytes(g_MapLoadedFlagAddr, &loaded, sizeof(loaded)) && loaded != 0;
        }

        // Re-reads both maps into the live tables (both are loaded together at
        // startup, after which the input loaded flag is set). Tries both even
        // if the first fails.
        bool ReloadKeyMapsLive()
        {
            if (!InputMapTablesLoaded())
                return true; // startup will read whichever name is patched in
            const bool input = ReloadInputMapTablesLive();
            const bool gameKey = SafeReloadGameKeyTable();
            if (!input || !gameKey)
                Log(L"[BZ2CTRL] live key map reload failed (input %hs, gamekey %hs)\n",
                    input ? "ok" : "FAILED", gameKey ? "ok" : "FAILED");
            return input && gameKey;
        }

        void SetRedirectState(bool on, const std::string& inputPath, const std::string& gameKeyPath)
        {
            g_MapRedirected = on;
            g_ActiveMapPath = on ? inputPath : std::string();
            g_ActiveGameKeyMapPath = on ? gameKeyPath : std::string();
        }

        bool g_KeyMapsNeedRestart = false;

        // Points the engine at the BZ2 maps (on) or the stock maps (off) and
        // reloads the live tables. Turning on is all or nothing: if either map
        // fails to load, both go back to stock. Frame thread only.
        bool SetKeyMapRedirect(bool on)
        {
            if (!g_StockMapNameImm || !g_StockGameKeyNameImm)
                return false;
            std::string inputPath;
            std::string gameKeyPath;
            if (on && !EnsureBz2MapFiles(inputPath, gameKeyPath))
                return false;

            if (!WriteMapNameOperands(on))
            {
                WriteMapNameOperands(false);
                SetRedirectState(false, {}, {});
                Log(L"[BZ2CTRL] could not patch the key map operands\n");
                return false;
            }
            SetRedirectState(on, inputPath, gameKeyPath);

            if (!ReloadKeyMapsLive())
            {
                if (on)
                {
                    // Never run half on: back to both stock maps.
                    WriteMapNameOperands(false);
                    SetRedirectState(false, {}, {});
                    if (!ReloadKeyMapsLive())
                        g_KeyMapsNeedRestart = true;
                }
                else
                {
                    g_KeyMapsNeedRestart = true;
                }
                return false;
            }
            Log(L"[BZ2CTRL] key maps now %hs + %hs\n",
                on ? inputPath.c_str() : kStockInputMapFileName,
                on ? gameKeyPath.c_str() : kStockGameKeyMapFileName);
            return true;
        }

        void SyncInputMapRedirect()
        {
            const bool want = g_Enabled && g_HooksReady && !g_MapFailed;
            if (want == g_MapRedirected || !g_HooksReady)
                return;
            if (!SetKeyMapRedirect(want))
            {
                if (want)
                    g_MapFailed = true;
                if (g_KeyMapsNeedRestart)
                {
                    // Tables may still hold the other scheme's keys.
                    MarkOptionHookFailed("Bz2ControlScheme",
                                         "Restart Battlezone: the key maps could not be reloaded (see openshim.log).");
                }
                else if (want)
                {
                    MarkOptionHookFailed("Bz2ControlScheme",
                                         "Unavailable: input_bz2.map/gamekey_bz2.map could not be created or loaded (see openshim.log).");
                }
            }
            RefreshBz2ControlSchemeState();
        }

        // ---- JMP5 trampoline helper (6-byte prologue, no relative ops) ------

        bool InstallJmp5Detour(uintptr_t targetAddr, size_t stealLen, void* detourFn,
                               uint8_t*& outTrampoline, void** outOrigFn)
        {
            if (targetAddr < 0x10000 || stealLen < 5 || !detourFn || !outOrigFn)
                return false;

            auto* tramp = static_cast<uint8_t*>(
                VirtualAlloc(nullptr, stealLen + 5, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            if (!tramp)
                return false;

            if (!ReadBytes(targetAddr, tramp, stealLen))
            {
                VirtualFree(tramp, 0, MEM_RELEASE);
                return false;
            }

            const uintptr_t resumeAddr = targetAddr + stealLen;
            tramp[stealLen] = 0xE9;
            const int32_t backRel = static_cast<int32_t>(
                resumeAddr - (reinterpret_cast<uintptr_t>(tramp) + stealLen + 5));
            std::memcpy(tramp + stealLen + 1, &backRel, sizeof(backRel));
            FlushInstructionCache(GetCurrentProcess(), tramp, stealLen + 5);

            DWORD oldProt = 0;
            if (!VirtualProtect(reinterpret_cast<void*>(targetAddr), stealLen, PAGE_EXECUTE_READWRITE, &oldProt))
            {
                VirtualFree(tramp, 0, MEM_RELEASE);
                return false;
            }

            uint8_t patch[16] = {};
            patch[0] = 0xE9;
            const int32_t fwdRel = static_cast<int32_t>(
                reinterpret_cast<uintptr_t>(detourFn) - (targetAddr + 5));
            std::memcpy(patch + 1, &fwdRel, sizeof(fwdRel));
            for (size_t i = 5; i < stealLen; ++i)
                patch[i] = 0x90;

            std::memcpy(reinterpret_cast<void*>(targetAddr), patch, stealLen);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(targetAddr), stealLen);
            DWORD tmp = 0;
            VirtualProtect(reinterpret_cast<void*>(targetAddr), stealLen, oldProt, &tmp);

            outTrampoline = tramp;
            *outOrigFn = tramp;
            return true;
        }

        bool TryInstallHooks()
        {
            if (g_HooksReady)
                return true;
            if (reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) != 0x00400000)
                return false;

            const HookEngine::EngineRow rows[] = {
                { "ControlPanelGlobal", &g_ControlPanelAddr },
                { "ControlPanelVtable", &g_ControlPanelVtableAddr },
                { "ControlPanelMenuItems", &g_MenuItemsAddr },
                { "ControlPanelSatelliteIndex", &g_SatIdxAddr },
                { "ControlPanelNavIndex", &g_NavIdxAddr },
                { "HudFadeCommandInputs", &g_InputsAddr },
                { "GameObjectHandleGetObj", &g_GetObjAddr },
                { "HudFadeGetTeam", &g_GetTeamAddr },
                { "TeamGetSlot", &g_TeamGetSlotAddr },
                { "ControlPanelSelectNone", &g_SelectNoneAddr },
                { "GameObjectSetSelected", &g_SetSelectedAddr },
                { "ControlPanelUpdateMenuItems", &g_UpdateMenuItemsAddr },
            };
            if (!HookEngine::BindEngineRows("BZ2 control scheme", rows))
                return false;
            if (!ControlPanelIdentityOk())
            {
                Log(L"[BZ2CTRL] ControlPanel identity check failed\n");
                return false;
            }

            // Optional rows (degrade gracefully if absent).
            const HookEngine::EngineRow optEdit[] = { { "InputEditModeFlag", &g_EditModeFlagAddr } };
            HookEngine::BindEngineRows("BZ2 control scheme (edit flag)", optEdit);
            g_PlaySoundAddr = HookEngine::ResolveNamedAddress("PlayGlobalSound");

            // Validate expected 6-byte prologues before detouring.
            uint8_t updatePrologue[6] = {};
            const uint8_t expectedUpdate[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C };
            if (!ReadBytes(g_UpdateMenuItemsAddr, updatePrologue, 6) ||
                std::memcmp(updatePrologue, expectedUpdate, 6) != 0)
            {
                Log(L"[BZ2CTRL] ControlPanelUpdateMenuItems prologue mismatch at 0x%08X\n", g_UpdateMenuItemsAddr);
                return false;
            }
            if (!BindInputMapRedirect())
            {
                Log(L"[BZ2CTRL] input map redirect sites did not bind\n");
                return false;
            }

            g_FnGetObj = reinterpret_cast<FnGetObj>(g_GetObjAddr);
            g_FnGetTeam = reinterpret_cast<FnGetTeam>(g_GetTeamAddr);
            g_FnSelectNone = reinterpret_cast<FnSelectNone>(g_SelectNoneAddr);
            g_FnSetSelected = reinterpret_cast<FnSetSelected>(g_SetSelectedAddr);
            g_FnPlaySound = reinterpret_cast<FnPlaySound>(g_PlaySoundAddr);

            if (!InstallJmp5Detour(g_UpdateMenuItemsAddr, 6,
                                   reinterpret_cast<void*>(&UpdateMenuItemsHook),
                                   g_UpdateMenuItemsTrampoline,
                                   reinterpret_cast<void**>(&g_OrigUpdateMenuItems)))
            {
                Log(L"[BZ2CTRL] failed to detour ControlPanelUpdateMenuItems\n");
                return false;
            }

            g_HooksReady = true;
            g_ScopePending.store(true, std::memory_order_release);

            // Optional rows for drawing F1-F10 group rows inside the empty lower
            // half of the left Command Panel while on the root menu.
            const HookEngine::EngineRow panelRows[] = {
                { "HudPaneBuffer", &g_PanelPaneAddr },
                { "UiFontContext", &g_PanelFontAddr },
                { "CommandMenuAltLayoutFlag", &g_PanelAltLayoutAddr },
                { "CommandMenuRowAnchors", &g_PanelAnchorsAddr },
                { "CommandMenuKeyInset", &g_PanelKeyInsetAddr },
                { "HudFadeFont", &g_PanelFontDrawAddr },
                { "CommandMenuTextHeight", &g_PanelTextHeightAddr },
                { "CommandMenuTextMeasure", &g_PanelTextMeasureAddr },
                { "HudFillRect", &g_PanelFillAddr },
                { "HudSpriteZ", &g_SpriteZAddr },
                { "GroupStripUnitNameRead", &g_UnitNameGuardAddr },
            };
            if (HookEngine::BindEngineRows("BZ2 control scheme (root panel draw)", panelRows))
            {
                g_PanelDrawReady = true;
                g_PostDrawPending.store(true, std::memory_order_release);
            }

            Log(L"[BZ2CTRL] hooks installed (ControlPanel=0x%08X, UpdateMenuItems=0x%08X, panelDraw=%d)\n",
                g_ControlPanelAddr, g_UpdateMenuItemsAddr, g_PanelDrawReady ? 1 : 0);
            return true;
        }
    }

    void ReloadBz2ControlSchemeConfig()
    {
        g_ConfigRead = true;
        const bool prev = g_Enabled;
        bool val = false;
        g_Enabled = TryGetUserConfigBool("Gameplay", "Bz2ControlScheme", val) ? val : false;
        if (g_Enabled != prev)
        {
            g_MapFailed = false;
            g_ClearEverAvailablePending.store(true, std::memory_order_release);
            if (!g_Enabled && g_HooksReady && g_ControlPanelAddr)
            {
                const uint32_t zero = 0;
                const int32_t neg1 = -1;
                WriteBytes(g_ControlPanelAddr + kItemEverAvailableOffset, &zero, sizeof(zero));
                WriteBytes(g_ControlPanelAddr + kCurrentItemOffset, &neg1, sizeof(neg1));
                WriteBytes(g_ControlPanelAddr + kItemSelectedOffset, &zero, sizeof(zero));
                ClearMemberMode();
                g_PrevKeys = {};
                g_GravePressedPending.store(false, std::memory_order_release);
            }
            Log(L"[BZ2CTRL] Bz2ControlScheme=%d\n", g_Enabled ? 1 : 0);
        }
        RefreshBz2ControlSchemeState();
    }

    void InstallBz2ControlSchemeIfPossible()
    {
        if (!g_ConfigRead)
            ReloadBz2ControlSchemeConfig();
        if (!g_Enabled)
            return;
        if (!TryInstallHooks())
        {
            MarkOptionHookFailed("Bz2ControlScheme",
                                 "Unavailable: BZ2 Control Scheme did not bind on this game build (see openshim.log).");
            return;
        }
        ClearOptionHookFailed("Bz2ControlScheme");
        RefreshBz2ControlSchemeState();
    }

    void RefreshBz2ControlSchemeState()
    {
        if (!g_ConfigRead)
            ReloadBz2ControlSchemeConfig();
        const bool want = g_Enabled && g_HooksReady && g_MapRedirected &&
                          g_ScopeInstalled.load(std::memory_order_acquire);
        g_Active.store(want, std::memory_order_release);
        if (!want)
            ClearMemberMode();
    }

    void TickBz2ControlScheme()
    {
        if (!g_ConfigRead)
            ReloadBz2ControlSchemeConfig();

        if (g_Enabled && !g_HooksReady && g_InstallAttempts < kMaxInstallAttempts)
        {
            ++g_InstallAttempts;
            if (TryInstallHooks())
                ClearOptionHookFailed("Bz2ControlScheme");
            else if (g_InstallAttempts >= kMaxInstallAttempts)
                MarkOptionHookFailed("Bz2ControlScheme",
                                     "Unavailable: BZ2 Control Scheme did not bind on this game build (see openshim.log).");
        }

        if (g_ScopePending.exchange(false, std::memory_order_acq_rel))
        {
            if (ContextualHud::RegisterCommandPanelRenderScope(&Bz2BeforeRender, &Bz2AfterRender))
            {
                g_ScopeInstalled.store(true, std::memory_order_release);
                Log(L"[BZ2CTRL] command panel render scope registered\n");
            }
            else
            {
                Log(L"[BZ2CTRL] command panel render scope unavailable\n");
                MarkOptionHookFailed("Bz2ControlScheme",
                                     "Unavailable: command panel render scope could not be registered.");
            }
            RefreshBz2ControlSchemeState();
        }

        if (g_PostDrawPending.exchange(false, std::memory_order_acq_rel))
        {
            if (ContextualHud::RegisterCommandPanelPostDraw(&Bz2RootPanelPostDraw))
                Log(L"[BZ2CTRL] root panel F1-F10 post-draw registered\n");
            else
                Log(L"[BZ2CTRL] root panel F1-F10 post-draw unavailable\n");
        }

        // Swap input.map <-> input_bz2.map when the option flips (also restores
        // the stock map after the scheme is turned off).
        SyncInputMapRedirect();

        if (!g_Active.load(std::memory_order_acquire))
            return;

        TickBz2NativeKeys();

        // Auto-grouping saves its user keypresses a stock peer must make, so
        // like [Gameplay] AutoGroupNewUnits it is single player only. The rest
        // of the scheme (key map, group arrays, order menu) is a layout and
        // stays on online.
        const bool singlePlayer = CoopGameplay::LocalAllowed(); // co-op too
        static int s_autoGroupLogged = -1;
        if (s_autoGroupLogged != (singlePlayer ? 1 : 0))
        {
            s_autoGroupLogged = singlePlayer ? 1 : 0;
            Log(singlePlayer ? L"[BZ2CTRL] auto-group on (single player)\n"
                             : L"[BZ2CTRL] auto-group off: network game\n");
        }
        const ULONGLONG now = GetTickCount64();
        if (singlePlayer && now - g_LastAutoGroupTick >= kAutoGroupPeriodMs)
        {
            g_LastAutoGroupTick = now;
            RunAutoGroupScan();
        }
    }

    void ResetBz2ControlScheme()
    {
        ClearMemberMode();
        g_PrevKeys = {};
        g_GravePressedPending.store(false, std::memory_order_release);
        g_ClearEverAvailablePending.store(true, std::memory_order_release);
        g_LastAutoGroupTick = 0;
        g_LogBudget = 32;
        RefreshBz2ControlSchemeState();
    }

    bool IsBz2ControlSchemeActive()
    {
        return g_Active.load(std::memory_order_acquire);
    }

    int Bz2ControlSchemeMemberGroup()
    {
        return g_MemberGroup.load(std::memory_order_acquire);
    }

    std::string Bz2ActiveInputMapPath()
    {
        if (!g_MapRedirected)
            return {};
        // Same search order as the engine (primary, then secondary folder):
        // a copy created later in the primary folder wins over the cached one.
        const std::string dirs[2] = { MapDirectory(g_MapDirPrimaryAddr), MapDirectory(g_MapDirSecondaryAddr) };
        for (const std::string& dir : dirs)
        {
            if (!dir.empty() && FileExistsA(dir + kBz2InputMapFileName))
                return dir + kBz2InputMapFileName;
        }
        return g_ActiveMapPath;
    }

    std::string Bz2ActiveGameKeyMapPath()
    {
        return g_MapRedirected ? g_ActiveGameKeyMapPath : std::string();
    }

    bool ClearAndReloadGameKeyTable()
    {
        return SafeReloadGameKeyTable();
    }

    // Options -> Controls Reset while the scheme is on: rebuilds both BZ2 maps
    // from the stock maps (BZ2 defaults on top of the player's BZ98 keys)
    // instead of writing stock defaults into them. Frame thread only.
    bool RebuildBz2KeyMapDefaults()
    {
        if (!g_MapRedirected)
            return false;
        const std::string inputDirs[2] = { MapDirectory(g_MapDirPrimaryAddr), MapDirectory(g_MapDirSecondaryAddr) };
        const std::string gameKeyDirs[1] = { MapDirectory(g_GameKeyDirAddr) };
        const std::string inputSource = FindStockMap(inputDirs, 2, kStockInputMapFileName);
        const std::string gameKeySource = FindStockMap(gameKeyDirs, 1, kStockGameKeyMapFileName);
        bool wrote = !inputSource.empty() && !gameKeySource.empty();
        if (!wrote)
            Log(L"[BZ2CTRL] reset: stock input.map/gamekey.map not found\n");
        wrote = wrote && WriteDerivedMapFile(inputSource, Bz2ActiveInputMapPath(), &Policy::BuildBz2InputMapText, true);
        wrote = wrote && WriteDerivedMapFile(gameKeySource, g_ActiveGameKeyMapPath, &Policy::BuildBz2GameKeyMapText, true);
        const bool reloaded = ReloadKeyMapsLive();
        return wrote && reloaded;
    }
}
