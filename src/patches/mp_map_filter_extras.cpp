// mp_map_filter_extras.cpp
// BZR Open Shim - extra filters and a search box on the multiplayer Create
// Game map list.
//
// Stock offers All Maps, Strategy, Death Match, King of the Hill, 2/3/4
// Players and (when any exist) Workshop. This adds "5+ Players", "Stock
// Maps" and a free-text search without re-implementing the list: every
// container operation is the engine's own, so nothing the MSVC120 game
// allocates is ever freed by the v143 shim, or the other way round.
//
//   1. Filter list. The map component's constructor (0x007A3160) fills a
//      keys vector (+0x00) and a labels vector (+0x0C) with push_back
//      (0x006CF320). A detour at 0x007A35C0, the first instruction after the
//      last label, appends our key/label pairs the same way. Like stock's
//      Workshop entry, an extra filter is offered only when at least one map
//      matches it.
//   2. Predicate. cMapManager::BuildFilteredMapList (0x00752A50, thiscall on
//      the filtered deque, key std::string by value, ret 0x18) clears the
//      deque and appends nothing for a key it does not know. For one of our
//      keys the entry detour runs it as "All Maps" instead and remembers
//      which extra filter is active.
//   3. Append. The predicate's only push_back call (0x00752CD0 ->
//      0x00752DD0, the deque<MapEntry> copy-append) is redirected here, so a
//      map is appended only when it matches the active extra filter and the
//      search text.
//   4. Screen. The only call to the cUI_Multiplayer_Create constructor
//      (0x007C8591 -> 0x00796880) is redirected so that, once every stock
//      child exists, the filter dropdown gets back any label its fixed row
//      count dropped (it keeps as many rows as fit its height and silently
//      ignores the rest), and the search box is built.
//   5. Search. A cUI_TextEntry with a transparent button over it, the same
//      construction as the lobby nickname field. The screen's OnChar sends
//      every character to its chat entry through cUI_TextEntry::AppendChar
//      (0x007CFA70), which lobby_screen_hooks.cpp already detours; while the
//      search box is being edited that detour hands each character here.
//      Each edit re-runs the current filter through the screen's own
//      re-filter (0x007A4460) and keeps the selected map when it survives.
//
// An empty filtered list must never be reachable: when hosting, the list's
// reselect path selects row 0 and dereferences it without a bounds check.
// Extra filters are offered only when non-empty, and a search that matches
// nothing is dropped for that pass, so the list shows everything instead.
//
// Off by default: [General] MapFilterExtras = 1, or
// OPENSHIM_MAP_FILTER_EXTRAS=1. Every address comes from engine_addresses
// with its guard bytes; a mismatch leaves the stock list untouched.
//
//   6. Dropdown scroll. Stock gives the filter selectlist NULL page-arrow
//      callbacks (the Create caller pushes 0,0), and the screen's wheel
//      override (0x00799770) never forwards to children, so topped-up rows
//      were unreachable. The buttons at list+0x178/+0x17C get void(void)
//      callbacks into button+0x154 at top-up time, and the wheel override
//      is detoured to scroll the open, hovered dropdown (else trampoline).
//      ScrollDown's clamp reads the live item/row vectors, so no count
//      needs refreshing after the top-up appends. The same toggle's setter
//      (0x007A3C30) also moves the map description by -/+1000 (off the left
//      edge while open); it is detoured to restore the description x.
//   7. Letter jump. Ctrl+A..Ctrl+Z select the next map in the displayed list
//      whose title starts with that letter. It needs only the screen capture
//      (4) and the re-filter (5), not the filters or the search box, so it
//      installs on its own: on by default, [General] MapListLetterJump = 0 or
//      OPENSHIM_DISABLE_MAP_LIST_LETTER_JUMP=1 turns it off. A jump re-runs
//      the current filter unchanged with the target as the reselect name, so
//      the list never becomes empty and the preview follows the selection.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "bzr_string.h"
#include "hook_engine.h"
#include "map_filter_extras.h"
#include "map_letter_jump_policy.h"
#include "openshim_l10n_text.h"
#include "shell_screens.h"
#include "shim_log.h"

#include <Windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>

using BZROpenShim::L10n::ShimText;

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            using MapFilterExtras::Extra;
            using MapFilterExtras::ExtraFilterInfo;
            using MapFilterExtras::kExtraFilters;
            namespace Shell = ShellScreens;

            // __thiscall with the key by value; declared __fastcall so the
            // dummy edx lines the key up on the stack. Callee pops 0x18.
            using FnMapFilterPredicate = void(__fastcall*)(void* filteredDeque, void* edx, BzrString key);
            using FnMapDequePushBack = void(__thiscall*)(void* deque, const void* entry);
            using FnVectorStringPushBack = void(__thiscall*)(void* vector, const BzrString* value);
            // cUI_Multiplayer_Create ctor: one stack argument, ret 4, returns this.
            using FnCreateScreenCtor = void*(__thiscall*)(void* self, void* arg);
            // Re-filter by dropdown label, then reselect by map file name
            // (not found selects row 0). ret 8.
            using FnMapFilterRefresh = void(__thiscall*)(void* component, const BzrString* label,
                                                         const BzrString* reselect);
            // cUI_Selectlist: the selected row's text, or null with no selection.
            using FnSelectlistSelectedText = const char*(__thiscall*)(void* list);
            // Map component: the selected MapEntry, or null (bounds-checked).
            using FnComponentSelectedEntry = const uint8_t*(__thiscall*)(void* component);
            // Engine std::string::append(const std::string&), returns `this`.
            using FnBzrStringAppendString = BzrString*(__thiscall*)(BzrString* self, const BzrString* other);
            // Map component void thiscall methods (populate list / refresh visible rows).
            using FnMapComponentVoid = void(__thiscall*)(void* component);
            // cUI_StaticText text-geometry rebuild after color update.
            using FnStaticTextRebuild = void(__thiscall*)(void* textWidget);
            // cUI_Selectlist scroll step (thiscall, no stack args).
            using FnSelectlistScroll = void(__thiscall*)(void* list);
            // cUI_Multiplayer_Create wheel override (0x00799770), vtable slot 3:
            // bool thiscall(int delta), ret 4; declared __fastcall with a dummy
            // edx so the detour lines up, as in selectlist_wheel.cpp.
            using FnCreateWheel = bool(__fastcall*)(void* screen, void* edx, int delta);
            // cUI_Multiplayer_Create mouse-up override (thiscall, 3 stack args,
            // returns al) and its filter-dropdown open/close toggle (thiscall).
            using FnCreateMouseUp = int(__fastcall*)(void* screen, void* edx, int a, int b, int c);
            using FnCreateFilterToggle = void(__fastcall*)(void* screen, void* edx);
            // Map component filter-open setter (0x007A3C30): void thiscall(char
            // open), ret 4; declared __fastcall with a dummy edx.
            using FnMapCompToggle = void(__fastcall*)(void* comp, void* edx, char open);

            // MapEntry (0xB4 bytes, confirmed from its copy constructor 0x00753550).
            constexpr uint32_t kMapEntryFileName = 0x00;
            constexpr uint32_t kMapEntryMinPlayers = 0x18;
            constexpr uint32_t kMapEntryMaxPlayers = 0x1C;
            constexpr uint32_t kMapEntryTitle = 0x20;
            constexpr uint32_t kMapEntryModeChar = 0x38;
            constexpr uint32_t kMapEntryWorkshopId = 0x3C;
            // Lobby record offsets (FUN_007A1720 / lobby_briefing.cpp).
            constexpr uint32_t kLobbyRecordMapFile = 0xDC;
            constexpr uint32_t kLobbyRecordWorkshopId = 0xFC;
            // cUI_Selectlist & cUI_StaticText offsets for row coloring.
            constexpr uint32_t kComponentSelectlist = 0x2C;
            constexpr uint32_t kSelectlistScrollOffset = 0x150;
            constexpr uint32_t kStaticTextColorRgb = 0x91C;
            // The map manager's full list is a deque<MapEntry> at +0x18 with
            // one element per block: +4 block map, +8 map size (a power of
            // two), +0xC first offset, +0x10 count. The filtered list is the
            // same deque type.
            constexpr uint32_t kMapManagerDeque = 0x18;
            constexpr uint32_t kDequeCount = 0x10;
            // Map component (constructed by 0x007A3160; `this` at [ebp-0x1C4]).
            constexpr uint32_t kComponentKeys = 0x00;
            constexpr uint32_t kComponentLabels = 0x0C;
            // The displayed (filtered) deque is reached through a pointer
            // here, and the selected row index sits at +0x38 (-1 for none);
            // both from 0x007A4220 (selected entry).
            constexpr uint32_t kComponentFilteredDeque = 0x18;
            constexpr uint32_t kComponentSelectedIndex = 0x38;
            constexpr uint32_t kEngineStringSize = 0x18;
            // cUI_Multiplayer_Create (0x1D8 bytes, rebuilt on every visit).
            constexpr uint32_t kScreenWidgetParent = 0x150; // Middle_Overlay
            constexpr uint32_t kScreenFilterList = 0x17C;
            constexpr uint32_t kScreenMapComponent = 0x1C8;
            // cUI_Selectlist: the row widgets the ctor pre-built (a pointer
            // vector) and the items vector of {std::string, int}.
            constexpr uint32_t kSelectlistRowsBegin = 0x15C;
            constexpr uint32_t kSelectlistRowsEnd = 0x160;
            constexpr uint32_t kSelectlistItemsBegin = 0x168;
            constexpr uint32_t kSelectlistItemsEnd = 0x16C;
            constexpr uint32_t kSelectlistItemSize = 0x1C;
            // Filter dropdown page-arrow buttons and their click callback
            // (cUI_Selectlist ctor 0x007C9DE0 stores the buttons at +0x178/
            // +0x17C and installs the caller's callbacks into button +0x154;
            // the Create Game caller passes NULL, so stock arrows do nothing).
            constexpr uint32_t kSelectlistPageUpButton = 0x178;
            constexpr uint32_t kSelectlistPageDownButton = 0x17C;
            constexpr uint32_t kButtonCallbackOffset = 0x154; // void(void)
            // cUI_View visibility byte and screen-space rect (floats).
            constexpr uint32_t kViewVisibleOffset = 0xE9;
            constexpr uint32_t kViewRectX = 0x04;
            constexpr uint32_t kViewRectY = 0x08;
            constexpr uint32_t kViewRectW = 0x0C;
            constexpr uint32_t kViewRectH = 0x10;
            // UI root stored cursor ints (the stock hit test's values).
            constexpr uint32_t kRootMouseX = 0x1C;
            constexpr uint32_t kRootMouseY = 0x20;
            constexpr int kWheelNotch = 120;
            constexpr int kMaxWheelSteps = 10;
            constexpr uint8_t kCreateWheelPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC };
            constexpr uint8_t kCreateMouseUpPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };
            // The dropdown panel the mouse-up override tests for visibility,
            // and the selectlist's first visible item (ScrollUp/Down's index).
            constexpr uint32_t kScreenFilterButton = 0x164;
            constexpr uint32_t kScreenFilterPanel = 0x168;
            constexpr uint32_t kSelectlistTopIndex = 0x150;
            // Map component's description widget (ctor "chatText" at x 90)
            // and the filter-toggle setter's prologue (push ebp; mov ebp,esp;
            // sub esp,0xC). The setter moves the description by -/+1000.
            constexpr uint32_t kComponentChatText = 0x44;
            constexpr uint8_t kMapCompTogglePrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C };

            // Search box, in the 1440x1080 design space: right of the Back
            // corner (x <= 342), under the error line (y <= 63) and above the
            // column headers (y >= 96).
            constexpr float kSearchX = 350.0f;
            constexpr float kSearchY = 66.0f;
            constexpr float kSearchWidth = 280.0f;
            constexpr float kSearchHeight = 28.0f;
            // The display length is a width budget (~14.4 design units per
            // glyph, see the nickname field in lobby_ui.cpp), not an input limit.
            constexpr int kSearchVisibleCharacters = 19;
            constexpr int kSearchInputLimit = 31;

            constexpr uint8_t kPredicatePrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
            constexpr uint8_t kKeysBuiltBytes[] = { 0x8B, 0x85, 0x3C, 0xFE, 0xFF, 0xFF };
            constexpr uint8_t kPopulateListPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };
            constexpr uint8_t kRefreshVisiblePrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };

            InlineDetour32 g_PredicateDetour = {};
            InlineDetour32 g_KeysBuiltDetour = {};
            InlineDetour32 g_CreateWheelDetour = {};
            FnCreateWheel g_CreateWheelTrampoline = nullptr;
            InlineDetour32 g_MapCompToggleDetour = {};
            FnMapCompToggle g_MapCompToggleTrampoline = nullptr;
            bool g_MapCompToggleInstalled = false;
            bool g_MapCompRestoreNoteLogged = false;
            uint32_t g_FilterScrollUpAddr = 0;
            uint32_t g_FilterScrollDownAddr = 0;
            uint32_t g_FilterSelectlistVtable = 0;
            uint32_t g_FilterRootGlobal = 0;
            // Screen whose filter dropdown the page-arrow callbacks drive.
            // Set by every top-up (the screen is rebuilt per visit); clicks
            // re-check it against the screen global and the list vtable.
            uint8_t* g_FilterScreen = nullptr;
            bool g_FilterWheelInstalled = false;
            bool g_FilterScrollFaulted = false;
            bool g_FilterWheelNoteLogged = false;
            InlineDetour32 g_CreateMouseUpDetour = {};
            FnCreateMouseUp g_CreateMouseUpTrampoline = nullptr;
            FnCreateFilterToggle g_CreateFilterToggle = nullptr;
            // Set by a page-arrow callback; the mouse-up hook reopens the
            // dropdown the stock override then closes (game thread only).
            bool g_FilterArrowClicked = false;
            int g_FilterScrollDiagBudget = 8;
            InlineDetour32 g_PopulateListDetour = {};
            InlineDetour32 g_RefreshVisibleDetour = {};
            void* g_KeysBuiltTrampoline = nullptr;
            FnMapDequePushBack g_MapDequePushBack = nullptr;
            FnVectorStringPushBack g_VectorStringPushBack = nullptr;
            FnCreateScreenCtor g_CreateScreenCtor = nullptr;
            FnMapFilterRefresh g_MapFilterRefresh = nullptr;
            FnSelectlistSelectedText g_SelectlistSelectedText = nullptr;
            FnComponentSelectedEntry g_ComponentSelectedEntry = nullptr;
            FnBzrStringAppendString g_BzrStringAppendString = nullptr;
            FnStaticTextRebuild g_StaticTextRebuild = nullptr;
            uint32_t g_MapManagerSlot = 0;
            uint32_t g_CreateScreenSlot = 0;
            bool g_MapFilterExtrasInstalled = false;
            bool g_AppendHookInstalled = false;
            bool g_LongMapFallbackLogged = false;
            bool g_LongMapHiddenLogged = false;
            bool g_LobbyUnknownMapInstalled = false;
            bool g_MapListModeColorsInstalled = false;
            MapFilterExtras::FavoritesList g_Favorites;
            // The screen ctor redirect is installed, and what it should do:
            // build the search box and top up the dropdown (MapFilterExtras)
            // and/or capture the screen for letter jump.
            bool g_ExtrasScreenActive = false;
            bool g_LetterJumpActive = false;
            uint8_t* g_JumpScreen = nullptr;
            bool g_MapFilterExtrasInstallLogged = false;

            // Set only while the predicate runs. Everything here lives on the
            // game's UI thread.
            Extra g_ActiveExtra = Extra::None;
            bool g_ApplySearch = false;

            // The search box of the Create Game screen currently open. The
            // screen frees its children when it closes, so every use is gated
            // on the screen global still naming this screen.
            uint8_t* g_SearchScreen = nullptr;
            void* g_SearchParent = nullptr;
            void* g_SearchEntry = nullptr;
            bool g_SearchEditing = false;
            char g_SearchText[kSearchInputLimit + 1] = {};
            // Field chrome: a plate under the entry and four border strips
            // (top, bottom, left, right). Children of the screen, so they are
            // forgotten with it. The strips change texture with focus.
            void* g_SearchFrame[4] = {};
            // While editing, a UI-thread timer blinks the caret and watches for
            // a click outside the box (the entry has no focus-loss callback).
            UINT_PTR g_SearchTimer = 0;
            bool g_SearchCaretOn = true;
            bool g_SearchMouseWasDown = false;
            unsigned g_SearchTimerTicks = 0;
            constexpr UINT kSearchTimerMs = 50;
            constexpr unsigned kSearchCaretTicks = 10; // 500 ms per caret phase
            constexpr float kSearchBorder = 2.0f;
            constexpr char kSearchPlateTexture[] = "uiplate.png";
            constexpr char kSearchBorderTexture[] = "uiline.png";
            constexpr char kSearchFocusTexture[] = "osh_preview_white.png";

            constexpr const char* kComponent = "mapfilter";

            // Default ON: only an explicit off (env or ini) disables it.
            bool ShouldEnableLetterJump()
            {
                if (EnvFlagEnabled("OPENSHIM_DISABLE_MAP_LIST_LETTER_JUMP"))
                    return false;
                bool enabled = true;
                return !TryGetUserConfigBool("General", "MapListLetterJump", enabled) || enabled;
            }

            bool ShouldEnableMapFilterExtras()
            {
                if (EnvFlagEnabled("OPENSHIM_MAP_FILTER_EXTRAS"))
                    return true;
                bool enabled = false;
                return TryGetUserConfigBool("General", "MapFilterExtras", enabled) && enabled;
            }

            bool ShouldEnableMapListModeColors()
            {
                if (EnvFlagEnabled("OPENSHIM_MAP_LIST_MODE_COLORS"))
                    return true;
                bool enabled = false;
                return TryGetUserConfigBool("General", "MapListModeColors", enabled) && enabled;
            }

            bool ReadTextFileWide(const std::filesystem::path& path, std::string& out)
            {
                out.clear();
                FILE* file = nullptr;
                if (_wfopen_s(&file, path.c_str(), L"rb") != 0 || !file)
                    return false;
                char buf[4096];
                size_t n = 0;
                while ((n = std::fread(buf, 1, sizeof(buf), file)) > 0)
                {
                    out.append(buf, n);
                    if (out.size() > 1024 * 1024)
                        break;
                }
                std::fclose(file);
                return true;
            }

            void ReloadFavoritesList()
            {
                g_Favorites.Clear();
                const std::filesystem::path baseDir = GetConfigModuleDirectory();
                std::string text;
                std::filesystem::path loadedPath;
                const std::filesystem::path primary = baseDir / L"openshim" / L"map_favorites.txt";
                const std::filesystem::path fallback = baseDir / L"map_favorites.txt";
                if (ReadTextFileWide(primary, text))
                {
                    loadedPath = primary;
                }
                else if (ReadTextFileWide(fallback, text))
                {
                    loadedPath = fallback;
                }
                else
                {
                    return;
                }
                g_Favorites.ParseText(text.c_str());
                LogShimA(LogLevel::Info, kComponent, "[MAPFILTER] loaded %u favorite rule(s) from %ls",
                         static_cast<unsigned>(g_Favorites.Size()), loadedPath.c_str());
            }

            // Truncating copy. POD-only: called from inside __try.
            void CopyText(char* out, size_t outSize, const char* text)
            {
                size_t i = 0;
                for (; text && text[i] && i + 1 < outSize; ++i)
                    out[i] = text[i];
                out[i] = '\0';
            }

            void CopyEngineString(const void* engineString, char* out, size_t outSize)
            {
                CopyText(out, outSize, BzrStringData(static_cast<const BzrString*>(engineString)));
            }

            // Reads the fields the extra filters use. POD-only: called from
            // inside __try.
            bool TryReadEntry(const uint8_t* entry, int& minPlayers, int& maxPlayers,
                              char* workshopId, size_t workshopIdSize,
                              char* fileName, size_t fileNameSize, char& modeChar)
            {
                __try
                {
                    minPlayers = *reinterpret_cast<const int*>(entry + kMapEntryMinPlayers);
                    maxPlayers = *reinterpret_cast<const int*>(entry + kMapEntryMaxPlayers);
                    modeChar = *reinterpret_cast<const char*>(entry + kMapEntryModeChar);
                    CopyEngineString(entry + kMapEntryWorkshopId, workshopId, workshopIdSize);
                    CopyEngineString(entry + kMapEntryFileName, fileName, fileNameSize);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool TryReadEntryNames(const uint8_t* entry, char* title, size_t titleSize,
                                   char* fileName, size_t fileNameSize)
            {
                __try
                {
                    CopyEngineString(entry + kMapEntryTitle, title, titleSize);
                    CopyEngineString(entry + kMapEntryFileName, fileName, fileNameSize);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool EntryMatches(const void* entry, Extra extra)
            {
                if (extra == Extra::None)
                    return true;
                int minPlayers = 0;
                int maxPlayers = 0;
                char workshopId[64] = {};
                char fileName[128] = {};
                char modeChar = '\0';
                // An unreadable entry is shown rather than hidden: the extra
                // filter narrows "All Maps", so failing open is what stock does.
                if (!entry || !TryReadEntry(static_cast<const uint8_t*>(entry), minPlayers,
                                            maxPlayers, workshopId, sizeof(workshopId),
                                            fileName, sizeof(fileName), modeChar))
                {
                    return true;
                }
                return MapFilterExtras::MatchesExtra(extra, minPlayers, maxPlayers,
                                                     workshopId, fileName, modeChar, &g_Favorites);
            }

            bool EntryMatchesSearch(const void* entry)
            {
                char title[128] = {};
                char fileName[128] = {};
                if (!entry || !TryReadEntryNames(static_cast<const uint8_t*>(entry), title,
                                                 sizeof(title), fileName, sizeof(fileName)))
                {
                    return true;
                }
                return MapFilterExtras::MatchesSearch(title, fileName, g_SearchText);
            }

            // Collects up to `capacity` entry pointers from a deque<MapEntry>.
            // POD-only: called from inside __try.
            bool CollectDequeEntries(const uint8_t* deque, const void** out, unsigned capacity,
                                     unsigned& outCount)
            {
                outCount = 0;
                __try
                {
                    if (!deque)
                        return false;
                    const void* const* blocks = *reinterpret_cast<const void* const* const*>(deque + 0x4);
                    const uint32_t mapSize = *reinterpret_cast<const uint32_t*>(deque + 0x8);
                    const uint32_t first = *reinterpret_cast<const uint32_t*>(deque + 0xC);
                    const uint32_t count = *reinterpret_cast<const uint32_t*>(deque + kDequeCount);
                    if (!blocks || mapSize == 0 || (mapSize & (mapSize - 1)) != 0)
                        return false;
                    for (uint32_t i = 0; i < count && outCount < capacity; ++i)
                    {
                        const void* entry = blocks[(first + i) & (mapSize - 1)];
                        if (entry)
                            out[outCount++] = entry;
                    }
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    outCount = 0;
                    return false;
                }
            }

            // The full map list.
            bool TryCollectMapEntries(const void** out, unsigned capacity, unsigned& outCount)
            {
                outCount = 0;
                __try
                {
                    const uint8_t* manager = *reinterpret_cast<const uint8_t* const*>(g_MapManagerSlot);
                    if (!manager)
                        return false;
                    return CollectDequeEntries(manager + kMapManagerDeque, out, capacity, outCount);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    outCount = 0;
                    return false;
                }
            }

            unsigned CountMatchingMaps(Extra extra)
            {
                static const void* entries[4096];
                unsigned count = 0;
                if (!TryCollectMapEntries(entries, 4096, count))
                    return 0;
                unsigned matches = 0;
                for (unsigned i = 0; i < count; ++i)
                {
                    if (EntryMatches(entries[i], extra))
                        ++matches;
                }
                return matches;
            }

            // A fault reads as non-empty, which skips the no-match retry and
            // leaves whatever the predicate built.
            uint32_t FilteredCount(const void* filteredDeque)
            {
                __try
                {
                    return *reinterpret_cast<const uint32_t*>(
                        static_cast<const uint8_t*>(filteredDeque) + kDequeCount);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 1;
                }
            }

            // Appends one key/label pair through the engine's own string and
            // vector code. POD-only: called from inside __try.
            bool TryPushKeyAndLabel(uint8_t* component, const char* key, const char* label)
            {
                __try
                {
                    BzrString text;
                    g_BzrFn_BzrStringCtorFromCStr(&text, key);
                    g_VectorStringPushBack(component + kComponentKeys, &text);
                    g_BzrFn_BzrStringDtor(&text);

                    g_BzrFn_BzrStringCtorFromCStr(&text, label);
                    g_VectorStringPushBack(component + kComponentLabels, &text);
                    g_BzrFn_BzrStringDtor(&text);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // info.label is the English identity (logs); the list shows this.
            const char* ExtraFilterLabel(const ExtraFilterInfo& info)
            {
                switch (info.extra)
                {
                case Extra::Favorites:
                    return ShimText("openshim_ui:mapfilter_favorites", "Favorites");
                case Extra::FivePlusPlayers:
                    return ShimText("openshim_ui:mapfilter_5plus_players", "5+ Players");
                case Extra::StockOnly:
                    return ShimText("openshim_ui:mapfilter_stock_maps", "Stock Maps");
                case Extra::StockBz98:
                    return ShimText("openshim_ui:mapfilter_stock_bz98", "Stock (BZ98)");
                case Extra::StockTro:
                    return ShimText("openshim_ui:mapfilter_stock_tro", "Stock (TRO)");
                case Extra::MissionMpi:
                    return ShimText("openshim_ui:mapfilter_mission_mpi", "Mission MPI");
                case Extra::ActionMpi:
                    return ShimText("openshim_ui:mapfilter_action_mpi", "Action MPI");
                case Extra::CrCoop:
                    return ShimText("openshim_ui:mapfilter_cr_coop", "CR Co-op");
                default:
                    return info.label;
                }
            }

            void __cdecl AppendExtraFilterKeys(uint8_t* component)
            {
                if (!component || !g_VectorStringPushBack ||
                    !g_BzrFn_BzrStringCtorFromCStr || !g_BzrFn_BzrStringDtor)
                {
                    return;
                }
                ReloadFavoritesList();
                for (const ExtraFilterInfo& info : kExtraFilters)
                {
                    const unsigned matches = CountMatchingMaps(info.extra);
                    if (matches == 0)
                    {
                        LogShimA(LogLevel::Info, kComponent, "[MAPFILTER] '%s' not offered: no map matches", info.label);
                        continue;
                    }
                    const bool pushed = TryPushKeyAndLabel(component, info.key, ExtraFilterLabel(info));
                    LogShimA(LogLevel::Info, kComponent, "[MAPFILTER] '%s' %s (%u maps)",
                        info.label, pushed ? "offered" : "push failed", matches);
                }
            }

            __declspec(naked) void MapFilterKeysBuiltStub()
            {
                __asm
                {
                    pushad
                    pushfd
                    mov  eax, dword ptr [ebp - 0x1C4]
                    push eax
                    call AppendExtraFilterKeys
                    add  esp, 4
                    popfd
                    popad
                    jmp  dword ptr [g_KeysBuiltTrampoline]
                }
            }

            uint8_t* CurrentCreateScreen()
            {
                __try
                {
                    return *reinterpret_cast<uint8_t**>(g_CreateScreenSlot);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return nullptr;
                }
            }

            bool SearchScreenLive()
            {
                return g_SearchScreen && g_CreateScreenSlot && CurrentCreateScreen() == g_SearchScreen;
            }

            bool SearchEntryLive()
            {
                return SearchScreenLive() && g_SearchParent && g_SearchEntry &&
                       IsWidgetLiveChildOfParent(g_SearchParent, g_SearchEntry);
            }

            void StopSearchTimer()
            {
                if (g_SearchTimer != 0)
                    KillTimer(nullptr, g_SearchTimer);
                g_SearchTimer = 0;
            }

            void ForgetSearchBox()
            {
                StopSearchTimer();
                for (void*& piece : g_SearchFrame)
                    piece = nullptr;
                g_SearchScreen = nullptr;
                g_SearchParent = nullptr;
                g_SearchEntry = nullptr;
                g_SearchEditing = false;
                g_SearchText[0] = '\0';
            }

            void __fastcall MapFilterPredicateHook(void* filteredDeque, void* edx, BzrString key)
            {
                const auto original = reinterpret_cast<FnMapFilterPredicate>(g_PredicateDetour.trampoline);
                const Extra extra = MapFilterExtras::ExtraFromKey(BzrStringData(&key));
                const bool search = g_SearchText[0] != '\0' && SearchScreenLive();
                if (extra == Extra::None && !search)
                {
                    g_ActiveExtra = Extra::None;
                    g_ApplySearch = false;
                    original(filteredDeque, edx, key); // takes ownership of the key
                    return;
                }

                // The stock predicate destroys the key it is given, and a
                // search that matches nothing needs a second run, so it gets
                // engine-built copies and this frame destroys the original.
                // An extra filter runs as "All Maps" and is narrowed in the
                // append hook.
                char runKey[256] = {};
                CopyText(runKey, sizeof(runKey), extra == Extra::None ? BzrStringData(&key) : "All Maps");

                BzrString first = {};
                BzrString retry = {};
                g_BzrFn_BzrStringCtorFromCStr(&first, runKey);
                if (search)
                    g_BzrFn_BzrStringCtorFromCStr(&retry, runKey);
                g_BzrFn_BzrStringDtor(&key);

                g_ActiveExtra = extra;
                g_ApplySearch = search;
                original(filteredDeque, edx, first);
                if (search)
                {
                    if (FilteredCount(filteredDeque) == 0)
                    {
                        // The predicate clears the deque first, so this simply
                        // rebuilds the list without the search.
                        g_ApplySearch = false;
                        original(filteredDeque, edx, retry);
                        LogShimA(LogLevel::Info, kComponent,
                                 "[MAPFILTER] search '%s' matches nothing here; showing the unsearched list",
                                 g_SearchText);
                    }
                    else
                    {
                        g_BzrFn_BzrStringDtor(&retry);
                    }
                }
                g_ActiveExtra = Extra::None;
                g_ApplySearch = false;
            }

            bool EntryFileNameWithinLimit(const void* entry)
            {
                if (!entry)
                    return true;
                char fileName[128] = {};
                __try
                {
                    CopyEngineString(static_cast<const uint8_t*>(entry) + kMapEntryFileName,
                                     fileName, sizeof(fileName));
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return true;
                }
                if (fileName[0] == '\0')
                    return true;
                // The engine queues the map to load in a 16-byte buffer, so
                // a 16+ char file name is cut to 15 at launch and fails (#1671).
                if (std::strlen(fileName) <= 15)
                    return true;
                if (!g_LongMapHiddenLogged)
                {
                    g_LongMapHiddenLogged = true;
                    LogShimA(LogLevel::Info, kComponent,
                             "[MAPFILTER] hiding '%s' from the map list: file name over 15 chars cannot load", fileName);
                }
                return false;
            }

            void __fastcall MapFilterAppendHook(void* filteredDeque, void* /*edx*/, const void* entry)
            {
                if (!EntryFileNameWithinLimit(entry))
                    return;
                if (g_ActiveExtra != Extra::None && !EntryMatches(entry, g_ActiveExtra))
                    return;
                if (g_ApplySearch && !EntryMatchesSearch(entry))
                    return;
                g_MapDequePushBack(filteredDeque, entry);
            }

            // ---- Filter dropdown scroll (page arrows + wheel) ----
            //
            // Stock Create Game gives the filter selectlist NULL page-arrow
            // callbacks: its ctor call site pushes 0,0 for cbUp/cbDn, so the
            // arrows draw (SetActive shows them while items > rows) but a
            // click runs no handler. And the screen's wheel override
            // (0x00799770) scrolls only the map list and never forwards to
            // children, so the dropdown cannot be wheeled either. The scroll
            // clamp itself is live (ScrollDown recomputes items-rows from the
            // vectors every call), so once anything calls ScrollUp/Down the
            // topped-up rows are reachable. Wire the buttons to void(void)
            // callbacks here (the resolution dropdown's pattern), and detour
            // the wheel override to route to the open, hovered dropdown.

            bool TryScrollFilterList(bool down)
            {
                if (g_FilterScrollFaulted || !g_FilterScreen)
                    return false;
                const uint32_t fn = down ? g_FilterScrollDownAddr : g_FilterScrollUpAddr;
                if (!fn)
                    return false;
                __try
                {
                    // The screen is freed on close; the global naming the
                    // live Create screen must still be ours.
                    if (!g_CreateScreenSlot ||
                        *reinterpret_cast<uint8_t**>(g_CreateScreenSlot) != g_FilterScreen)
                        return false;
                    uint8_t* list = *reinterpret_cast<uint8_t**>(g_FilterScreen + kScreenFilterList);
                    if (!list)
                        return false;
                    if (g_FilterSelectlistVtable &&
                        *reinterpret_cast<uint32_t*>(list) != g_FilterSelectlistVtable)
                        return false;
                    reinterpret_cast<FnSelectlistScroll>(fn)(list);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    g_FilterScrollFaulted = true;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[MAPFILTER] filter dropdown scroll faulted code=0x%08X; arrows/wheel stand down",
                             static_cast<uint32_t>(GetExceptionCode()));
                    return false;
                }
            }

            // Any arrow press keeps the dropdown open, even one that cannot
            // scroll further (at the top or bottom).
            void __cdecl OnFilterPageUp()
            {
                g_FilterArrowClicked = true;
                const bool moved = TryScrollFilterList(false);
                if (g_FilterScrollDiagBudget > 0)
                {
                    --g_FilterScrollDiagBudget;
                    LogShimA(LogLevel::Info, kComponent, "[MAPFILTER] page up moved=%d", moved ? 1 : 0);
                }
            }
            void __cdecl OnFilterPageDown()
            {
                g_FilterArrowClicked = true;
                const bool moved = TryScrollFilterList(true);
                if (g_FilterScrollDiagBudget > 0)
                {
                    --g_FilterScrollDiagBudget;
                    LogShimA(LogLevel::Info, kComponent, "[MAPFILTER] page down moved=%d", moved ? 1 : 0);
                }
            }

            // The arrows are children of the open dropdown, so their click is
            // "handled" and the stock override (0x00799700) then toggles the
            // dropdown shut. After stock, reopen it once when an arrow made
            // that click.
            int __fastcall CreateMouseUpHook(void* screen, void* edx, int a, int b, int c)
            {
                g_FilterArrowClicked = false;
                auto vis = [](void* s, uint32_t off) -> int {
                    const uint8_t* w = *reinterpret_cast<uint8_t* const*>(static_cast<uint8_t*>(s) + off);
                    return w ? *(w + kViewVisibleOffset) : -1;
                };
                int pre[3] = { -1, -1, -1 };
                __try
                {
                    if (screen)
                    {
                        pre[0] = vis(screen, kScreenFilterPanel);
                        pre[1] = vis(screen, kScreenFilterList);
                        pre[2] = vis(screen, kScreenFilterButton);
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER) {}
                const int result = g_CreateMouseUpTrampoline ? g_CreateMouseUpTrampoline(screen, edx, a, b, c) : 0;
                if (!g_FilterArrowClicked || !screen || !g_CreateFilterToggle)
                    return result;
                g_FilterArrowClicked = false;
                __try
                {
                    const int post[3] = { vis(screen, kScreenFilterPanel), vis(screen, kScreenFilterList),
                                          vis(screen, kScreenFilterButton) };
                    bool toggled = false;
                    if (post[0] == 0)
                    {
                        g_CreateFilterToggle(screen, nullptr);
                        toggled = true;
                    }
                    if (g_FilterScrollDiagBudget > 0)
                    {
                        --g_FilterScrollDiagBudget;
                        LogShimA(LogLevel::Info, kComponent,
                             "[MAPFILTER] arrow click: panel/list/button pre=%d/%d/%d post=%d/%d/%d result=%d "
                             "reopen=%d after=%d/%d/%d",
                             pre[0], pre[1], pre[2], post[0], post[1], post[2], static_cast<int>(static_cast<uint8_t>(result)), toggled ? 1 : 0,
                             vis(screen, kScreenFilterPanel), vis(screen, kScreenFilterList), vis(screen, kScreenFilterButton));
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    g_CreateFilterToggle = nullptr;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[MAPFILTER] filter dropdown reopen faulted code=0x%08X; arrows close it again",
                             static_cast<uint32_t>(GetExceptionCode()));
                }
                return result;
            }

            unsigned InstallFilterArrows(uint8_t* list)
            {
                unsigned wired = 0;
                __try
                {
                    uint8_t* up = *reinterpret_cast<uint8_t**>(list + kSelectlistPageUpButton);
                    uint8_t* dn = *reinterpret_cast<uint8_t**>(list + kSelectlistPageDownButton);
                    if (up)
                    {
                        *reinterpret_cast<uint32_t*>(up + kButtonCallbackOffset) =
                            reinterpret_cast<uint32_t>(&OnFilterPageUp);
                        ++wired;
                    }
                    if (dn)
                    {
                        *reinterpret_cast<uint32_t*>(dn + kButtonCallbackOffset) =
                            reinterpret_cast<uint32_t>(&OnFilterPageDown);
                        ++wired;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[MAPFILTER] filter arrow wiring faulted code=0x%08X",
                             static_cast<uint32_t>(GetExceptionCode()));
                }
                return wired;
            }

            // True when the wheel went to the filter dropdown: it is the
            // visible list and the stored cursor is inside its rect (the
            // stock hit-test inclusivity, as in selectlist_wheel.cpp).
            bool TryRouteFilterWheel(void* screenPtr, int delta)
            {
                if (!screenPtr || delta == 0 || g_FilterScrollFaulted)
                    return false;
                __try
                {
                    uint8_t* screen = static_cast<uint8_t*>(screenPtr);
                    uint8_t* list = *reinterpret_cast<uint8_t**>(screen + kScreenFilterList);
                    if (!list || !g_FilterRootGlobal)
                        return false;
                    if (g_FilterSelectlistVtable &&
                        *reinterpret_cast<uint32_t*>(list) != g_FilterSelectlistVtable)
                        return false;
                    if (*reinterpret_cast<uint8_t*>(list + kViewVisibleOffset) == 0)
                        return false;
                    const uint8_t* root = *reinterpret_cast<uint8_t* const*>(
                        static_cast<uintptr_t>(g_FilterRootGlobal));
                    if (!root)
                        return false;
                    const float x = static_cast<float>(
                        *reinterpret_cast<const int*>(root + kRootMouseX));
                    const float y = static_cast<float>(
                        *reinterpret_cast<const int*>(root + kRootMouseY));
                    const float left = *reinterpret_cast<const float*>(list + kViewRectX);
                    const float top = *reinterpret_cast<const float*>(list + kViewRectY);
                    if (x < left || x > left + *reinterpret_cast<const float*>(list + kViewRectW) ||
                        y < top || y > top + *reinterpret_cast<const float*>(list + kViewRectH))
                        return false;
                    g_FilterScreen = screen;
                    const uint32_t fn = delta > 0 ? g_FilterScrollUpAddr : g_FilterScrollDownAddr;
                    if (!fn)
                        return false;
                    int steps = (delta < 0 ? -delta : delta) / kWheelNotch;
                    if (steps < 1)
                        steps = 1;
                    if (steps > kMaxWheelSteps)
                        steps = kMaxWheelSteps;
                    const int topBefore = *reinterpret_cast<const int*>(list + kSelectlistTopIndex);
                    for (int i = 0; i < steps; ++i)
                        reinterpret_cast<FnSelectlistScroll>(fn)(list);
                    if (g_FilterScrollDiagBudget > 0)
                    {
                        --g_FilterScrollDiagBudget;
                        const uint32_t rows = (*reinterpret_cast<const uint32_t*>(list + kSelectlistRowsEnd) -
                                               *reinterpret_cast<const uint32_t*>(list + kSelectlistRowsBegin)) / 4;
                        const uint32_t items = (*reinterpret_cast<const uint32_t*>(list + kSelectlistItemsEnd) -
                                                *reinterpret_cast<const uint32_t*>(list + kSelectlistItemsBegin)) /
                                               kSelectlistItemSize;
                        LogShimA(LogLevel::Info, kComponent,
                                 "[MAPFILTER] wheel delta=%d top %d->%d items=%u rows=%u cursor=(%.0f,%.0f) "
                                 "rect=(%.0f,%.0f %.0fx%.0f)",
                                 delta, topBefore, *reinterpret_cast<const int*>(list + kSelectlistTopIndex), items,
                                 rows, x, y, left, top, *reinterpret_cast<const float*>(list + kViewRectW),
                                 *reinterpret_cast<const float*>(list + kViewRectH));
                    }
                    if (!g_FilterWheelNoteLogged)
                    {
                        g_FilterWheelNoteLogged = true;
                        LogShimA(LogLevel::Info, kComponent,
                                 "[MAPFILTER] filter dropdown wheel routed to scroll");
                    }
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    g_FilterScrollFaulted = true;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[MAPFILTER] filter dropdown wheel faulted code=0x%08X; falling through to stock",
                             static_cast<uint32_t>(GetExceptionCode()));
                    return false;
                }
            }

            bool __fastcall CreateWheelHook(void* screen, void* edx, int delta)
            {
                if (TryRouteFilterWheel(screen, delta))
                    return true;
                // Stock returns 1 unconditionally; keep that if the
                // trampoline is somehow absent.
                return g_CreateWheelTrampoline ? g_CreateWheelTrampoline(screen, edx, delta) : true;
            }

            // Stock's filter-open setter (0x007A3C30), thiscall(comp, bool open),
            // does three things when open differs from the cached +0x48 byte:
            // sets the map selectlist (+0x2C) active via vtable +0x24, moves the
            // description (+0x44) by +/-1000 through its virtual SetPosition
            // (vtable +0x28, which also re-lays its text lines), and stores open
            // at +0x48. We keep the description where it is, so do the first and
            // last steps ourselves and skip the move. Writing only the rect x back
            // after stock ran left the text lines stranded 1000 px away.
            void __fastcall MapCompToggleHook(void* comp, void* edx, char open)
            {
                using FnSetActive = void(__fastcall*)(void* self, void* edx, int on);
                __try
                {
                    uint8_t* c = static_cast<uint8_t*>(comp);
                    if (!c || static_cast<uint8_t>(c[0x48]) == static_cast<uint8_t>(open))
                        return;
                    void* list = *reinterpret_cast<void**>(c + kComponentSelectlist);
                    if (list)
                    {
                        void** vtbl = *reinterpret_cast<void***>(list);
                        reinterpret_cast<FnSetActive>(vtbl[0x24 / 4])(list, nullptr, open ? 1 : 0);
                    }
                    c[0x48] = static_cast<uint8_t>(open);
                    if (!g_MapCompRestoreNoteLogged)
                    {
                        g_MapCompRestoreNoteLogged = true;
                        LogShimA(LogLevel::Info, kComponent,
                                 "[MAPFILTER] map description kept in panel on filter toggle (open=%d)",
                                 open ? 1 : 0);
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[MAPFILTER] map description toggle faulted code=0x%08X; using stock (including the move)",
                             static_cast<uint32_t>(GetExceptionCode()));
                    if (g_MapCompToggleTrampoline)
                        g_MapCompToggleTrampoline(comp, edx, open);
                }
            }

            // ---- Filter dropdown top-up ----

            // The dropdown's constructor pre-builds as many rows as fit its
            // height and stock fills only those, dropping any label past the
            // last row. Its item setter appends past the rows (and shows the
            // page arrows), so give back what was dropped.
            void TopUpFilterList(uint8_t* screen)
            {
                if (!g_BzrFn_SelectlistSetItem)
                    return;
                unsigned rows = 0;
                unsigned items = 0;
                unsigned labels = 0;
                unsigned added = 0;
                unsigned arrows = 0;
                __try
                {
                    uint8_t* list = *reinterpret_cast<uint8_t**>(screen + kScreenFilterList);
                    const uint8_t* component = *reinterpret_cast<uint8_t**>(screen + kScreenMapComponent);
                    if (!list || !component)
                        return;
                    g_FilterScreen = screen;
                    arrows = InstallFilterArrows(list);
                    rows = (*reinterpret_cast<uint32_t*>(list + kSelectlistRowsEnd) -
                            *reinterpret_cast<uint32_t*>(list + kSelectlistRowsBegin)) / 4;
                    const uint8_t* labelsBegin = *reinterpret_cast<const uint8_t* const*>(component + kComponentLabels);
                    const uint8_t* labelsEnd = *reinterpret_cast<const uint8_t* const*>(component + kComponentLabels + 4);
                    labels = static_cast<unsigned>(labelsEnd - labelsBegin) / kEngineStringSize;
                    for (;;)
                    {
                        items = (*reinterpret_cast<uint32_t*>(list + kSelectlistItemsEnd) -
                                 *reinterpret_cast<uint32_t*>(list + kSelectlistItemsBegin)) / kSelectlistItemSize;
                        if (items >= labels || added >= 16)
                            break;
                        const char* label = BzrStringData(
                            reinterpret_cast<const BzrString*>(labelsBegin + items * kEngineStringSize));
                        // Appends only when index == size(); stock passes 0 as the value.
                        g_BzrFn_SelectlistSetItem(list, label, static_cast<int>(items), 0);
                        ++added;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    LogShimA(LogLevel::Warn, kComponent, "[MAPFILTER] filter list top-up faulted code=0x%08X",
                             static_cast<uint32_t>(GetExceptionCode()));
                    return;
                }
                LogShimA(LogLevel::Info, kComponent,
                         "[MAPFILTER] filter list rows=%u labels=%u items=%u restored=%u arrows=%u",
                         rows, labels, items, added, arrows);
            }

            // ---- Search box ----

            bool TryReadSearchEntryText(char* out, size_t outSize)
            {
                __try
                {
                    CopyEngineString(static_cast<uint8_t*>(g_SearchEntry) + kUiTextEntryTextOffset, out, outSize);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    out[0] = '\0';
                    return false;
                }
            }

            // cUI_Text::SetText only changes what is drawn; the next
            // AppendChar redraws from the backing string. Only while focused
            // the text carries a blinking trailing caret; idle shows the text
            // or the placeholder, never a caret.
            const char* SearchPlaceholder()
            {
                return ShimText("openshim_ui:mapfilter_search_placeholder", "Search: click here");
            }

            void ShowSearchText()
            {
                if (!g_BzrFn_SetTooltip || !SearchEntryLive())
                    return;
                char shown[kSearchInputLimit + 8] = {};
                if (g_SearchEditing)
                    std::snprintf(shown, sizeof(shown), g_SearchCaretOn ? "%s_" : "%s ", g_SearchText);
                else
                    CopyText(shown, sizeof(shown), g_SearchText[0] ? g_SearchText : SearchPlaceholder());
                __try
                {
                    g_BzrFn_SetTooltip(g_SearchEntry, shown);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            // Gathers what the screen's re-filter needs: the selected
            // dropdown label (checked against the labels vector, since an
            // unknown label reads past the keys vector) and the selected
            // map's file name (copied now: the predicate frees every entry).
            bool TryPrepareRefresh(uint8_t* screen, uint8_t*& component, char* label, size_t labelSize,
                                   char* reselect, size_t reselectSize)
            {
                __try
                {
                    component = *reinterpret_cast<uint8_t**>(screen + kScreenMapComponent);
                    uint8_t* list = *reinterpret_cast<uint8_t**>(screen + kScreenFilterList);
                    if (!component || !list)
                        return false;
                    const char* selected = g_SelectlistSelectedText(list);
                    if (!selected || !*selected)
                        return false;
                    CopyText(label, labelSize, selected);

                    const uint8_t* begin = *reinterpret_cast<const uint8_t* const*>(component + kComponentLabels);
                    const uint8_t* end = *reinterpret_cast<const uint8_t* const*>(component + kComponentLabels + 4);
                    bool known = false;
                    for (const uint8_t* p = begin; p && p < end; p += kEngineStringSize)
                    {
                        if (std::strcmp(BzrStringData(reinterpret_cast<const BzrString*>(p)), label) == 0)
                        {
                            known = true;
                            break;
                        }
                    }
                    if (!known)
                        return false;

                    reselect[0] = '\0';
                    const uint8_t* entry = g_ComponentSelectedEntry(component);
                    if (entry)
                        CopyEngineString(entry + kMapEntryFileName, reselect, reselectSize);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool TryRunRefresh(uint8_t* component, const char* label, const char* reselect)
            {
                __try
                {
                    BzrString labelText;
                    BzrString reselectText;
                    g_BzrFn_BzrStringCtorFromCStr(&labelText, label);
                    g_BzrFn_BzrStringCtorFromCStr(&reselectText, reselect);
                    g_MapFilterRefresh(component, &labelText, &reselectText);
                    g_BzrFn_BzrStringDtor(&reselectText);
                    g_BzrFn_BzrStringDtor(&labelText);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void RefreshMapListForSearch()
            {
                if (!SearchScreenLive())
                    return;
                uint8_t* component = nullptr;
                char label[256] = {};
                char reselect[260] = {};
                if (!TryPrepareRefresh(g_SearchScreen, component, label, sizeof(label), reselect, sizeof(reselect)))
                {
                    LogShimA(LogLevel::Info, kComponent, "[MAPFILTER] search refresh skipped: no current filter");
                    return;
                }
                if (!TryRunRefresh(component, label, reselect))
                {
                    LogShimA(LogLevel::Warn, kComponent, "[MAPFILTER] search refresh faulted; search cleared");
                    g_SearchText[0] = '\0';
                }
            }

            // Focus highlight: the border strips turn white while editing.
            void ApplySearchFocusVisual()
            {
                const char* texture = g_SearchEditing && Shell::IsTextureDeployed(kSearchFocusTexture)
                                          ? kSearchFocusTexture
                                          : kSearchBorderTexture;
                __try
                {
                    for (void* piece : g_SearchFrame)
                    {
                        if (!piece)
                            continue;
                        g_BzrFn_SetTextureOff(piece, texture);
                        g_BzrFn_SetTextureOver(piece, texture);
                        g_BzrFn_SetTextureOn(piece, texture);
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            void EndSearchEdit()
            {
                g_SearchEditing = false;
                StopSearchTimer();
                ApplySearchFocusVisual();
                ShowSearchText();
            }

            // Empties the entry's backing string. POD-only: SEH inside.
            bool TryClearSearchEntry()
            {
                if (!g_BzrFn_TextEntryClear)
                    return false;
                __try
                {
                    g_BzrFn_TextEntryClear(g_SearchEntry);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void CALLBACK SearchTimerProc(HWND, UINT, UINT_PTR, DWORD)
            {
                if (!g_SearchEditing)
                {
                    StopSearchTimer();
                    return;
                }
                if (!SearchEntryLive())
                {
                    ForgetSearchBox(); // the screen closed while focused
                    return;
                }

                // A click anywhere outside the box ends the edit. A click on
                // the box reaches MapSearchOnClick instead.
                const SHORT button = GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON);
                const bool down = (button & 0x8000) != 0;
                const bool pressed = (down && !g_SearchMouseWasDown) || (button & 1) != 0;
                g_SearchMouseWasDown = down;
                if (pressed)
                {
                    float x = 0.0f;
                    float y = 0.0f;
                    const Shell::Rect box = { kSearchX, kSearchY, kSearchWidth, kSearchHeight };
                    if (Shell::CursorDesignPoint(x, y) && !Shell::Contains(box, x, y))
                    {
                        EndSearchEdit();
                        return;
                    }
                }

                if (++g_SearchTimerTicks >= kSearchCaretTicks)
                {
                    g_SearchTimerTicks = 0;
                    g_SearchCaretOn = !g_SearchCaretOn;
                    ShowSearchText();
                }
            }

            void __cdecl MapSearchOnClick()
            {
                if (!SearchEntryLive())
                    return;
                g_SearchEditing = true;
                g_SearchCaretOn = true;
                g_SearchTimerTicks = 0;
                g_SearchMouseWasDown = true; // the click that got us here
                if (g_SearchTimer == 0)
                    g_SearchTimer = SetTimer(nullptr, 0, kSearchTimerMs, SearchTimerProc);
                ApplySearchFocusVisual();
                ShowSearchText();
            }

            // ---- Letter jump ----

            constexpr unsigned kJumpMaxMaps = 4096;
            constexpr size_t kJumpTitleBytes = 16; // only the first letter is compared

            // Reads the displayed list's titles and its selected row.
            // POD-only: SEH inside.
            bool TryReadDisplayedTitles(const uint8_t* component, char (*titles)[kJumpTitleBytes],
                                        unsigned& count, int& selected)
            {
                static const void* entries[kJumpMaxMaps];
                count = 0;
                selected = -1;
                __try
                {
                    const uint8_t* deque = *reinterpret_cast<const uint8_t* const*>(component + kComponentFilteredDeque);
                    selected = *reinterpret_cast<const int*>(component + kComponentSelectedIndex);
                    unsigned found = 0;
                    if (!CollectDequeEntries(deque, entries, kJumpMaxMaps, found))
                        return false;
                    for (unsigned i = 0; i < found; ++i)
                        CopyEngineString(static_cast<const uint8_t*>(entries[i]) + kMapEntryTitle,
                                         titles[i], kJumpTitleBytes);
                    count = found;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    count = 0;
                    return false;
                }
            }

            // The file name of displayed row `index`, read from the live deque.
            bool TryReadDisplayedFileName(const uint8_t* component, unsigned index, char* out, size_t outSize)
            {
                static const void* entries[kJumpMaxMaps];
                out[0] = '\0';
                __try
                {
                    const uint8_t* deque = *reinterpret_cast<const uint8_t* const*>(component + kComponentFilteredDeque);
                    unsigned found = 0;
                    if (!CollectDequeEntries(deque, entries, kJumpMaxMaps, found) || index >= found)
                        return false;
                    CopyEngineString(static_cast<const uint8_t*>(entries[index]) + kMapEntryFileName, out, outSize);
                    return out[0] != '\0';
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    out[0] = '\0';
                    return false;
                }
            }

            bool LetterJumpScreenLive()
            {
                return g_LetterJumpActive && g_JumpScreen && g_CreateScreenSlot &&
                       CurrentCreateScreen() == g_JumpScreen;
            }

            void JumpToLetter(char letter)
            {
                static char titles[kJumpMaxMaps][kJumpTitleBytes];
                static const char* titlePointers[kJumpMaxMaps];

                uint8_t* component = nullptr;
                char label[256] = {};
                char reselect[260] = {};
                if (!TryPrepareRefresh(g_JumpScreen, component, label, sizeof(label), reselect, sizeof(reselect)))
                    return;

                unsigned count = 0;
                int selected = -1;
                // An empty displayed list must not reach the refresh: hosting
                // selects row 0 there unchecked.
                if (!TryReadDisplayedTitles(component, titles, count, selected) || count == 0)
                    return;
                for (unsigned i = 0; i < count; ++i)
                    titlePointers[i] = titles[i];

                const int target = MapLetterJump::FindNextByLetter(titlePointers, count, selected, letter);
                if (target < 0 || target == selected)
                    return;

                char targetFile[260] = {};
                if (!TryReadDisplayedFileName(component, static_cast<unsigned>(target), targetFile, sizeof(targetFile)))
                    return;
                if (!TryRunRefresh(component, label, targetFile))
                {
                    LogShimA(LogLevel::Warn, kComponent, "[MAPFILTER] letter jump refresh faulted");
                    return;
                }
                LogShimA(LogLevel::Info, kComponent, "[MAPFILTER] letter jump '%c': row %d -> %d (%s)",
                         letter, selected, target, targetFile);
            }

            void __cdecl SearchDecorHoverNoop(void* /*param*/)
            {
            }

            // One flat decorative piece (a button showing one texture in every
            // state, no click handler), as the options screens build their
            // panel frames. Added before the entry so it draws underneath.
            void* AddSearchDecor(void* parent, const char* name, float x, float y, float w, float h,
                                 const char* texture)
            {
                void* mem = ::operator new(kUiButtonSize, std::nothrow);
                if (!mem)
                    return nullptr;
                std::memset(mem, 0, kUiButtonSize);
                void* piece = g_BzrFn_ButtonCtor(mem, name, x, y, w, h, 0x20, parent, 0, 0);
                if (!piece)
                {
                    ::operator delete(mem, std::nothrow);
                    return nullptr;
                }
                g_BzrFn_SetTextureOff(piece, texture);
                g_BzrFn_SetTextureOver(piece, texture);
                g_BzrFn_SetTextureOn(piece, texture);
                g_BzrFn_SetOnHover(piece, reinterpret_cast<void*>(&SearchDecorHoverNoop));
                g_BzrFn_AddChild(parent, piece, 0);
                return piece;
            }

            // Plate and border behind the entry so it reads as a text field.
            // Skipped (the entry stays bare) when the textures are not deployed.
            void BuildSearchChrome(void* parent)
            {
                if (!g_BzrFn_SetTextureOff || !g_BzrFn_SetTextureOver || !g_BzrFn_SetTextureOn ||
                    !g_BzrFn_SetOnHover || !Shell::IsTextureDeployed(kSearchPlateTexture) ||
                    !Shell::IsTextureDeployed(kSearchBorderTexture))
                {
                    return;
                }
                constexpr float x = kSearchX;
                constexpr float y = kSearchY;
                constexpr float w = kSearchWidth;
                constexpr float h = kSearchHeight;
                constexpr float b = kSearchBorder;
                AddSearchDecor(parent, "OpenShimMapSearchPlate", x, y, w, h, kSearchPlateTexture);
                g_SearchFrame[0] = AddSearchDecor(parent, "OpenShimMapSearchTop", x, y, w, b, kSearchBorderTexture);
                g_SearchFrame[1] = AddSearchDecor(parent, "OpenShimMapSearchBottom", x, y + h - b, w, b, kSearchBorderTexture);
                g_SearchFrame[2] = AddSearchDecor(parent, "OpenShimMapSearchLeft", x, y, b, h, kSearchBorderTexture);
                g_SearchFrame[3] = AddSearchDecor(parent, "OpenShimMapSearchRight", x + w - b, y, b, h, kSearchBorderTexture);
            }

            bool CreateSearchBox(uint8_t* screen)
            {
                if (!g_BzrFn_TextEntryCtor || !g_BzrFn_ButtonCtor || !g_BzrFn_AddChild ||
                    !g_BzrFn_SetOnClick || !g_BzrFn_SetTooltip || !g_BzrFn_TextEntryAppendChar)
                {
                    return false;
                }
                void* parent = nullptr;
                __try
                {
                    parent = *reinterpret_cast<void**>(screen + kScreenWidgetParent);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                if (!parent)
                    return false;

                void* entryMem = ::operator new(kUiTextEntrySize, std::nothrow);
                void* buttonMem = ::operator new(kUiButtonSize, std::nothrow);
                if (!entryMem || !buttonMem)
                {
                    ::operator delete(entryMem, std::nothrow);
                    ::operator delete(buttonMem, std::nothrow);
                    return false;
                }
                std::memset(entryMem, 0, kUiTextEntrySize);
                std::memset(buttonMem, 0, kUiButtonSize);

                void* entry = nullptr;
                void* button = nullptr;
                __try
                {
                    BuildSearchChrome(parent);
                    entry =g_BzrFn_TextEntryCtor(entryMem, 0, 1, kSearchVisibleCharacters,
                                                  "OpenShimMapSearch", kSearchX, kSearchY,
                                                  kSearchWidth, kSearchHeight, 0x8020, parent);
                    if (!entry)
                        return false;
                    if (g_BzrFn_TextEntrySetInputLimit)
                        g_BzrFn_TextEntrySetInputLimit(entry, kSearchInputLimit);
                    g_BzrFn_SetTooltip(entry, SearchPlaceholder());
                    g_BzrFn_AddChild(parent, entry, 0);

                    // The entry has no click path of its own that reaches
                    // the shim. A textureless button over it, added after it
                    // so it is ahead in the hit walk, starts editing; it
                    // draws nothing, leaving the entry visible.
                    button = g_BzrFn_ButtonCtor(buttonMem, "OpenShimMapSearchEdit", kSearchX, kSearchY,
                                                kSearchWidth, kSearchHeight, 0x20, parent, 0, 0);
                    if (button)
                    {
                        g_BzrFn_SetOnClick(button, reinterpret_cast<void*>(&MapSearchOnClick));
                        g_BzrFn_AddChild(parent, button, 0);
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    LogShimA(LogLevel::Warn, kComponent, "[MAPFILTER] search box construction faulted code=0x%08X",
                             static_cast<uint32_t>(GetExceptionCode()));
                    return false;
                }
                if (!button)
                    return false;

                g_SearchScreen = screen;
                g_SearchParent = parent;
                g_SearchEntry = entry;
                return true;
            }

            void* __fastcall CreateScreenBuiltHook(void* self, void* /*edx*/, void* arg)
            {
                // Forget the previous visit first: the ctor itself runs the
                // first filter pass, and a new screen can reuse the old one's
                // address.
                ForgetSearchBox();
                g_JumpScreen = nullptr;
                g_FilterScreen = nullptr;
                void* const screen = g_CreateScreenCtor(self, arg);
                if (screen)
                {
                    if (g_ExtrasScreenActive)
                    {
                        TopUpFilterList(static_cast<uint8_t*>(screen));
                        const bool built = CreateSearchBox(static_cast<uint8_t*>(screen));
                        LogShimA(built ? LogLevel::Info : LogLevel::Warn, kComponent,
                                 "[MAPFILTER] search box %s", built ? "built" : "not built");
                    }
                    g_JumpScreen = static_cast<uint8_t*>(screen);
                }
                return screen;
            }

            bool ResolveCode(const char* name, uint32_t& address)
            {
                return HookEngine::ResolveEngineAddress(name, address) == HookEngine::EngineAddressStatus::Bound;
            }

            bool ResolveData(const char* name, uint32_t& address)
            {
                return HookEngine::ResolveEngineAddress(name, address) == HookEngine::EngineAddressStatus::BoundData;
            }
        }

        bool TryRouteMapSearchChar(uint8_t character, FnUiTextEntryAppendChar original, uint8_t& result)
        {
            if (!g_SearchEditing)
                return false;
            if (!original || !SearchEntryLive())
            {
                // The screen closed while editing; its children are gone.
                ForgetSearchBox();
                return false;
            }

            result = 1;
            if (character == '\r' || character == '\n')
            {
                // Enter stops editing; it never reaches the entry, which has
                // no Enter callback.
                EndSearchEdit();
                return true;
            }
            if (character == 0x1B)
            {
                // Escape clears the text first and stops editing once it is
                // already empty. It never reaches the entry (it would be
                // appended).
                if (g_SearchText[0] != '\0' && TryClearSearchEntry())
                {
                    g_SearchText[0] = '\0';
                    RefreshMapListForSearch();
                    ShowSearchText();
                }
                else
                {
                    EndSearchEdit();
                }
                return true;
            }
            if (character == '\t')
            {
                // Tab leaves the field. Swallowed: stock would append the
                // control code to the entry that receives it.
                EndSearchEdit();
                return true;
            }

            char before[kSearchInputLimit + 1] = {};
            CopyText(before, sizeof(before), g_SearchText);
            result = original(g_SearchEntry, character);
            char text[kSearchInputLimit + 1] = {};
            TryReadSearchEntryText(text, sizeof(text));
            if (std::strcmp(text, before) != 0)
            {
                CopyText(g_SearchText, sizeof(g_SearchText), text);
                RefreshMapListForSearch();
            }
            ShowSearchText();
            return true;
        }

        bool TryRouteMapListLetterJump(uint8_t character, uint8_t& result)
        {
            const char letter = MapLetterJump::LetterFromControlCode(character);
            // Backspace, Tab, Ctrl+Enter and Enter share these codes; only a
            // held Ctrl (synchronous with the WM_CHAR being dispatched) makes
            // one a jump. Cheapest tests first: this runs for every character.
            if (letter == 0 || !g_LetterJumpActive || GetKeyState(VK_CONTROL) >= 0)
                return false;
            // While the search box is being edited, Ctrl+H/Ctrl+Enter keep
            // their stock editing meaning.
            if (g_SearchEditing || !LetterJumpScreenLive())
                return false;
            result = 1; // swallowed: stock would append the control code to chat
            JumpToLetter(letter);
            return true;
        }

        // Mode-stress driver (mode_stress_driver.cpp): selects `mapFile` in the
        // live Create Game screen through the same re-filter letter jump uses,
        // keeping the current filter. `selected` receives the map selected
        // afterwards; false when the screen hook is not installed or no screen.
        bool SelectCreateScreenMapByFile(const char* mapFile, char* selected, size_t selectedSize)
        {
            if (selected && selectedSize)
                selected[0] = '\0';
            if (!mapFile || !g_CreateScreenSlot || !g_MapFilterRefresh || !g_ComponentSelectedEntry)
                return false;
            uint8_t* screen = CurrentCreateScreen();
            if (!screen)
                return false;
            uint8_t* component = nullptr;
            char label[256] = {};
            char reselect[260] = {};
            if (!TryPrepareRefresh(screen, component, label, sizeof(label), reselect, sizeof(reselect)) ||
                !TryRunRefresh(component, label, mapFile))
                return false;
            __try
            {
                const uint8_t* entry = g_ComponentSelectedEntry(component);
                if (entry && selected)
                    CopyEngineString(entry + kMapEntryFileName, selected, selectedSize);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        namespace
        {
            enum class FiltersInstall
            {
                Retry,  // an address did not resolve yet; try again later
                Failed, // stood down for good; no extra key is offered
                Done,
            };

            FiltersInstall InstallExtraFilters()
            {
                uint32_t predicate = 0;
                uint32_t appendCall = 0;
                uint32_t pushBack = 0;
                uint32_t keysBuilt = 0;
                uint32_t vectorPush = 0;
                const bool resolved =
                    ResolveCode("MapFilterPredicate", predicate) &&
                    ResolveCode("MapFilterAppendCall", appendCall) &&
                    ResolveCode("MapDequePushBack", pushBack) &&
                    ResolveCode("MapFilterKeysBuilt", keysBuilt) &&
                    ResolveCode("VectorStringPushBack", vectorPush) &&
                    ResolveData("MapManagerSlot", g_MapManagerSlot);
                if (!resolved || !g_BzrFn_BzrStringCtorFromCStr || !g_BzrFn_BzrStringDtor)
                {
                    if (!g_MapFilterExtrasInstallLogged)
                    {
                        LogShimA(LogLevel::Warn, kComponent, "[MAPFILTER] extra filters stand down: an engine address did not verify");
                        g_MapFilterExtrasInstallLogged = true;
                    }
                    return FiltersInstall::Retry;
                }
                g_MapDequePushBack = reinterpret_cast<FnMapDequePushBack>(pushBack);
                g_VectorStringPushBack = reinterpret_cast<FnVectorStringPushBack>(vectorPush);

                // Filtering first, then the list entries: an entry is only
                // offered once selecting it can actually narrow the list.
                if (!InstallInlineDetour32(g_PredicateDetour, predicate,
                                           reinterpret_cast<void*>(&MapFilterPredicateHook),
                                           sizeof(kPredicatePrologue), kPredicatePrologue,
                                           sizeof(kPredicatePrologue)))
                {
                    LogShimA(LogLevel::Warn, kComponent, "[MAPFILTER] extra filters stand down: predicate detour refused");
                    return FiltersInstall::Failed;
                }
                if (!g_AppendHookInstalled)
                {
                    if (!RedirectCallTarget(appendCall, pushBack, reinterpret_cast<uintptr_t>(&MapFilterAppendHook)))
                    {
                        // The predicate detour stays, but with no append hook an extra
                        // key would show every map; since no extra key is offered
                        // below and no search box is built, the detour only ever sees
                        // stock keys and forwards them.
                        LogShimA(LogLevel::Warn, kComponent, "[MAPFILTER] extra filters stand down: append call site did not match");
                        return FiltersInstall::Failed;
                    }
                    g_AppendHookInstalled = true;
                }
                if (!InstallInlineDetour32(g_KeysBuiltDetour, keysBuilt,
                                           reinterpret_cast<void*>(&MapFilterKeysBuiltStub),
                                           sizeof(kKeysBuiltBytes), kKeysBuiltBytes,
                                           sizeof(kKeysBuiltBytes), BZROpenShim::PublishTrampolineSlot(g_KeysBuiltTrampoline)))
                {
                    LogShimA(LogLevel::Warn, kComponent, "[MAPFILTER] extra filters stand down: filter-list detour refused");
                    return FiltersInstall::Failed;
                }
                // The detour publishes its trampoline only after the jump is
                // written. That is safe here because this runs in late init, long
                // before the Create Game screen can exist to reach the stub.
                g_KeysBuiltTrampoline = g_KeysBuiltDetour.trampoline;
                // Filter dropdown scroll: arrow callbacks need the scroll
                // entries and the list vtable; the wheel detour additionally
                // needs the Create override site and the UI root. A failure
                // here only leaves the stock (broken) arrows/wheel — the
                // filters and search box above are unaffected.
                if (!g_FilterWheelInstalled)
                {
                    uint32_t createWheel = 0;
                    ResolveCode("ResDropListScrollUp", g_FilterScrollUpAddr);
                    ResolveCode("ResDropListScrollDown", g_FilterScrollDownAddr);
                    ResolveData("SelectlistVtable", g_FilterSelectlistVtable);
                    ResolveData("UiPerfShellWrapperGlobal", g_FilterRootGlobal);
                    if (!g_FilterScrollUpAddr || !g_FilterScrollDownAddr || !g_FilterSelectlistVtable)
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "[MAPFILTER] filter dropdown arrows unavailable: an engine address did not verify");
                    }
                    if (ResolveCode("CreateGameWheel", createWheel) && g_FilterRootGlobal &&
                        g_FilterScrollUpAddr && g_FilterScrollDownAddr && g_FilterSelectlistVtable)
                    {
                        // publishedTrampoline: the helper publishes the
                        // trampoline under InterlockedExchangePointer before
                        // threads resume, so a wheel event in the install
                        // window reaches stock instead of the null check.
                        if (InstallInlineDetour32(g_CreateWheelDetour, createWheel,
                                                  reinterpret_cast<void*>(&CreateWheelHook),
                                                  sizeof(kCreateWheelPrologue), kCreateWheelPrologue,
                                                  sizeof(kCreateWheelPrologue),
                                                  reinterpret_cast<void* volatile*>(&g_CreateWheelTrampoline)))
                        {
                            g_CreateWheelTrampoline =
                                reinterpret_cast<FnCreateWheel>(g_CreateWheelDetour.trampoline);
                            g_FilterWheelInstalled = true;
                            LogShimA(LogLevel::Info, kComponent,
                                     "[MAPFILTER] filter dropdown wheel detour installed");
                        }
                        else
                        {
                            LogShimA(LogLevel::Warn, kComponent,
                                     "[MAPFILTER] filter dropdown wheel detour refused; stock wheel stays");
                        }
                    }
                    // Page arrows keep the dropdown open: needs the Create
                    // mouse-up override and the dropdown toggle. Without them
                    // the arrows still scroll; the click just closes the list.
                    uint32_t createMouseUp = 0;
                    uint32_t filterToggle = 0;
                    if (g_FilterScrollUpAddr && ResolveCode("CreateGameMouseUp", createMouseUp) &&
                        ResolveCode("CreateGameFilterToggle", filterToggle))
                    {
                        g_CreateFilterToggle = reinterpret_cast<FnCreateFilterToggle>(filterToggle);
                        if (InstallInlineDetour32(g_CreateMouseUpDetour, createMouseUp,
                                                  reinterpret_cast<void*>(&CreateMouseUpHook),
                                                  sizeof(kCreateMouseUpPrologue), kCreateMouseUpPrologue,
                                                  sizeof(kCreateMouseUpPrologue),
                                                  reinterpret_cast<void* volatile*>(&g_CreateMouseUpTrampoline)))
                        {
                            g_CreateMouseUpTrampoline =
                                reinterpret_cast<FnCreateMouseUp>(g_CreateMouseUpDetour.trampoline);
                            LogShimA(LogLevel::Info, kComponent,
                                     "[MAPFILTER] filter dropdown arrows keep it open (mouse-up detour installed)");
                        }
                        else
                        {
                            g_CreateFilterToggle = nullptr;
                            LogShimA(LogLevel::Warn, kComponent,
                                     "[MAPFILTER] filter mouse-up detour refused; arrow clicks close the dropdown");
                        }
                    }
                }
                // Map description guard: independent of the wheel/arrows;
                // failure leaves the stock +-1000 move (and the description
                // off the left edge while the dropdown is open).
                if (!g_MapCompToggleInstalled)
                {
                    uint32_t toggleSite = 0;
                    if (ResolveCode("MapCompFilterToggle", toggleSite) &&
                        InstallInlineDetour32(g_MapCompToggleDetour, toggleSite,
                                              reinterpret_cast<void*>(&MapCompToggleHook),
                                              sizeof(kMapCompTogglePrologue), kMapCompTogglePrologue,
                                              sizeof(kMapCompTogglePrologue),
                                              reinterpret_cast<void* volatile*>(&g_MapCompToggleTrampoline)))
                    {
                        g_MapCompToggleInstalled = true;
                        LogShimA(LogLevel::Info, kComponent,
                                 "[MAPFILTER] map description toggle guard installed");
                    }
                    else
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "[MAPFILTER] map description toggle guard unavailable; stock move stays");
                    }
                }
                LogShimA(LogLevel::Info, kComponent,
                         "[MAPFILTER] extra filters installed (Favorites, 5+ Players, Stock Maps, Stock BZ98/TRO, Mission/Action MPI, CR Co-op)");
                return FiltersInstall::Done;
            }

            // Reads lobbyRecord's Workshop ID (+0xFC) and map file (+0xDC).
            // POD-only: called from inside __try.
            bool TryReadLobbyRecordMapFields(const uint8_t* lobbyRecord,
                                             char* workshopId, size_t workshopIdSize,
                                             char* mapFile, size_t mapFileSize)
            {
                __try
                {
                    if (!lobbyRecord)
                        return false;
                    CopyEngineString(lobbyRecord + kLobbyRecordWorkshopId, workshopId, workshopIdSize);
                    CopyEngineString(lobbyRecord + kLobbyRecordMapFile, mapFile, mapFileSize);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool TryReadStringSize(const BzrString* s, uint32_t& outSize)
            {
                __try
                {
                    if (!s)
                        return false;
                    outSize = s->size;
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool TryAppendEngineCStr(BzrString* dest, const char* text, BzrString*& outResult)
            {
                __try
                {
                    BzrString temp;
                    g_BzrFn_BzrStringCtorFromCStr(&temp, text);
                    outResult = g_BzrStringAppendString(dest, &temp);
                    g_BzrFn_BzrStringDtor(&temp);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // Called from LobbyMapTitleAppendStub when the lobby UI appends the
            // local map's title into the display string [ebp-0x28]. When the
            // local map is missing (title empty), falls back to "<modId>/<map>"
            // or "<map>" using the engine's own MSVC120 string helpers.
            BzrString* __cdecl HandleLobbyMapTitleAppend(BzrString* dest,
                                                         const BzrString* mapTitle,
                                                         const uint8_t* lobbyRecord)
            {
                if (!g_BzrStringAppendString)
                    return dest;
                uint32_t titleSize = 0;
                if (!TryReadStringSize(mapTitle, titleSize) || titleSize > 0 ||
                    !lobbyRecord || !g_BzrFn_BzrStringCtorFromCStr || !g_BzrFn_BzrStringDtor)
                {
                    return g_BzrStringAppendString(dest, mapTitle);
                }

                char workshopId[64] = {};
                char mapFile[128] = {};
                char formatted[224] = {};
                if (TryReadLobbyRecordMapFields(lobbyRecord, workshopId, sizeof(workshopId),
                                                mapFile, sizeof(mapFile)) &&
                    MapFilterExtras::FormatUnknownLobbyMapName(workshopId, mapFile,
                                                               formatted, sizeof(formatted)))
                {
                    BzrString* result = dest;
                    if (TryAppendEngineCStr(dest, formatted, result))
                        return result;
                }
                return g_BzrStringAppendString(dest, mapTitle);
            }

            // Entry contract (RedirectCallTarget at 0x007A1902, CALL 0x00449810):
            //   ecx       = BzrString* dest ([ebp-0x28])
            //   [esp + 0] = return address (0x007A1907)
            //   [esp + 4] = const BzrString* mapTitle ([ebp-0x11C])
            //   ebp       = caller's frame pointer ([ebp-0x144] = lobbyRecord)
            // Callee pops 4 bytes (ret 4) and returns `dest` in eax.
            __declspec(naked) void LobbyMapTitleAppendStub()
            {
                __asm
                {
                    mov  eax, dword ptr [ebp - 0x144]
                    push eax
                    push dword ptr [esp + 8]
                    push ecx
                    call HandleLobbyMapTitleAppend
                    add  esp, 12
                    ret  4
                }
            }

            void InstallLobbyUnknownMapNameFix()
            {
                if (g_LobbyUnknownMapInstalled)
                    return;
                uint32_t appendCall = 0;
                uint32_t appendFn = 0;
                if (!ResolveCode("LobbyMapTitleAppendCall", appendCall) ||
                    !ResolveCode("BzrStringAppendString", appendFn) ||
                    !g_BzrFn_BzrStringCtorFromCStr || !g_BzrFn_BzrStringDtor)
                {
                    return;
                }
                g_BzrStringAppendString = reinterpret_cast<FnBzrStringAppendString>(appendFn);
                if (!RedirectCallTarget(appendCall, appendFn,
                                        reinterpret_cast<uintptr_t>(&LobbyMapTitleAppendStub)))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[MAPFILTER] lobby unknown map name hook stood down: call site did not match");
                    g_LobbyUnknownMapInstalled = true;
                    return;
                }
                g_LobbyUnknownMapInstalled = true;
                LogShimA(LogLevel::Info, kComponent,
                         "[MAPFILTER] lobby unknown map name fallback installed");
            }

            // Applies game-mode RGB colors to every currently visible row of
            // the Create Game map list, with strict bounds checks on both the
            // visible row vector and the filtered deque.
            void ApplyMapListRowColors(uint8_t* component)
            {
                if (!component || !g_StaticTextRebuild)
                    return;
                __try
                {
                    uint8_t* selectlist = *reinterpret_cast<uint8_t**>(component + kComponentSelectlist);
                    const uint8_t* deque = *reinterpret_cast<const uint8_t* const*>(component + kComponentFilteredDeque);
                    if (!selectlist || !deque)
                        return;

                    const int32_t scrollOffset = *reinterpret_cast<const int32_t*>(selectlist + kSelectlistScrollOffset);
                    uint8_t* const* rowsBegin = *reinterpret_cast<uint8_t* const* const*>(selectlist + kSelectlistRowsBegin);
                    uint8_t* const* rowsEnd = *reinterpret_cast<uint8_t* const* const*>(selectlist + kSelectlistRowsEnd);
                    if (!rowsBegin || !rowsEnd || rowsEnd <= rowsBegin)
                        return;
                    const size_t rawRows = static_cast<size_t>(rowsEnd - rowsBegin);
                    const size_t rowCount = rawRows > 256 ? 256 : rawRows;

                    const uint8_t* const* blocks = *reinterpret_cast<const uint8_t* const* const*>(deque + 0x4);
                    const uint32_t mapSize = *reinterpret_cast<const uint32_t*>(deque + 0x8);
                    const uint32_t first = *reinterpret_cast<const uint32_t*>(deque + 0xC);
                    const uint32_t count = *reinterpret_cast<const uint32_t*>(deque + kDequeCount);
                    if (!blocks || mapSize == 0 || (mapSize & (mapSize - 1)) != 0 || count == 0)
                        return;

                    // Stock RGB per row widget, captured on first sight (before
                    // we ever colour that row): rgb == 0 means "stock colour",
                    // and reused row widgets must be restored to it instead of
                    // keeping the previous map's mode colour (#1446).
                    static uint8_t* s_stockRows[512] = {};
                    static uint32_t s_stockRgbs[512] = {};
                    static size_t s_stockCount = 0;
                    const auto stockRgbFor = [](uint8_t* row, uint32_t currentRgb) {
                        for (size_t k = 0; k < s_stockCount; ++k)
                        {
                            if (s_stockRows[k] == row)
                                return s_stockRgbs[k];
                        }
                        if (s_stockCount < _countof(s_stockRows))
                        {
                            s_stockRows[s_stockCount] = row;
                            s_stockRgbs[s_stockCount] = currentRgb;
                            ++s_stockCount;
                        }
                        return currentRgb;
                    };

                    for (size_t i = 0; i < rowCount; ++i)
                    {
                        const int64_t entryIndex = static_cast<int64_t>(scrollOffset) + static_cast<int64_t>(i);
                        if (entryIndex < 0 || static_cast<uint64_t>(entryIndex) >= count)
                            continue;
                        const uint8_t* entry = blocks[(first + static_cast<uint32_t>(entryIndex)) & (mapSize - 1)];
                        if (!entry)
                            continue;
                        const char modeChar = *reinterpret_cast<const char*>(entry + kMapEntryModeChar);
                        const uint32_t rgb = MapFilterExtras::MapListModeColorRgb(modeChar);
                        uint8_t* row = rowsBegin[i];
                        if (!row)
                            continue;
                        uint32_t* colorSlot = reinterpret_cast<uint32_t*>(row + kStaticTextColorRgb);
                        // Capture stock on first sight even for coloured modes,
                        // before this row is ever written.
                        const uint32_t stockRgb = stockRgbFor(row, *colorSlot & 0x00FFFFFFu);
                        const uint32_t wantRgb = rgb != 0 ? rgb : stockRgb;
                        const uint32_t desired = (*colorSlot & 0xFF000000u) | (wantRgb & 0x00FFFFFFu);
                        if (*colorSlot != desired)
                        {
                            *colorSlot = desired;
                            g_StaticTextRebuild(row);
                        }
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            void __fastcall MapComponentPopulateListHook(void* component, void* /*edx*/)
            {
                const auto orig = reinterpret_cast<FnMapComponentVoid>(g_PopulateListDetour.trampoline);
                if (orig)
                    orig(component);
                ApplyMapListRowColors(static_cast<uint8_t*>(component));
            }

            void __fastcall MapComponentRefreshVisibleHook(void* component, void* /*edx*/)
            {
                const auto orig = reinterpret_cast<FnMapComponentVoid>(g_RefreshVisibleDetour.trampoline);
                if (orig)
                    orig(component);
                ApplyMapListRowColors(static_cast<uint8_t*>(component));
            }

            void InstallMapListModeColorsIfEnabled()
            {
                if (g_MapListModeColorsInstalled || !ShouldEnableMapListModeColors())
                    return;
                uint32_t populateAddr = 0;
                uint32_t refreshAddr = 0;
                uint32_t rebuildAddr = 0;
                if (!ResolveCode("MapComponentPopulateList", populateAddr) ||
                    !ResolveCode("MapComponentRefreshVisible", refreshAddr) ||
                    !ResolveCode("StaticTextRebuild", rebuildAddr))
                {
                    return;
                }
                g_StaticTextRebuild = reinterpret_cast<FnStaticTextRebuild>(rebuildAddr);
                const bool okPop = InstallInlineDetour32(
                    g_PopulateListDetour, populateAddr,
                    reinterpret_cast<void*>(&MapComponentPopulateListHook),
                    sizeof(kPopulateListPrologue), kPopulateListPrologue,
                    sizeof(kPopulateListPrologue));
                const bool okRef = InstallInlineDetour32(
                    g_RefreshVisibleDetour, refreshAddr,
                    reinterpret_cast<void*>(&MapComponentRefreshVisibleHook),
                    sizeof(kRefreshVisiblePrologue), kRefreshVisiblePrologue,
                    sizeof(kRefreshVisiblePrologue));
                g_MapListModeColorsInstalled = true;
                if (okPop || okRef)
                {
                    LogShimA(LogLevel::Info, kComponent,
                             "[MAPFILTER] map list mode colors installed (populate=%s, refresh=%s)",
                             okPop ? "on" : "off", okRef ? "on" : "off");
                }
                else
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[MAPFILTER] map list mode colors stood down: detours refused");
                }
            }

            // The screen hook (dropdown top-up, search box and letter jump) is
            // separate: the filters above work without it, and letter jump
            // works without the filters.
            void InstallScreenHook(bool extras, bool letterJump)
            {
                uint32_t factoryCall = 0;
                uint32_t screenCtor = 0;
                uint32_t refresh = 0;
                uint32_t selectedText = 0;
                uint32_t selectedEntry = 0;
                const bool screenResolved =
                    ResolveCode("MultiCreateFactoryCall", factoryCall) &&
                    ResolveCode("MultiCreateScreenCtor", screenCtor) &&
                    ResolveCode("MapFilterRefresh", refresh) &&
                    ResolveCode("SelectlistSelectedText", selectedText) &&
                    ResolveCode("MapComponentSelectedEntry", selectedEntry) &&
                    ResolveData("MultiCreateScreenSlot", g_CreateScreenSlot);
                if (!screenResolved)
                {
                    LogShimA(LogLevel::Warn, kComponent, "[MAPFILTER] create screen hook stands down: an engine address did not verify");
                    return;
                }
                g_CreateScreenCtor = reinterpret_cast<FnCreateScreenCtor>(screenCtor);
                g_MapFilterRefresh = reinterpret_cast<FnMapFilterRefresh>(refresh);
                g_SelectlistSelectedText = reinterpret_cast<FnSelectlistSelectedText>(selectedText);
                g_ComponentSelectedEntry = reinterpret_cast<FnComponentSelectedEntry>(selectedEntry);
                if (!RedirectCallTarget(factoryCall, screenCtor, reinterpret_cast<uintptr_t>(&CreateScreenBuiltHook)))
                {
                    LogShimA(LogLevel::Warn, kComponent, "[MAPFILTER] create screen hook stands down: screen factory call did not match");
                    return;
                }
                g_ExtrasScreenActive = extras;
                g_LetterJumpActive = letterJump;
                LogShimA(LogLevel::Info, kComponent, "[MAPFILTER] create screen hook installed (search box and top-up %s, letter jump %s)",
                         extras ? "on" : "off", letterJump ? "on" : "off");
            }
            void InstallLongMapNameFallbackIfNeeded()
            {
                if (g_AppendHookInstalled)
                    return;
                uint32_t appendCall = 0;
                uint32_t pushBack = 0;
                if (!ResolveCode("MapFilterAppendCall", appendCall) ||
                    !ResolveCode("MapDequePushBack", pushBack))
                {
                    if (!g_LongMapFallbackLogged)
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "[MAPFILTER] long-map fallback stands down: append call site did not verify");
                        g_LongMapFallbackLogged = true;
                    }
                    return;
                }
                g_MapDequePushBack = reinterpret_cast<FnMapDequePushBack>(pushBack);
                if (!RedirectCallTarget(appendCall, pushBack, reinterpret_cast<uintptr_t>(&MapFilterAppendHook)))
                {
                    if (!g_LongMapFallbackLogged)
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "[MAPFILTER] long-map fallback stands down: append call redirect failed");
                        g_LongMapFallbackLogged = true;
                    }
                    return;
                }
                g_AppendHookInstalled = true;
                LogShimA(LogLevel::Info, kComponent,
                         "[MAPFILTER] long-map fallback installed: hiding maps with >15-char file names (engine cannot load them)");
            }
        }

        void InstallMapFilterExtrasIfEnabled()
        {
            InstallLobbyUnknownMapNameFix();
            InstallMapListModeColorsIfEnabled();
            InstallLongMapNameFallbackIfNeeded();

            if (g_MapFilterExtrasInstalled)
                return;
            const bool extras = ShouldEnableMapFilterExtras();
            const bool letterJump = ShouldEnableLetterJump();
            if (!extras && !letterJump)
                return;

            bool filtersDone = false;
            if (extras)
            {
                const FiltersInstall filters = InstallExtraFilters();
                if (filters == FiltersInstall::Retry)
                    return;
                filtersDone = filters == FiltersInstall::Done;
            }
            g_MapFilterExtrasInstalled = true;

            // The search box and top-up are offered only with the filters in
            // place; letter jump needs neither.
            const bool extrasScreen = extras && filtersDone;
            if (extrasScreen || letterJump)
                InstallScreenHook(extrasScreen, letterJump);
        }
    }
}
