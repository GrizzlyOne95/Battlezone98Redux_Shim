// lobby_screen_hooks.cpp
// BZR Open Shim - multiplayer lobby screen hooks: the cUI_TextEntry
// AppendChar detour behind the live nickname entry and the create-screen
// "Map Layout" preview overflow fix, split out of bzr_hooks.cpp.
#include "bzr_hooks.h"
#include "bzr_object_layout.h"
#include "bzr_hooks_internal.h"
#include "engine_globals.h"
#include "game_state.h"
#include "openshim_ini.h"
#include "openshim_preset_migration.h"
#include "openshim_assets.h"
#include "terrain_proxy.h"
#include "terrain_tile_blend.h"
#include "bzr_options_ui.h"
#include "lobby_openshim_markers.h"
#include "remembered_mesh_bounds_table.h"
#include "patches.h"
#include "patcher.h"
#include "fog_wake_feature.h"
#include "mp_vehicle_preview_fix.h"
#include "shim_log.h"
#include "x86_length.h"
#include "ogre_shader_cache.h"
#include "ogre_enhanced_light_selection.h"
#include "render_effect_intent.h"
#include "render_profile_runtime.h"
#include "native_ui.h"
#include "../engine/native_ui_validation.h"
#include "ogre_animation_profiler.h"
#include "ogre_profiler_algorithms.h"
#include "weapon_convergence.h"
#include "headlight_falloff.h"
#include "shadow_far_distance.h"
#include "sun_flash.h"
#include "chunk_batch_invalidation.h"
#include "ai_range_policy.h"
#include "lcbench_safety_policy.h"
#include "hook_engine.h"
#include "ui_performance.h"
#include "openshim_events.h"
#include "player_kill_trace.h"
#include "net_optimizer.h"
#include "pond_class_label.h"
#include "text_entry_input_filter.h"
#include "lobby_team_commands.h"
#include "openshim_l10n_text.h"
#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <array>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <intrin.h>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <vector>

using BZROpenShim::L10n::ShimText;

namespace BZROpenShim
{
    namespace Hooks
    {
        bool g_LobbyNicknameInputHookInstalled = false;

        static InlineDetour32 g_TextEntryAppendCharDetour = {};

        static FnUiTextEntryAppendChar g_BzrFn_TextEntryAppendCharOriginal = nullptr;

        static bool g_LobbyNicknameInputHookFailureLogged = false;

        static volatile long g_NicknameInputTraceBudget = 16;

        // Change-only: one line per new (kind, value), never clipboard text.
        // kind 'd' = dropped control char (value = char), 'p' = paste
        // (value = characters fed).
        static void LogEntryInputEvent(char kind, size_t value)
        {
            static char s_lastKind = 0;
            static size_t s_lastValue = 0;
            if (kind == s_lastKind && value == s_lastValue)
                return;
            s_lastKind = kind;
            s_lastValue = value;
            if (kind == 'd')
                Log(L"[BZRNET] Text entry dropped control char 0x%02X\n",
                    static_cast<unsigned>(value));
            else
                Log(L"[BZRNET] Text entry pasted %u char(s) from the clipboard\n",
                    static_cast<unsigned>(value));
        }

        // CF_UNICODETEXT (synthesized from CF_TEXT when only that exists),
        // CF_TEXT as a fallback; printable ASCII up to the first line break.
        static std::string ReadPastableClipboardText()
        {
            std::string text;
            if (!OpenClipboard(nullptr))
                return text;
            if (HANDLE data = GetClipboardData(CF_UNICODETEXT))
            {
                if (const auto* wide = static_cast<const wchar_t*>(GlobalLock(data)))
                {
                    text = TextEntryInput::PastableText(wide);
                    GlobalUnlock(data);
                }
            }
            else if (HANDLE ansi = GetClipboardData(CF_TEXT))
            {
                if (const auto* narrow = static_cast<const char*>(GlobalLock(ansi)))
                {
                    text = TextEntryInput::PastableText(narrow);
                    GlobalUnlock(ansi);
                }
            }
            CloseClipboard();
            return text;
        }

        // Ctrl+V into our live entry: each character goes through stock
        // AppendChar, so the input limit and rendering stay stock.
        static uint8_t PasteClipboardIntoEntry(void* entry)
        {
            const std::string text = ReadPastableClipboardText();
            LogEntryInputEvent('p', text.size());
            if (text.empty() || !g_BzrFn_TextEntryAppendCharOriginal)
                return 1;
            if (g_ReplaceNicknameOnNextInput)
            {
                if (g_BzrFn_TextEntryClear)
                    g_BzrFn_TextEntryClear(entry);
                g_ReplaceNicknameOnNextInput = false;
            }
            uint8_t result = 1;
            for (const char c : text)
                result = g_BzrFn_TextEntryAppendCharOriginal(entry, static_cast<uint8_t>(c));
            return result;
        }

        // Lobby screens route keyboard characters to their own stock chat
        // entries through cUI_TextEntry::AppendChar (0x007CFA70), but they do
        // not share one reliable screen-level OnChar target. Intercept the
        // common append operation instead. The detour is inert unless the
        // player explicitly activated our live nickname entry.
        static uint8_t __fastcall TextEntryAppendCharNicknameHook(
            void* thisPtr,
            void* /*unusedEdx*/,
            uint8_t character)
        {
            // Ctrl+letter jumps the Create Game map list. It goes first so a
            // control code never reaches the search box either.
            uint8_t routed = 0;
            if (TryRouteMapListLetterJump(character, routed))
                return routed;
            // The Create Game map search box, while it is being edited.
            if (TryRouteMapSearchChar(character, g_BzrFn_TextEntryAppendCharOriginal, routed))
                return routed;

            void* const entry = g_ActiveNicknameEntry;
            void* const parent = g_ActiveNicknameParent;
            if (entry && parent && g_BzrFn_TextEntryAppendChar &&
                IsWidgetLiveChildOfParent(parent, entry))
            {
                const TextEntryInput::CharAction action = TextEntryInput::Classify(character);
                if (action == TextEntryInput::CharAction::Drop)
                {
                    // Stock would store the control code in the entry text,
                    // invisible but enough to make a server host invalid.
                    // Stock AppendChar returns nothing meaningful (void in
                    // the decompile); 1 matches the map search swallow.
                    LogEntryInputEvent('d', character);
                    return 1;
                }
                if (action == TextEntryInput::CharAction::Paste)
                    return PasteClipboardIntoEntry(entry);

                // A click means "replace" when a configured nickname is
                // already displayed. Keep it visible until the first actual
                // edit so clicking and pressing Enter remains a no-op update.
                if (g_ReplaceNicknameOnNextInput && character != '\r' && character != '\n')
                {
                    if (g_BzrFn_TextEntryClear)
                        g_BzrFn_TextEntryClear(entry);
                    g_ReplaceNicknameOnNextInput = false;
                }
                if (InterlockedDecrement(&g_NicknameInputTraceBudget) >= 0)
                    Log(L"[BZRNET] Nickname input routed (char=0x%02X enter=%hs)\n",
                        static_cast<unsigned>(character),
                        (character == '\r' || character == '\n') ? "yes" : "no");
                const bool isEnter = (character == '\r' || character == '\n');
                if (isEnter)
                    g_NicknameEnterDispatchEntry = entry;
                const uint8_t result = g_BzrFn_TextEntryAppendCharOriginal
                    ? g_BzrFn_TextEntryAppendCharOriginal(entry, character)
                    : 0;
                if (isEnter)
                {
                    g_NicknameEnterDispatchEntry = nullptr;
                    // AppendChar rebuilds the rendered text after invoking its
                    // Enter callback. Paint confirmation only after it returns
                    // so the rebuild cannot immediately erase the message.
                    if (g_PendingNicknameConfirmationEntry == entry)
                    {
                        g_PendingNicknameConfirmationEntry = nullptr;
                        ShowNicknameApplyConfirmation(
                            entry, g_PendingNicknameConfirmationResult);
                    }
                }
                return result;
            }

            if (entry || parent)
            {
                // A rebuilt lobby invalidates injected children. Drop edit
                // mode before falling back so stale pointers receive no input.
                g_ActiveNicknameEntry = nullptr;
                g_ActiveNicknameParent = nullptr;
                g_NicknameEnterDispatchEntry = nullptr;
                g_ReplaceNicknameOnNextInput = false;
            }
            return g_BzrFn_TextEntryAppendCharOriginal
                ? g_BzrFn_TextEntryAppendCharOriginal(thisPtr, character)
                : 0;
        }

        void InstallNicknameTextEntryInputHookIfPossible()
        {
            if (g_LobbyNicknameInputHookInstalled)
                return;

            const uintptr_t kTextEntryAppendCharAddr = HookEngine::EngineAddress("TextEntryAppendChar");
            if (kTextEntryAppendCharAddr == 0)
                return;
            // push ebp; mov ebp,esp; push -1 -- complete instructions only.
            static constexpr uint8_t kExpectedBytes[] =
            {
                0x55, 0x8B, 0xEC, 0x6A, 0xFF
            };

            if (!InstallInlineDetour32(
                    g_TextEntryAppendCharDetour,
                    kTextEntryAppendCharAddr,
                    reinterpret_cast<void*>(TextEntryAppendCharNicknameHook),
                    sizeof(kExpectedBytes),
                    kExpectedBytes,
                    sizeof(kExpectedBytes), BZROpenShim::PublishTrampolineSlot(g_BzrFn_TextEntryAppendCharOriginal)))
            {
                if (!g_LobbyNicknameInputHookFailureLogged)
                {
                    Log(L"[BZRNET] TextEntry AppendChar bytes mismatch at 0x%08X; nickname editing disabled\n",
                        static_cast<uint32_t>(kTextEntryAppendCharAddr));
                    g_LobbyNicknameInputHookFailureLogged = true;
                }
                return;
            }

            g_BzrFn_TextEntryAppendCharOriginal =
                reinterpret_cast<FnUiTextEntryAppendChar>(g_TextEntryAppendCharDetour.trampoline);
            g_LobbyNicknameInputHookInstalled =
                (g_BzrFn_TextEntryAppendCharOriginal != nullptr);
            if (g_LobbyNicknameInputHookInstalled)
                Log(L"[BZRNET] Installed TextEntry nickname input routing hook at 0x%08X\n",
                    static_cast<uint32_t>(kTextEntryAppendCharAddr));
        }

        // ---- Multiplayer create-screen "Map Layout" preview overflow fix ----
        //
        // cUI_Multiplayer_Create (ctor 0x00796880) builds the preview as a
        // 200x200 UI-unit image widget ("MapPreview", image ctor 0x007D1CC0),
        // but the first selection update rewrites the widget's design size to
        // the wire texture's pixel size (500x500), so the quad overflows the
        // "Map Layout" frame at every resolution. The quad geometry is built
        // only once (later texture changes just swap the Ogre material), so
        // the fix clamps the design size back to 200x200, re-runs the
        // engine's own layout pass, and rebuilds the quad using the same
        // beginUpdate/rebuild/end sequence the video-texture path uses
        // (0x7D3C92..0x7D3CEA). Driven from the screen's per-frame update
        // virtual (MultiplayerCreateVtable row, slot 13, live-verified as the
        // only per-frame slot), so only this screen ever dispatches the hook.
        // Both vtables are checked by RTTI name; the slot's stock target is
        // whatever the checked vtable holds at bind time.
        static uintptr_t g_MultiCreateUpdateVtblSlotAddr = 0;
        static uintptr_t g_MultiCreateUpdateFnAddr = 0;
        static uint32_t g_MultiMapComponentPtrAddr = 0;
        static uint32_t g_UiImageWidgetVftableAddr = 0;
        static uint32_t g_UiWidgetLayoutFnAddr = 0;
        static uint32_t g_UiImageRebuildGeometryFnAddr = 0;
        constexpr size_t kMultiCreateUpdateVtblIndex = 13;
        constexpr float kMultiMapPreviewDesignSize = 200.0f;

        using FnScreenUpdate = void(__thiscall*)(void*);
        using FnWidgetLayout = void(__thiscall*)(void*, float, float, float, float);
        using FnImageRebuildGeometry = void(__thiscall*)(void*);
        using FnManualObjectBeginUpdate = void(__thiscall*)(void*, uint32_t);
        using FnManualObjectEnd = void(__thiscall*)(void*);

        static FnScreenUpdate g_BzrFn_MultiCreateUpdateOriginal = nullptr;
        static bool g_MultiCreatePreviewHookInstalled = false;
        static bool g_MultiCreatePreviewHookFailureLogged = false;
        static bool g_MultiCreatePreviewClampLogged = false;

        static bool ShouldEnableMapPreviewFix()
        {
            static int s_cached = -1;
            if (s_cached < 0)
            {
                s_cached =
                    (EnvFlagEnabled("OPENSHIM_DISABLE_MAP_PREVIEW_FIX") ||
                     EnvFlagEnabled("BZR_DISABLE_MAP_PREVIEW_FIX")) ? 0 : 1;
            }
            return s_cached != 0;
        }

        static bool MultiCreatePreviewAddressesBound()
        {
            static const bool bound = [] {
                uint32_t screenVtable = 0;
                const HookEngine::EngineRow rows[] = {
                    { "MultiplayerCreateVtable", &screenVtable },
                    { "MultiplayerMapComponent", &g_MultiMapComponentPtrAddr },
                    { "UiPerfMainScreenOverlayVtable", &g_UiImageWidgetVftableAddr },
                    { "UiWidgetLayout", &g_UiWidgetLayoutFnAddr },
                    { "UiImageRebuildGeometry", &g_UiImageRebuildGeometryFnAddr },
                };
                if (!HookEngine::BindEngineRows("Map preview fix", rows))
                    return false;
                if (!VtableTypeNameMatches(screenVtable, ".?AVcUI_Multiplayer_Create@@") ||
                    !VtableTypeNameMatches(g_UiImageWidgetVftableAddr, ".?AVcUI_View@@"))
                {
                    Log(L"[MAPPREVIEW] vtable RTTI mismatch; map preview fix stands down\n");
                    return false;
                }
                g_MultiCreateUpdateVtblSlotAddr = screenVtable + kMultiCreateUpdateVtblIndex * sizeof(void*);
                g_MultiCreateUpdateFnAddr = *reinterpret_cast<const uintptr_t*>(g_MultiCreateUpdateVtblSlotAddr);
                return true;
            }();
            return bound;
        }

        static void ClampMultiCreateMapPreviewIfNeeded()
        {
            __try
            {
                uint8_t* component = *reinterpret_cast<uint8_t**>(g_MultiMapComponentPtrAddr);
                if (!component)
                    return;
                uint8_t* widget = *reinterpret_cast<uint8_t**>(component + 0x1C);
                if (!widget ||
                    *reinterpret_cast<uintptr_t*>(widget) != g_UiImageWidgetVftableAddr)
                    return;

                float* designW = reinterpret_cast<float*>(widget + 0xF4);
                float* designH = reinterpret_cast<float*>(widget + 0xF8);
                if (*designW == kMultiMapPreviewDesignSize &&
                    *designH == kMultiMapPreviewDesignSize)
                    return;

                if (!g_MultiCreatePreviewClampLogged)
                {
                    g_MultiCreatePreviewClampLogged = true;
                    Log(L"[MAPPREVIEW] clamping oversized map preview design %.0fx%.0f -> %.0fx%.0f\n",
                        static_cast<double>(*designW),
                        static_cast<double>(*designH),
                        static_cast<double>(kMultiMapPreviewDesignSize),
                        static_cast<double>(kMultiMapPreviewDesignSize));
                }

                *designW = kMultiMapPreviewDesignSize;
                *designH = kMultiMapPreviewDesignSize;
                const float designX = *reinterpret_cast<float*>(widget + 0xEC);
                const float designY = *reinterpret_cast<float*>(widget + 0xF0);
                reinterpret_cast<FnWidgetLayout>(g_UiWidgetLayoutFnAddr)(
                    widget,
                    designX,
                    designY,
                    kMultiMapPreviewDesignSize,
                    kMultiMapPreviewDesignSize);

                void* manualObject = *reinterpret_cast<void**>(widget + 0x120);
                if (manualObject)
                {
                    uintptr_t* vtbl = *reinterpret_cast<uintptr_t**>(manualObject);
                    reinterpret_cast<FnManualObjectBeginUpdate>(vtbl[0x118 / 4])(manualObject, 0);
                    reinterpret_cast<FnImageRebuildGeometry>(g_UiImageRebuildGeometryFnAddr)(widget);
                    reinterpret_cast<FnManualObjectEnd>(vtbl[0x16C / 4])(manualObject);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (!g_MultiCreatePreviewHookFailureLogged)
                {
                    g_MultiCreatePreviewHookFailureLogged = true;
                    Log(L"[MAPPREVIEW] clamp faulted code=0x%08X; leaving preview untouched\n",
                        static_cast<uint32_t>(GetExceptionCode()));
                }
            }
        }

        static void __fastcall MultiCreateUpdateHook(void* screen, void* /*unusedEdx*/)
        {
            if (g_BzrFn_MultiCreateUpdateOriginal)
                g_BzrFn_MultiCreateUpdateOriginal(screen);
            if (ShouldEnableMapPreviewFix())
                ClampMultiCreateMapPreviewIfNeeded();
        }

        void InstallMultiCreatePreviewFixIfPossible()
        {
            if (!ShouldEnableMapPreviewFix() || g_MultiCreatePreviewHookInstalled)
                return;
            if (!MultiCreatePreviewAddressesBound())
                return;

            __try
            {
                void* current = *reinterpret_cast<void**>(g_MultiCreateUpdateVtblSlotAddr);
                if (current == reinterpret_cast<void*>(MultiCreateUpdateHook))
                {
                    g_MultiCreatePreviewHookInstalled = true;
                    return;
                }
                if (current != reinterpret_cast<void*>(g_MultiCreateUpdateFnAddr))
                {
                    if (!g_MultiCreatePreviewHookFailureLogged)
                    {
                        Log(L"[MAPPREVIEW] update hook skipped: slot=0x%08X current=0x%08X expected=0x%08X\n",
                            static_cast<uint32_t>(g_MultiCreateUpdateVtblSlotAddr),
                            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)),
                            static_cast<uint32_t>(g_MultiCreateUpdateFnAddr));
                        g_MultiCreatePreviewHookFailureLogged = true;
                    }
                    return;
                }

                g_BzrFn_MultiCreateUpdateOriginal =
                    reinterpret_cast<FnScreenUpdate>(current);
                if (!WritePointerValue(
                        g_MultiCreateUpdateVtblSlotAddr,
                        reinterpret_cast<void*>(MultiCreateUpdateHook)))
                {
                    return;
                }
                g_MultiCreatePreviewHookInstalled = true;
                Log(L"[MAPPREVIEW] Installed multi-create map preview fix slot=0x%08X original=0x%08X\n",
                    static_cast<uint32_t>(g_MultiCreateUpdateVtblSlotAddr),
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (!g_MultiCreatePreviewHookFailureLogged)
                {
                    Log(L"[MAPPREVIEW] update hook install fault code=0x%08X\n",
                        static_cast<uint32_t>(GetExceptionCode()));
                    g_MultiCreatePreviewHookFailureLogged = true;
                }
            }
        }

        // ---- Lobby Player Status team column ([Network] LobbyShowTeams) ---
        //
        // Static analysis (GOG 2.2.301, Ghidra + dumpbin): the staging screen's
        // player list builds each row in FUN_007A8C60 into a stringstream
        // (ostream at [ebp-0xB0]): the name (std::string [ebp-0x28], cut to 21
        // chars), spaces until the measured stream text reaches 0.62 x list
        // width (loop 0x007A8F84..0x007A90F1 measures ss.str() each pass, so a
        // prefix keeps the vehicle column aligned), then the vehicle.
        //
        // Row site 0x007A8E43: `push ecx(ostream*); call 0x00574730; add esp,8`
        // (ostream* __cdecl(ostream*, const std::string*)). The cUser* is in
        // [ebp-0x78] here (read back at 0x007A8E59 for miniid +0x28 and team
        // +0x80). The thunk below is entered by that call: [esp] = return,
        // [esp+4] = ostream*, [esp+8] = name; ebp = FUN_007A8C60's frame. It
        // writes the team prefix through 0x004BC590 (ostream& __cdecl
        // <<(ostream&, const char*)) and tail-jumps to the stock writer with
        // the original stack untouched. eax/ecx/edx are dead across the
        // stock call (the caller reloads edx from [ebp-0x74] right after).
        //
        // Header site 0x0079821C in FUN_00796880: `call 0x0081CB40` (UiLocalize
        // "multi_common","player"), add esp,8, result pushed to the "Player"
        // label's SetText (vtbl+0x3C). Redirected to a wrapper that returns
        // "Team  " + the stock text. Both calls are retargeted rel32 only.
        using FnOstreamWriteCStr = void*(__cdecl*)(void* os, const char* text);
        using FnUiLocalize = const char*(__cdecl*)(const char* section, const char* key);

        static uint32_t g_LobbyRowNameWrite = 0;   // 0x00574730, thunk tail-jump
        static uint32_t g_LobbyOstreamWriteCStr = 0;
        static uint32_t g_LobbyUiLocalize = 0;
        static bool g_LobbyShowTeamsDone = false;

        static bool ShouldEnableLobbyShowTeams()
        {
            if (EnvFlagEnabled("OPENSHIM_DISABLE_LOBBY_SHOW_TEAMS") ||
                EnvFlagEnabled("BZR_DISABLE_LOBBY_SHOW_TEAMS"))
            {
                return false;
            }
            if (EnvFlagEnabled("OPENSHIM_ENABLE_LOBBY_SHOW_TEAMS") ||
                EnvFlagEnabled("BZR_ENABLE_LOBBY_SHOW_TEAMS"))
            {
                return true;
            }
            bool enabled = false;
            if (TryGetUserConfigBool(kUserConfigNetworkSection, "LobbyShowTeams", enabled))
                return enabled;
            return true;  // default on (display only); LobbyShowTeams = 0 turns it off
        }

        static int ReadLobbyUserTeam(const void* user)
        {
            __try
            {
                if (!user)
                    return 0;
                return *reinterpret_cast<const volatile int*>(static_cast<const uint8_t*>(user) + 0x80);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return 0;
        }

        // Cached at install: LobbyShowTeams=0 hides only the team numbers,
        // not the row hook itself (PollNetInfoGameLine and the OpenShim mark
        // ride on it) (#1443).
        static bool g_LobbyShowTeamsEnabled = true;

        static void __cdecl LobbyRowWriteTeamPrefix(void* os, const void* user)
        {
            PollNetInfoGameLine();
            char prefix[8];
            const char mark = LobbyOpenShimRowMark(user);
            if (g_LobbyShowTeamsEnabled)
            {
                FormatLobbyTeamPrefix(ReadLobbyUserTeam(user), prefix, sizeof(prefix));
                // OpenShim mark in the padding, after the widest team ("12").
                if (mark != ' ' && std::strlen(prefix) > 3)
                    prefix[3] = mark;
            }
            else if (LobbyOpenShimMarkersEnabled())
            {
                // Teams hidden, markers on: a two-char field (mark or space,
                // then a space) on every row so the names stay aligned.
                prefix[0] = mark;
                prefix[1] = ' ';
                prefix[2] = '\0';
            }
            else
            {
                // Teams hidden and no markers: the stock row, no prefix.
                return;
            }
            reinterpret_cast<FnOstreamWriteCStr>(static_cast<uintptr_t>(g_LobbyOstreamWriteCStr))(os, prefix);
        }

        __declspec(naked) static void LobbyRowNameWriteThunk()
        {
            __asm
            {
                mov eax, dword ptr [ebp - 0x78]   // cUser*
                push eax
                push dword ptr [esp + 8]          // ostream* (caller's [esp+4])
                call LobbyRowWriteTeamPrefix
                add esp, 8
                jmp dword ptr [g_LobbyRowNameWrite]
            }
        }

        static const char* __cdecl LobbyPlayerHeaderLocalize(const char* section, const char* key)
        {
            const char* stock =
                reinterpret_cast<FnUiLocalize>(static_cast<uintptr_t>(g_LobbyUiLocalize))(section, key);
            static std::string s_header;  // main thread (screen ctor); SetText copies
            s_header = ShimText("openshim_ui:lobby_team_header", "Team");
            s_header += "  ";
            s_header += stock ? stock : "";
            return s_header.c_str();
        }

        void InstallLobbyShowTeamsIfPossible()
        {
            if (g_LobbyShowTeamsDone)
                return;
            // Install the row hook either way (poll + markers); only the
            // team numbers and the header retitle are gated (#1443).
            g_LobbyShowTeamsEnabled = ShouldEnableLobbyShowTeams();
            // EngineAddress never waits and logs a miss once; a miss leaves
            // the stock list and is asked again on the next deferred retry
            // (SteamStub may not have settled the page yet).
            const uint32_t rowCall = HookEngine::EngineAddress("LobbyPlayerRowNameWriteCall");
            const uint32_t headerCall = HookEngine::EngineAddress("LobbyPlayerHeaderLocalizeCall");
            const uint32_t rowWrite = HookEngine::EngineAddress("OstreamWriteStdString");
            const uint32_t cstrWrite = HookEngine::EngineAddress("OstreamWriteCString");
            const uint32_t localize = HookEngine::EngineAddress("UiLocalize");
            if (!rowCall || !headerCall || !rowWrite || !cstrWrite || !localize)
                return;
            g_LobbyShowTeamsDone = true;
            g_LobbyRowNameWrite = rowWrite;
            g_LobbyOstreamWriteCStr = cstrWrite;
            g_LobbyUiLocalize = localize;
            if (!RedirectCallTarget(rowCall, rowWrite, reinterpret_cast<uintptr_t>(&LobbyRowNameWriteThunk)))
            {
                Log(L"[LOBBY] Team column: row call at 0x%08X no longer targets 0x%08X; stock list kept\n",
                    rowCall, rowWrite);
                return;
            }
            const bool header = g_LobbyShowTeamsEnabled &&
                RedirectCallTarget(headerCall, localize, reinterpret_cast<uintptr_t>(&LobbyPlayerHeaderLocalize));
            Log(L"[LOBBY] Installed Player Status row hook (team numbers %hs, row 0x%08X, header 0x%08X %hs)\n",
                g_LobbyShowTeamsEnabled ? "on" : "off", rowCall, headerCall, header ? "retitled" : "unchanged");
        }

        // ---- Staging-lobby chat commands ----------------------------------
        //
        // Static analysis (GOG exe): the staging screen's chat Enter handler
        // (FUN_00795F50 -> 0x00796000) calls FUN_00745FA0 with ecx = the
        // screen's lobby (screen +0x1BC) and [esp+4] = const std::string* text,
        // and it returns with ret 4; neither caller (0x0079603A, room browser
        // 0x0079DD2A) reads eax. Stock only special-cases a '~' prefix, then
        // broadcasts through FUN_007458A0, so a typed /help left as plain chat:
        // the in-game command hook (0x0062480B) never runs on this screen.
        //
        // Entry contract at 0x00745FA0: ecx = this, [esp] = return address,
        // [esp+4] = const std::string*. The detour steals exactly the first
        // three whole instructions (push ebp; mov ebp,esp; push -1 = 5 bytes);
        // it is the function entry, so nothing branches into that range.
        //
        // Feedback: the staging chat box (chatText, screen +0x1C0, ctor
        // 0x007CE140) draws the deque<std::string> at GetBzrNetLobby() +0x0C
        // (reader 0x007CE580). HelpUi feeds a different deque (0x0260B994,
        // read only by the 0x0094557C screen), so lines are also added with
        // the stock local-line call CNetGameLobby 0x00745770 (push to +0x0C,
        // cap 1000, then 0x007476A0, which refreshes the staging screen).
        using FnStagingChatSend = void(__thiscall*)(void* lobby, const BzrString* text);
        using FnLobbyAddLocalChatLine = void(__thiscall*)(void* lobby, const BzrString* line);

        static InlineDetour32 g_StagingChatSendDetour = {};
        static FnStagingChatSend g_StagingChatSendOriginal = nullptr;
        static bool g_StagingChatHookInstalled = false;
        static bool g_StagingChatHookGaveUp = false;
        static long g_LobbyChatEchoDepth = 0;  // UI thread only

        static bool CopyChatText(const BzrString* text, char* out, size_t capacity)
        {
            out[0] = '\0';
            __try
            {
                if (!text)
                    return false;
                const char* data = BzrStringData(text);
                const size_t n = text->size < capacity - 1 ? text->size : capacity - 1;
                std::memcpy(out, data, n);
                out[n] = '\0';
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                out[0] = '\0';
            }
            return false;
        }

        static void __fastcall StagingChatSendHook(void* lobby, void* /*edx*/, const BzrString* text)
        {
            // 0x00745FA0 is also the room browser's send path (0x0079DD2A).
            // Act only while the staging screen exists; elsewhere the player
            // list global is stale and there is no staging chat to echo into.
            char line[512];
            if (LobbyStagingScreenLive() && CopyChatText(text, line, sizeof(line)) &&
                IsStagingChatCommand(line))
            {
                uint16_t selected = 0;
                ReadLobbySelectedMiniId(selected);
                Log(L"[LOBBY] Staging chat command \"%hs\" selected=%u\n", line, selected);
                bool handled = false;
                {
                    LobbyChatEchoScope echo;
                    handled = HandleCommandHelpBan(selected, line);
                }
                if (handled)
                    return;  // swallowed: not sent as chat
            }
            g_StagingChatSendOriginal(lobby, text);
        }

        void InstallStagingChatCommandHookIfPossible()
        {
            if (g_StagingChatHookInstalled || g_StagingChatHookGaveUp)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_STAGING_CHAT_COMMANDS"))
            {
                g_StagingChatHookGaveUp = true;
                Log(L"[LOBBY] Staging chat commands disabled by OPENSHIM_DISABLE_STAGING_CHAT_COMMANDS\n");
                return;
            }
            // The row's guard checks these bytes and more; asked again on a
            // later retry while it is unbound (SteamStub may not have settled).
            const uintptr_t target = HookEngine::EngineAddress("StagingChatSend");
            if (target == 0)
                return;
            static constexpr uint8_t kExpectedBytes[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
            if (!InstallInlineDetour32(
                    g_StagingChatSendDetour,
                    target,
                    reinterpret_cast<void*>(StagingChatSendHook),
                    sizeof(kExpectedBytes),
                    kExpectedBytes,
                    sizeof(kExpectedBytes),
                    PublishTrampolineSlot(g_StagingChatSendOriginal)))
            {
                g_StagingChatHookGaveUp = true;
                Log(L"[LOBBY] Staging chat send bytes mismatch at 0x%08X; staging chat commands off\n",
                    static_cast<uint32_t>(target));
                return;
            }
            g_StagingChatHookInstalled = g_StagingChatSendOriginal != nullptr;
            if (g_StagingChatHookInstalled)
                Log(L"[LOBBY] Installed staging chat command hook at 0x%08X\n", static_cast<uint32_t>(target));
        }

        static bool CallAddLocalChatLine(uintptr_t addLine, uintptr_t lobbyGlobal, const BzrString* line)
        {
            __try
            {
                void* const lobby = *reinterpret_cast<void* const*>(lobbyGlobal);
                if (!lobby)
                    return false;
                reinterpret_cast<FnLobbyAddLocalChatLine>(addLine)(lobby, line);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return false;
        }
    }

    void BeginLobbyChatEcho()
    {
        ++Hooks::g_LobbyChatEchoDepth;
    }

    void EndLobbyChatEcho()
    {
        if (Hooks::g_LobbyChatEchoDepth > 0)
            --Hooks::g_LobbyChatEchoDepth;
    }

    bool LobbyChatEchoLine(const char* line)
    {
        if (Hooks::g_LobbyChatEchoDepth <= 0 || !line || !*line)
            return false;
        if (!g_BzrPtr_94555C || !*g_BzrPtr_94555C)
            return false;  // staging screen not live
        // BzrNetGetLobby: push ebp; mov ebp,esp; mov eax,[lobby] -- operand at +4.
        const uintptr_t getLobby = HookEngine::EngineAddress("BzrNetGetLobby");
        const uintptr_t addLine = HookEngine::EngineAddress("NetGameLobbyAddLocalChatLine");
        if (!getLobby || !addLine)
            return false;
        const uintptr_t lobbyGlobal = *reinterpret_cast<const uint32_t*>(getLobby + 4);
        BzrString text;
        BzrStringInitEmpty(&text);
        BzrStringAssign(&text, line, std::strlen(line));
        const bool ok = Hooks::CallAddLocalChatLine(addLine, lobbyGlobal, &text);
        BzrStringFree(&text);
        return ok;
    }
}
