// campaign_reset.cpp
// BZR Open Shim - RESET PROGRESS for the stock campaigns (issue #1061,
// Docs/CAMPAIGN_RESET.md).
//
// A finished stock campaign keeps its screen on the last mission, and the
// earlier missions are reachable only through the Archive, which plays them
// without the briefing screen and narration. A RESET PROGRESS button at the
// bottom centre of the five stock campaign screens (Stars and Stripes, Red
// Brigade, Training, Black Dogs, Red Odyssey) opens a confirmation screen with
// Restart campaign (mission 1, Archive kept), Erase progress (mission 1, empty
// Archive) and Cancel. Confirming rewrites that campaign's record in the
// game's own progress table, saves cpProgress.def through the game's own
// writer, and goes Back: the shell rebuilds the campaign screen, which now
// shows mission 1 with its briefing and narration.
//
// Engine (GOG 2.2.301, rows in scripts/patches.json):
//   CampaignProgressEntry 0x0048A3B0  thiscall(map, const std::string* key),
//       RET 4: the progress map's operator[] (inserts a zeroed record when
//       the key is new), returns &{int current; int furthest} (node + 0x18).
//       Stock calls it as push key / mov ecx, 0x0094FFD8 (0x00489A2F).
//   CampaignProgressSave  0x00487F30  cdecl void(): clamps every record to
//       its campaign's mission count (0x004879F0), then writes "current" and
//       "furthest" for every campaign to cpProgress.def. The stock progression
//       path FUN_004897D0 ends with this call (0x00489B53).
//   CampaignProgressMap   0x0094FFD8  data; checked against the operand of
//       the save's own "mov ecx, imm32" at 0x00487F7C.
//   CampaignKey*          the std::string keys the factory passes to
//       cUI_Mission for ids 0x07/0x08/0x09/0x21/0x22; checked by reading
//       their text ("usa", ...) before every use.
// cUI_Mission (vtable 0x0089E2A8) builds Middle_Overlay as a direct child;
// its stock buttons are Back (top left), Options (bottom left), Launch (top
// right), Archive (bottom right, only once a mission is unlocked) and
// MainMenu (369x68 top centre). The bottom centre is free: the Mission text
// block ends at y 956 and the Planet block at y 900 (ctor 0x0078F030).

#include <Windows.h>
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "campaign_reset_policy.h"
#include "hook_engine.h"
#include "openshim_l10n_text.h"
#include "patcher.h"
#include "shell_screens.h"
#include "ui_decor.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

using BZROpenShim::L10n::ShimText;
using BZROpenShim::L10n::ShimFormat;

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Shell = ShellScreens;
            namespace Policy = CampaignResetPolicy;

            constexpr char kMissionRtti[] = ".?AVcUI_Mission@@";

            // cUI_View child vector and name (briefing_pages.cpp uses the same).
            constexpr size_t kUiChildBeginOffset = 0x12C;
            constexpr size_t kUiChildEndOffset = 0x130;
            constexpr size_t kUiNameOffset = 0x20;
            constexpr size_t kUiNameMax = 0xC8;

            // The save's "mov ecx, 0x0094FFD8" (B9 D8 FF 94 00) at 0x00487F7C.
            constexpr uint32_t kSaveMapOperandOffset = 0x4D;
            constexpr size_t kMaxKeyChars = 32;

            // ---- RESET PROGRESS button position: MOVE IT HERE ----
            // Bottom centre of the campaign screen's Middle_Overlay, the stock
            // to-main-menu skin at its own 369x68. It mirrors the stock MainMenu
            // button (369x68, top centre) and sits between Options (x 0..342)
            // and Archive (x 1098..1440), below the Mission text (ends y 956).
            const Shell::Rect kResetButtonRect{ 535.5f, 1012.0f, 369.0f, 68.0f };

            // ---- confirmation screen (1440x1080 design space) ----
            const Shell::Rect kTitleRect{ 470.0f, 132.0f, 500.0f, 56.0f };
            const Shell::Rect kFrameRect{ 320.0f, 250.0f, 800.0f, 620.0f };
            const Shell::Rect kCampaignRect{ 360.0f, 290.0f, 720.0f, 36.0f };
            const Shell::Rect kMissionRect{ 360.0f, 330.0f, 720.0f, 36.0f };
            const Shell::Rect kRestartRect{ 535.5f, 420.0f, 369.0f, 68.0f };
            const Shell::Rect kRestartNoteRect{ 360.0f, 492.0f, 720.0f, 32.0f };
            const Shell::Rect kEraseRect{ 535.5f, 560.0f, 369.0f, 68.0f };
            const Shell::Rect kEraseNoteRect{ 360.0f, 632.0f, 720.0f, 32.0f };
            const Shell::Rect kCancelRect{ 535.5f, 700.0f, 369.0f, 68.0f };
            const Shell::Rect kStatusRect{ 360.0f, 800.0f, 720.0f, 32.0f };
            const Shell::Rect kBackRect{ 0.0f, 0.0f, 342.0f, 77.0f };
            constexpr float kBackTextOffset = 28.0f;

            using FnProgressEntry = int32_t*(__thiscall*)(void* map, const void* key);
            using FnProgressSave = void(__cdecl*)();

            struct KeyRow
            {
                uint32_t screenId;
                const char* row;
                uint32_t address;
            };
            KeyRow g_Keys[] = {
                { 0x07, "CampaignKeyUsa", 0 },
                { 0x08, "CampaignKeyUssr", 0 },
                { 0x09, "CampaignKeyTraining", 0 },
                { 0x21, "CampaignKeyBlackDogs", 0 },
                { 0x22, "CampaignKeyChinese", 0 },
            };

            uint32_t g_EntryAddr = 0;
            uint32_t g_SaveAddr = 0;
            uint32_t g_MapAddr = 0;
            bool g_Active = false;
            bool g_GaveUp = false;

            // Set when the campaign screen gets its button; read by the click
            // and by the confirmation screen it opens.
            void* g_MissionScreen = nullptr;
            const Policy::StockCampaign* g_Campaign = nullptr;
            void* g_StatusLabel = nullptr;

            bool ShouldEnable()
            {
                return !EnvFlagEnabled("OPENSHIM_DISABLE_CAMPAIGN_RESET");
            }

            bool ReadPointerSeh(const void* object, size_t offset, void*& out)
            {
                out = nullptr;
                __try
                {
                    out = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(object) + offset);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool NameEqualsSeh(void* widget, const char* name)
            {
                __try
                {
                    return strncmp(static_cast<const char*>(widget) + kUiNameOffset, name, kUiNameMax) == 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void* FindChildSeh(void* parent, const char* name)
            {
                __try
                {
                    auto* bytes = static_cast<uint8_t*>(parent);
                    void** begin = *reinterpret_cast<void***>(bytes + kUiChildBeginOffset);
                    void** end = *reinterpret_cast<void***>(bytes + kUiChildEndOffset);
                    if (!begin || !end || end < begin || end - begin > 1024)
                        return nullptr;
                    for (void** it = begin; it != end; ++it)
                        if (*it && NameEqualsSeh(*it, name))
                            return *it;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                return nullptr;
            }

            // Copies an engine std::string's text; false for an implausible header.
            bool ReadEngineStringSeh(uint32_t address, char* out, size_t outSize)
            {
                out[0] = '\0';
                __try
                {
                    const auto* bytes = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(address));
                    const uint32_t size = *reinterpret_cast<const uint32_t*>(bytes + Policy::kEngineStringSizeOffset);
                    const uint32_t capacity =
                        *reinterpret_cast<const uint32_t*>(bytes + Policy::kEngineStringCapacityOffset);
                    if (!Policy::EngineStringHeaderPlausible(size, capacity, outSize - 1))
                        return false;
                    const char* text = Policy::EngineStringIsInline(capacity)
                                           ? reinterpret_cast<const char*>(bytes)
                                           : *reinterpret_cast<const char* const*>(bytes);
                    memcpy(out, text, size);
                    out[size] = '\0';
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    out[0] = '\0';
                    return false;
                }
            }

            // The key global for a stock campaign, after checking it still
            // holds that campaign's text. 0 when it does not.
            uint32_t VerifiedKeyAddress(const Policy::StockCampaign& campaign)
            {
                for (const KeyRow& row : g_Keys)
                {
                    if (row.screenId != campaign.screenId || !row.address)
                        continue;
                    char text[kMaxKeyChars + 1] = {};
                    if (ReadEngineStringSeh(row.address, text, sizeof(text)) &&
                        Policy::KeyEquals(campaign, text, strlen(text)))
                        return row.address;
                    Log(L"[CAMPRESET] %hs no longer reads \"%hs\"; no reset for this campaign\n", row.row,
                        campaign.key);
                    return 0;
                }
                return 0;
            }

            bool ReadProgressSeh(uint32_t key, Policy::Progress& out)
            {
                __try
                {
                    int32_t* record = reinterpret_cast<FnProgressEntry>(static_cast<uintptr_t>(g_EntryAddr))(
                        reinterpret_cast<void*>(static_cast<uintptr_t>(g_MapAddr)),
                        reinterpret_cast<const void*>(static_cast<uintptr_t>(key)));
                    if (!record)
                        return false;
                    out.current = record[0];
                    out.furthest = record[1];
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool WriteAndSaveSeh(uint32_t key, const Policy::Progress& value, DWORD& faultCode)
            {
                faultCode = 0;
                __try
                {
                    int32_t* record = reinterpret_cast<FnProgressEntry>(static_cast<uintptr_t>(g_EntryAddr))(
                        reinterpret_cast<void*>(static_cast<uintptr_t>(g_MapAddr)),
                        reinterpret_cast<const void*>(static_cast<uintptr_t>(key)));
                    if (!record)
                        return false;
                    record[0] = value.current;
                    record[1] = value.furthest;
                    reinterpret_cast<FnProgressSave>(static_cast<uintptr_t>(g_SaveAddr))();
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    faultCode = GetExceptionCode();
                    return false;
                }
            }

            bool CurrentProgress(const Policy::StockCampaign& campaign, uint32_t& key, Policy::Progress& progress)
            {
                key = VerifiedKeyAddress(campaign);
                progress = { 0, 0 };
                return key && ReadProgressSeh(key, progress) && Policy::IsSane(progress);
            }

            const char* CampaignName(const Policy::StockCampaign& campaign)
            {
                // One literal call per campaign so the localization sync finds them.
                switch (campaign.screenId)
                {
                case 0x07: return ShimText("openshim_ui:campaign_reset_name_usa", "Stars and Stripes");
                case 0x08: return ShimText("openshim_ui:campaign_reset_name_ussr", "Red Brigade");
                case 0x09: return ShimText("openshim_ui:campaign_reset_name_training", "Training");
                case 0x21: return ShimText("openshim_ui:campaign_reset_name_blackdogs", "Black Dogs");
                case 0x22: return ShimText("openshim_ui:campaign_reset_name_chinese", "Red Odyssey");
                default: return campaign.nameEnglish;
                }
            }

            // ---- confirmation screen ----

            void Apply(Policy::Mode mode)
            {
                void* screen = Shell::LiveScreen(Shell::kCampaignResetScreenId);
                if (!screen || !g_Campaign)
                    return;
                const Policy::StockCampaign& campaign = *g_Campaign;
                uint32_t key = 0;
                Policy::Progress before{};
                if (!CurrentProgress(campaign, key, before))
                {
                    Shell::SetLabelText(g_StatusLabel, ShimText("openshim_ui:campaign_reset_failed", "Could not reset; see openshim.log ([CAMPRESET])."));
                    return;
                }
                const Policy::Progress after = Policy::Apply(before, mode);
                DWORD fault = 0;
                if (!WriteAndSaveSeh(key, after, fault))
                {
                    Log(L"[CAMPRESET] %hs: write or save failed (fault 0x%08X)\n", campaign.key, fault);
                    Shell::SetLabelText(g_StatusLabel, ShimText("openshim_ui:campaign_reset_failed", "Could not reset; see openshim.log ([CAMPRESET])."));
                    return;
                }
                Log(L"[CAMPRESET] %hs %hs: current %d -> %d, furthest %d -> %d; cpProgress.def saved\n", campaign.key,
                    mode == Policy::Mode::Restart ? "restart" : "erase", before.current, after.current,
                    before.furthest, after.furthest);
                // Back pops to the campaign screen; the factory rebuilds it from
                // the table, so it opens on mission 1.
                if (!Shell::Back(screen))
                    Log(L"[CAMPRESET] could not go back to the campaign screen\n");
            }

            void __cdecl OnRestartClicked()
            {
                Apply(Policy::Mode::Restart);
            }

            void __cdecl OnEraseClicked()
            {
                Apply(Policy::Mode::Erase);
            }

            void __cdecl OnCancelClicked()
            {
                Shell::Back(Shell::LiveScreen(Shell::kCampaignResetScreenId));
            }

            // Returns the container that should own the controls inside
            // kFrameRect. `cUI_View` dispatches mouse events to its children
            // in insertion order before checking its own bounds, so an active
            // sibling plate added ahead of the buttons swallows every click
            // inside kFrameRect. Parenting the buttons and labels under the
            // plate lets them render on top of it and receive input first.
            void* BuildFrame(void* panel)
            {
                if (!Shell::IsTextureDeployed("uiplate.png"))
                    return panel;
                void* plate = Shell::AddPanel(panel, panel, "OpenShimCampaignReset_Plate", kFrameRect, "uiplate.png",
                                              Shell::kControlFlags);
                if (!plate)
                    return panel;
                if (Shell::IsTextureDeployed("uiline.png"))
                {
                    UiDecorPanelDesc desc;
                    desc.rect = { kFrameRect.x, kFrameRect.y, kFrameRect.w, kFrameRect.h };
                    UiDecorPiece pieces[kUiDecorMaxPanelPieces] = {};
                    const size_t count = BuildUiDecorPanel(desc, pieces, kUiDecorMaxPanelPieces);
                    char name[64] = {};
                    for (size_t i = 0; i < count; ++i)
                    {
                        _snprintf_s(name, _TRUNCATE, "OpenShimCampaignReset_Border%zu", i);
                        Shell::AddPanel(plate, panel, name,
                                        { pieces[i].rect.x, pieces[i].rect.y, pieces[i].rect.width, pieces[i].rect.height },
                                        pieces[i].texture, Shell::kControlFlags);
                    }
                }
                return plate;
            }

            bool BuildResetScreen(void* screen)
            {
                g_StatusLabel = nullptr;
                void* panel = Shell::AddPanel(screen, nullptr, "OpenShimCampaignReset_Overlay",
                                              { 0.0f, 0.0f, 1440.0f, 1080.0f }, nullptr);
                if (!panel)
                    return false;
                const bool back = Shell::AddButton(panel, nullptr, "OpenShimCampaignReset_Back", kBackRect,
                                                   ShimText("openshim_ui:back", "Back"), Shell::kSkinTopCorner, 1.0f,
                                                   kBackTextOffset, &OnCancelClicked) != nullptr;
                void* content = BuildFrame(panel);
                Shell::AddLabel(panel, panel, "OpenShimCampaignReset_Title", kTitleRect,
                                ShimText("openshim_ui:campaign_reset_title", "RESET PROGRESS"), Shell::kTitleLabelFlags);
                g_StatusLabel = Shell::AddLabel(content, panel, "OpenShimCampaignReset_Status", kStatusRect, "");

                uint32_t key = 0;
                Policy::Progress progress{};
                if (!g_Campaign || !CurrentProgress(*g_Campaign, key, progress))
                {
                    // Nothing to confirm: say so and offer only the way back.
                    Shell::SetLabelText(g_StatusLabel, ShimText("openshim_ui:campaign_reset_failed", "Could not reset; see openshim.log ([CAMPRESET])."));
                    Log(L"[CAMPRESET] confirmation screen opened without a readable campaign\n");
                    Shell::AddButton(content, panel, "OpenShimCampaignReset_Cancel", kCancelRect,
                                     ShimText("openshim_ui:campaign_reset_cancel", "CANCEL"), Shell::kSkinToMainMenu,
                                     1.0f, 0.0f, &OnCancelClicked);
                    return back;
                }

                Shell::AddLabel(content, panel, "OpenShimCampaignReset_Campaign", kCampaignRect,
                                ShimFormat("openshim_ui:campaign_reset_campaign", "Campaign: %s", CampaignName(*g_Campaign)).c_str());
                Shell::AddLabel(content, panel, "OpenShimCampaignReset_Mission", kMissionRect,
                                ShimFormat("openshim_ui:campaign_reset_mission", "The campaign screen is on mission %s.", std::to_string(progress.current + 1)).c_str());

                // Only the choices that change something are built (a widget
                // cannot be hidden reliably once built; bans_screen.cpp).
                if (Policy::CanRestart(progress))
                {
                    Shell::AddButton(content, panel, "OpenShimCampaignReset_Restart", kRestartRect,
                                     ShimText("openshim_ui:campaign_reset_restart", "RESTART CAMPAIGN"),
                                     Shell::kSkinToMainMenu, 1.0f, 0.0f, &OnRestartClicked);
                    Shell::AddLabel(content, panel, "OpenShimCampaignReset_RestartNote", kRestartNoteRect,
                                    ShimText("openshim_ui:campaign_reset_restart_note", "Mission 1 with briefing and narration. The Archive is kept."));
                }
                Shell::AddButton(content, panel, "OpenShimCampaignReset_Erase", kEraseRect,
                                 ShimText("openshim_ui:campaign_reset_erase", "ERASE PROGRESS"), Shell::kSkinToMainMenu,
                                 1.0f, 0.0f, &OnEraseClicked);
                Shell::AddLabel(content, panel, "OpenShimCampaignReset_EraseNote", kEraseNoteRect,
                                ShimText("openshim_ui:campaign_reset_erase_note", "Mission 1 and an empty Archive, as on a new profile."));
                Shell::AddButton(content, panel, "OpenShimCampaignReset_Cancel", kCancelRect,
                                 ShimText("openshim_ui:campaign_reset_cancel", "CANCEL"), Shell::kSkinToMainMenu, 1.0f,
                                 0.0f, &OnCancelClicked);
                Log(L"[CAMPRESET] confirmation for %hs (current %d, furthest %d)\n", g_Campaign->key,
                    progress.current, progress.furthest);
                return back;
            }

            void OnResetScreenClosed(void*)
            {
                g_StatusLabel = nullptr;
            }

            // ---- the button on the stock campaign screen ----

            void __cdecl OnResetButtonClicked()
            {
                if (!g_MissionScreen || !Shell::RequestScreen(g_MissionScreen, Shell::kCampaignResetScreenId))
                    Log(L"[CAMPRESET] could not open the confirmation screen\n");
            }

            void OnCampaignScreenBuilt(void* screen, uint32_t screenId)
            {
                if (!g_Active || !screen || !ShouldEnable())
                    return;
                const Policy::StockCampaign* campaign = Policy::FindByScreenId(screenId);
                if (!campaign)
                    return;
                void* vtable = nullptr;
                if (!ReadPointerSeh(screen, 0, vtable) ||
                    !VtableTypeNameMatches(reinterpret_cast<uintptr_t>(vtable), kMissionRtti))
                {
                    Log(L"[CAMPRESET] stock screen 0x%X is not cUI_Mission; no button\n", screenId);
                    return;
                }
                uint32_t key = 0;
                Policy::Progress progress{};
                if (!CurrentProgress(*campaign, key, progress))
                {
                    Log(L"[CAMPRESET] %hs progress unreadable; no button\n", campaign->key);
                    return;
                }
                if (!Policy::HasProgress(progress))
                    return;  // a fresh campaign has nothing to reset
                void* middle = FindChildSeh(screen, "Middle_Overlay");
                if (!middle)
                {
                    Log(L"[CAMPRESET] campaign screen 0x%X has no Middle_Overlay; no button\n", screenId);
                    return;
                }
                g_MissionScreen = screen;
                g_Campaign = campaign;
                if (!Shell::AddButton(middle, middle, "OpenShimCampaignReset_Button", kResetButtonRect,
                                      ShimText("openshim_ui:campaign_reset_button", "RESET PROGRESS"),
                                      Shell::kSkinToMainMenu, 1.0f, 0.0f, &OnResetButtonClicked))
                {
                    Log(L"[CAMPRESET] RESET PROGRESS button not built\n");
                    return;
                }
                Log(L"[CAMPRESET] RESET PROGRESS added to %hs (current %d, furthest %d)\n", campaign->key,
                    progress.current, progress.furthest);
            }

            template <uint32_t Id>
            void OnStockCampaignBuilt(void* screen)
            {
                OnCampaignScreenBuilt(screen, Id);
            }

            bool MapOperandMatchesSeh()
            {
                __try
                {
                    const auto* site = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(g_SaveAddr + kSaveMapOperandOffset - 1));
                    return site[0] == 0xB9 && *reinterpret_cast<const uint32_t*>(site + 1) == g_MapAddr;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }
        }

        void InstallCampaignResetIfPossible()
        {
            if (g_Active || g_GaveUp)
                return;
            // Shared UI bindings resolve later on some launches; ask again.
            if (!g_BzrFn_ButtonCtor || !g_BzrFn_LabelCtor || !g_BzrFn_OverlayCtor || !g_BzrFn_AddChild ||
                !g_BzrFn_UiSetActive || !g_BzrFn_SetOnClick || !g_BzrFn_SetTextureOff || !g_BzrFn_SetTextureOver ||
                !g_BzrFn_SetTextureOn || !g_BzrFn_SetButtonLabel)
                return;

            g_GaveUp = true;  // every early return below is final
            const HookEngine::EngineRow rows[] = {
                { "CampaignProgressEntry", &g_EntryAddr },
                { "CampaignProgressSave", &g_SaveAddr },
                { "CampaignProgressMap", &g_MapAddr },
                { g_Keys[0].row, &g_Keys[0].address },
                { g_Keys[1].row, &g_Keys[1].address },
                { g_Keys[2].row, &g_Keys[2].address },
                { g_Keys[3].row, &g_Keys[3].address },
                { g_Keys[4].row, &g_Keys[4].address },
            };
            if (!HookEngine::BindEngineRows("Campaign reset", rows))
                return;
            if (!MapOperandMatchesSeh())
            {
                Log(L"[CAMPRESET] progress map row does not match the save's operand; off\n");
                return;
            }
            if (!Shell::RegisterScreen({ Shell::kCampaignResetScreenId, "Reset Progress", &BuildResetScreen,
                                         &OnResetScreenClosed }))
            {
                Log(L"[CAMPRESET] shell screens unavailable; off\n");
                return;
            }
            g_Active = true;
            const bool observed = Shell::ObserveStockScreen(0x07, &OnStockCampaignBuilt<0x07>) &&
                                  Shell::ObserveStockScreen(0x08, &OnStockCampaignBuilt<0x08>) &&
                                  Shell::ObserveStockScreen(0x09, &OnStockCampaignBuilt<0x09>) &&
                                  Shell::ObserveStockScreen(0x21, &OnStockCampaignBuilt<0x21>) &&
                                  Shell::ObserveStockScreen(0x22, &OnStockCampaignBuilt<0x22>);
            if (!observed)
            {
                // Observers already added stay harmless: g_Active gates them.
                g_Active = false;
                Log(L"[CAMPRESET] stock screen observers unavailable; off\n");
                return;
            }
            g_GaveUp = false;
            Log(L"[CAMPRESET] installed (stock campaign screens, shell screen 0x%X)\n", Shell::kCampaignResetScreenId);
        }

        uint32_t CampaignResetStressScreen(const char*& why)
        {
            why = nullptr;
            if (!g_Active || !ShouldEnable())
            {
                why = "campaign reset is not installed";
                return 0;
            }
            for (const KeyRow& row : g_Keys)
            {
                const Policy::StockCampaign* campaign = Policy::FindByScreenId(row.screenId);
                uint32_t key = 0;
                Policy::Progress progress{};
                if (campaign && CurrentProgress(*campaign, key, progress) && Policy::HasProgress(progress))
                    return row.screenId;
            }
            why = "no stock campaign has progress to reset";
            return 0;
        }
    }
}
