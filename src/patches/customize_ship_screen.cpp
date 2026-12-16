// customize_ship_screen.cpp
// BZR Open Shim - Customize Ship screen (Docs/SP_PLAYER_PAINT.md):
// Opened from OpenShim Options > Video > Effects > Paint.
// Left: side tabs (NSDF, CCA, Black Dogs, CRA) + paged ship & pilot list.
// Middle: large spinning 3D preview (VehiclePreview) with live paint.
// Right: Finish (Stock, Solid, Digital, Woodland, Splinter, Tiger Stripe),
// Color palette, and Apply To (All Ships / This Ship Only).
// Every choice saves immediately to openshim.ini and triggers
// SpPlayerPaint::RequestReload() so a running mission updates at once.

#include "customize_ship_screen.h"

#include "bzr_hooks_internal.h"
#include "openshim_l10n_text.h"
#include "shell_screens.h"
#include "shim_log.h"
#include "sp_player_paint.h"
#include "sp_player_paint_policy.h"
#include "ui_decor.h"
#include "vehicle_preview.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using BZROpenShim::L10n::ShimText;

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Paint = SpPlayerPaint;
            namespace Shell = ShellScreens;
            namespace Preview = VehiclePreview;

            constexpr const char* kPanelTexture = "osh_database_center.png";
            constexpr const char* kHighlightTexture = "osh_preview_white.png";
            constexpr uint32_t kHighlightColour = 0xFF005400;
            constexpr uint32_t kScopeHighlightColour = 0xFF006400;

            const Shell::ButtonSkin kToolSkin{ nullptr, "osh_tool_hv.png", "osh_tool_ck.png" };
            const Shell::ButtonSkin kStockBtnSkin{ "button_off.tga", "button_over.tga", "button_on.tga" };

            // ---- Layout (1440x1080 design space, inside osh_database_center.png) ----
            const Shell::Rect kTitleRect{ 470.0f, 132.0f, 500.0f, 56.0f };
            const Shell::Rect kBackRect{ 0.0f, 0.0f, 342.0f, 77.0f };
            constexpr float kBackTextOffset = 28.0f;

            constexpr size_t kSideCount = static_cast<size_t>(Paint::ShipSide::Count);
            constexpr float kTabX = 228.0f, kTabY = 236.0f, kTabW = 132.0f, kTabH = 40.0f, kTabPitch = 142.0f;

            constexpr size_t kRowsPerPage = 14;
            constexpr float kRowX = 244.0f, kRowY = 300.0f, kRowW = 368.0f, kRowH = 36.0f, kRowPitch = 40.0f;
            const Shell::Rect kListPrevRect{ 244.0f, 872.0f, 110.0f, 36.0f };
            const Shell::Rect kListNextRect{ 518.0f, 872.0f, 110.0f, 36.0f };
            const Shell::Rect kListPageRect{ 358.0f, 872.0f, 156.0f, 36.0f };

            // Right box (x=644..1212, y=288..916)
            const Shell::Rect kDetailTitleRect{ 660.0f, 292.0f, 536.0f, 36.0f };
            const Shell::Rect kPreviewRect{ 656.0f, 338.0f, 320.0f, 320.0f };

            const Shell::Rect kFinishHeadingRect{ 988.0f, 338.0f, 208.0f, 28.0f };
            constexpr size_t kFinishCount = Paint::kFinishCount;
            constexpr float kFinishX = 988.0f, kFinishY = 372.0f, kFinishW = 208.0f, kFinishH = 38.0f, kFinishPitch = 44.0f;

            const Shell::Rect kColorHeadingRect{ 660.0f, 668.0f, 536.0f, 26.0f };
            constexpr size_t kMaxColors = Paint::kSolidColorCount; // 8 (4x2 grid)
            constexpr float kColorX = 660.0f, kColorY = 698.0f, kColorW = 128.0f, kColorH = 34.0f;
            constexpr float kColorDx = 136.0f, kColorDy = 40.0f;

            const Shell::Rect kApplyLabelRect{ 660.0f, 790.0f, 132.0f, 36.0f };
            const Shell::Rect kApplyAllRect{ 796.0f, 790.0f, 188.0f, 36.0f };
            const Shell::Rect kApplyOneRect{ 996.0f, 790.0f, 200.0f, 36.0f };

            const Shell::Rect kStatusRect{ 660.0f, 844.0f, 536.0f, 64.0f };

            struct Widgets
            {
                void* tabQuad = nullptr;
                void* rowQuad = nullptr;
                void* finishQuad = nullptr;
                void* colorQuad = nullptr;
                void* scopeQuad = nullptr;

                std::array<void*, kSideCount> tabs{};
                std::array<void*, kRowsPerPage> rows{};
                void* listPrev = nullptr;
                void* listNext = nullptr;
                void* listPage = nullptr;

                void* detailTitle = nullptr;
                std::array<void*, kFinishCount> finishes{};
                void* colorHeading = nullptr;
                std::array<void*, kMaxColors> colors{};
                void* applyAll = nullptr;
                void* applyOne = nullptr;
                void* status = nullptr;
            };

            struct State
            {
                Widgets ui;
                size_t sideIndex = 0;
                size_t listPage = 0;
                size_t selectedInSide = 0;
                std::vector<const Paint::ShipEntry*> sideShips;

                Paint::FinishKind finish = Paint::FinishKind::Stock;
                size_t colorIndex = 0;
                bool perShipScope = false;
                std::string statusText;
            };

            State g_State;
            bool g_Installed = false;

            void SetShown(void* view, bool show)
            {
                if (view && g_BzrFn_UiSetActive)
                    g_BzrFn_UiSetActive(view, show ? 1 : 0);
            }

            void SetButtonCaption(void* button, const std::string& text)
            {
                if (button && g_BzrFn_SetButtonLabel)
                    g_BzrFn_SetButtonLabel(button, text.c_str());
            }

            void SetLabelCaption(void* label, const std::string& text)
            {
                if (label)
                    Shell::SetLabelText(label, text.c_str());
            }

            void PlaceQuad(void* quad, const Shell::Rect& r, uint32_t colour)
            {
                if (!quad)
                    return;
                Shell::SetPanelRectColor(quad, r, colour);
                SetShown(quad, true);
            }

            Shell::Rect TabRect(size_t i)
            {
                return { kTabX + static_cast<float>(i) * kTabPitch, kTabY, kTabW, kTabH };
            }

            Shell::Rect RowRect(size_t i)
            {
                return { kRowX, kRowY + static_cast<float>(i) * kRowPitch, kRowW, kRowH };
            }

            Shell::Rect FinishRect(size_t i)
            {
                return { kFinishX, kFinishY + static_cast<float>(i) * kFinishPitch, kFinishW, kFinishH };
            }

            Shell::Rect ColorRect(size_t i)
            {
                const size_t col = i % 4;
                const size_t row = i / 4;
                return { kColorX + static_cast<float>(col) * kColorDx,
                         kColorY + static_cast<float>(row) * kColorDy,
                         kColorW, kColorH };
            }

            const Paint::ShipEntry* CurrentShip()
            {
                if (g_State.sideShips.empty())
                    return nullptr;
                if (g_State.selectedInSide >= g_State.sideShips.size())
                    g_State.selectedInSide = 0;
                return g_State.sideShips[g_State.selectedInSide];
            }

            void RefreshControls(bool reloadMesh)
            {
                State& s = g_State;
                const Paint::ShipEntry* const ship = CurrentShip();
                const std::string activeKey = Paint::VariantKeyForFinishAndColor(s.finish, s.colorIndex);
                const char* const activeLabel = Paint::LabelForVariantKey(activeKey);

                if (ship)
                {
                    std::string title = std::string(ship->name) + " - " + activeLabel;
                    if (s.perShipScope)
                        title += " (This Ship)";
                    SetLabelCaption(s.ui.detailTitle, title);
                }
                else
                {
                    SetLabelCaption(s.ui.detailTitle, "");
                }

                // Finish highlight
                const size_t fi = static_cast<size_t>(s.finish);
                if (fi < kFinishCount)
                    PlaceQuad(s.ui.finishQuad, FinishRect(fi), kHighlightColour);
                else
                    SetShown(s.ui.finishQuad, false);

                // Color grid
                const size_t colorCount = Paint::ColorCountForFinish(s.finish);
                SetShown(s.ui.colorHeading, colorCount > 0);
                if (colorCount > 0)
                {
                    if (s.colorIndex >= colorCount)
                        s.colorIndex = 0;
                    SetLabelCaption(s.ui.colorHeading,
                                    s.finish == Paint::FinishKind::Solid ? "COLOR" : "PALETTE");
                    for (size_t i = 0; i < kMaxColors; ++i)
                    {
                        if (i < colorCount)
                        {
                            SetButtonCaption(s.ui.colors[i], Paint::ColorLabelForFinish(s.finish, i));
                            SetShown(s.ui.colors[i], true);
                        }
                        else
                        {
                            SetShown(s.ui.colors[i], false);
                        }
                    }
                    PlaceQuad(s.ui.colorQuad, ColorRect(s.colorIndex), kHighlightColour);
                }
                else
                {
                    for (size_t i = 0; i < kMaxColors; ++i)
                        SetShown(s.ui.colors[i], false);
                    SetShown(s.ui.colorQuad, false);
                }

                // Apply To highlight
                PlaceQuad(s.ui.scopeQuad, s.perShipScope ? kApplyOneRect : kApplyAllRect, kScopeHighlightColour);

                // Status / render profile notice
                if (!Paint::CanPaintOnCurrentProfile())
                {
                    SetLabelCaption(s.ui.status, "Paint requires DX11 Enhanced (High). Showing stock model.");
                }
                else
                {
                    SetLabelCaption(s.ui.status, s.statusText);
                }

                // 3D Preview
                if (ship)
                {
                    const char* const previewKey = Paint::CanPaintOnCurrentProfile() ? activeKey.c_str() : "stock";
                    if (reloadMesh)
                        Preview::Show(ship->meshStem, previewKey);
                    else
                        Preview::Repaint(previewKey);
                }
                else
                {
                    Preview::Hide();
                }
            }

            void RefreshList()
            {
                State& s = g_State;
                const size_t total = s.sideShips.size();
                const size_t pages = total == 0 ? 1 : (total + kRowsPerPage - 1) / kRowsPerPage;
                if (s.listPage >= pages)
                    s.listPage = pages - 1;
                const size_t start = s.listPage * kRowsPerPage;
                bool highlighted = false;

                for (size_t i = 0; i < kRowsPerPage; ++i)
                {
                    const size_t idx = start + i;
                    if (idx < total)
                    {
                        const Paint::ShipEntry* const e = s.sideShips[idx];
                        std::string label = e->name;
                        if (!Paint::ReadOverrideVariantKey(e->hullKey).empty())
                            label += " *";
                        SetButtonCaption(s.ui.rows[i], label);
                        SetShown(s.ui.rows[i], true);
                        if (idx == s.selectedInSide)
                        {
                            PlaceQuad(s.ui.rowQuad, RowRect(i), kHighlightColour);
                            highlighted = true;
                        }
                    }
                    else
                    {
                        SetShown(s.ui.rows[i], false);
                    }
                }
                if (!highlighted)
                    SetShown(s.ui.rowQuad, false);

                char pageBuf[32];
                std::snprintf(pageBuf, sizeof(pageBuf), "Page %zu/%zu", s.listPage + 1, pages);
                SetLabelCaption(s.ui.listPage, pageBuf);
                SetShown(s.ui.listPrev, pages > 1 && s.listPage > 0);
                SetShown(s.ui.listNext, pages > 1 && s.listPage + 1 < pages);
            }

            void LoadShipSelection(size_t indexInSide)
            {
                State& s = g_State;
                if (s.sideShips.empty())
                    return;
                s.selectedInSide = indexInSide < s.sideShips.size() ? indexInSide : 0;
                s.listPage = s.selectedInSide / kRowsPerPage;

                const Paint::ShipEntry* const ship = CurrentShip();
                const std::string ov = Paint::ReadOverrideVariantKey(ship->hullKey);
                s.perShipScope = !ov.empty();
                const std::string eff = s.perShipScope ? ov : std::string(Paint::ReadConfiguredVariantKey());
                Paint::SplitVariantKey(eff, s.finish, s.colorIndex);
                s.statusText = s.perShipScope
                    ? (std::string("Using per-ship paint for ") + ship->name + ".")
                    : "Using global paint (all ships).";

                RefreshList();
                RefreshControls(true);
            }

            void SelectSide(size_t sideIdx)
            {
                State& s = g_State;
                if (sideIdx >= kSideCount)
                    sideIdx = 0;
                s.sideIndex = sideIdx;
                s.sideShips.clear();
                const Paint::ShipSide side = static_cast<Paint::ShipSide>(sideIdx);
                for (size_t i = 0; i < Paint::kShipCatalogCount; ++i)
                {
                    if (Paint::kShipCatalog[i].side == side)
                        s.sideShips.push_back(&Paint::kShipCatalog[i]);
                }
                PlaceQuad(s.ui.tabQuad, TabRect(sideIdx), kHighlightColour);
                LoadShipSelection(0);
            }

            void CommitSelection()
            {
                State& s = g_State;
                const Paint::ShipEntry* const ship = CurrentShip();
                const std::string key = Paint::VariantKeyForFinishAndColor(s.finish, s.colorIndex);
                const char* const label = Paint::LabelForVariantKey(key);

                bool ok = false;
                if (s.perShipScope && ship)
                {
                    ok = Paint::SaveOverrideVariantKey(ship->hullKey, key);
                    s.statusText = ok
                        ? (std::string("Saved: ") + label + " (" + ship->name + " only)")
                        : "Save failed (check openshim.ini permissions).";
                }
                else
                {
                    ok = Paint::SaveGlobalVariantKey(key);
                    s.statusText = ok
                        ? (std::string("Saved: ") + label + " (all ships)")
                        : "Save failed (check openshim.ini permissions).";
                }
                RefreshList();
                RefreshControls(false);
            }

            // ---- Callbacks ----------------------------------------------------
            void __cdecl OnBackClicked()
            {
                Shell::Back(Shell::LiveScreen(Shell::kCustomizeShipScreenId));
            }

            template <size_t I>
            void __cdecl OnTabClicked()
            {
                SelectSide(I);
            }

            template <size_t I>
            void __cdecl OnRowClicked()
            {
                const size_t idx = g_State.listPage * kRowsPerPage + I;
                if (idx < g_State.sideShips.size())
                    LoadShipSelection(idx);
            }

            void __cdecl OnListPrev()
            {
                if (g_State.listPage > 0)
                {
                    --g_State.listPage;
                    RefreshList();
                }
            }

            void __cdecl OnListNext()
            {
                const size_t pages = (g_State.sideShips.size() + kRowsPerPage - 1) / kRowsPerPage;
                if (g_State.listPage + 1 < pages)
                {
                    ++g_State.listPage;
                    RefreshList();
                }
            }

            template <size_t I>
            void __cdecl OnFinishClicked()
            {
                const Paint::FinishKind next = static_cast<Paint::FinishKind>(I);
                if (g_State.finish == next)
                    return;
                const bool wasSolid = (g_State.finish == Paint::FinishKind::Solid);
                const bool nowSolid = (next == Paint::FinishKind::Solid);
                g_State.finish = next;
                const size_t count = Paint::ColorCountForFinish(next);
                if (count == 0 || wasSolid != nowSolid || g_State.colorIndex >= count)
                    g_State.colorIndex = 0;
                CommitSelection();
            }

            template <size_t I>
            void __cdecl OnColorClicked()
            {
                if (I >= Paint::ColorCountForFinish(g_State.finish))
                    return;
                g_State.colorIndex = I;
                CommitSelection();
            }

            void __cdecl OnApplyAllClicked()
            {
                // Drops this ship's own paint and shows the shared one. The
                // shared paint changes only when a finish or colour is picked.
                const Paint::ShipEntry* const ship = CurrentShip();
                if (!ship || !g_State.perShipScope)
                    return;
                if (!Paint::ReadOverrideVariantKey(ship->hullKey).empty())
                    Paint::SaveOverrideVariantKey(ship->hullKey, "");
                LoadShipSelection(g_State.selectedInSide);
            }

            void __cdecl OnApplyOneClicked()
            {
                g_State.perShipScope = true;
                CommitSelection();
            }

            template <size_t... Is>
            void BuildTabs(void* panel, const Shell::ButtonSkin& skin, std::index_sequence<Is...>)
            {
                char name[48];
                ((std::snprintf(name, sizeof(name), "OpenShimCustomize_Tab%zu", Is),
                  g_State.ui.tabs[Is] = Shell::AddButton(panel, panel, name, TabRect(Is),
                                                         Paint::kSideLabels[Is], skin, 1.0f, 0.0f,
                                                         &OnTabClicked<Is>)), ...);
            }

            template <size_t... Is>
            void BuildRows(void* panel, const Shell::ButtonSkin& skin, std::index_sequence<Is...>)
            {
                char name[48];
                ((std::snprintf(name, sizeof(name), "OpenShimCustomize_Row%zu", Is),
                  g_State.ui.rows[Is] = Shell::AddButton(panel, panel, name, RowRect(Is),
                                                         "", skin, 1.0f, 0.0f,
                                                         &OnRowClicked<Is>)), ...);
            }

            template <size_t... Is>
            void BuildFinishes(void* panel, const Shell::ButtonSkin& skin, std::index_sequence<Is...>)
            {
                char name[48];
                ((std::snprintf(name, sizeof(name), "OpenShimCustomize_Finish%zu", Is),
                  g_State.ui.finishes[Is] = Shell::AddButton(panel, panel, name, FinishRect(Is),
                                                             Paint::kFinishes[Is].label, skin, 1.0f, 0.0f,
                                                             &OnFinishClicked<Is>)), ...);
            }

            template <size_t... Is>
            void BuildColors(void* panel, const Shell::ButtonSkin& skin, std::index_sequence<Is...>)
            {
                char name[48];
                ((std::snprintf(name, sizeof(name), "OpenShimCustomize_Color%zu", Is),
                  g_State.ui.colors[Is] = Shell::AddButton(panel, panel, name, ColorRect(Is),
                                                           "", skin, 1.0f, 0.0f,
                                                           &OnColorClicked<Is>)), ...);
            }

            void OnCustomizeShipTick(void*)
            {
                Preview::Tick();
            }

            bool BuildCustomizeShipScreen(void* screen)
            {
                g_State = State();
                State& s = g_State;

                const bool hasArt = Shell::IsTextureDeployed(kPanelTexture);
                void* panel = Shell::AddPanel(screen, nullptr, "OpenShimCustomize_Overlay",
                                              { 0.0f, 0.0f, 1440.0f, 1080.0f },
                                              hasArt ? kPanelTexture : nullptr);
                if (!panel)
                    return false;

                Shell::AddLabel(panel, panel, "OpenShimCustomize_Title", kTitleRect,
                                ShimText("openshim_ui:customize_ship_title", "CUSTOMIZE SHIP"),
                                Shell::kTitleLabelFlags);

                const bool flat = hasArt && Shell::IsTextureDeployed("osh_tool_hv.png") &&
                                  Shell::IsTextureDeployed("osh_tool_ck.png");
                const Shell::ButtonSkin& btnSkin = flat ? kToolSkin : kStockBtnSkin;

                // Highlight quads first so they draw behind button captions.
                if (Shell::IsTextureDeployed(kHighlightTexture))
                {
                    auto makeQuad = [&](const char* qname) -> void* {
                        void* q = Shell::AddPanel(panel, panel, qname, { 0.0f, 0.0f, 1.0f, 1.0f },
                                                  kHighlightTexture, Shell::kControlFlags);
                        SetShown(q, false);
                        return q;
                    };
                    s.ui.tabQuad = makeQuad("OpenShimCustomize_TabQuad");
                    s.ui.rowQuad = makeQuad("OpenShimCustomize_RowQuad");
                    s.ui.finishQuad = makeQuad("OpenShimCustomize_FinishQuad");
                    s.ui.colorQuad = makeQuad("OpenShimCustomize_ColorQuad");
                    s.ui.scopeQuad = makeQuad("OpenShimCustomize_ScopeQuad");
                }

                BuildTabs(panel, btnSkin, std::make_index_sequence<kSideCount>{});
                BuildRows(panel, btnSkin, std::make_index_sequence<kRowsPerPage>{});

                s.ui.listPage = Shell::AddLabel(panel, panel, "OpenShimCustomize_ListPage", kListPageRect, "",
                                                Shell::kTitleLabelFlags);
                s.ui.listPrev = Shell::AddButton(panel, panel, "OpenShimCustomize_ListPrev", kListPrevRect,
                                                 ShimText("openshim_ui:database_prev", "Prev"), btnSkin,
                                                 1.0f, 0.0f, &OnListPrev);
                s.ui.listNext = Shell::AddButton(panel, panel, "OpenShimCustomize_ListNext", kListNextRect,
                                                 ShimText("openshim_ui:database_next", "Next"), btnSkin,
                                                 1.0f, 0.0f, &OnListNext);

                s.ui.detailTitle = Shell::AddLabel(panel, panel, "OpenShimCustomize_DetailTitle",
                                                   kDetailTitleRect, "");
                // The preview resets the game's one SceneManager, so never open it
                // over a running mission (Options from the pause menu). Every
                // other preview call does nothing while it is closed.
                if (!IsMissionSimulationActiveFromBridge())
                    Preview::Open(panel, kPreviewRect, "OpenShimCustomizeShip_Preview");
                else
                {
                    // Labels do not wrap.
                    Shell::Rect line = kPreviewRect;
                    line.y += kPreviewRect.h * 0.4f;
                    line.h = 34.0f;
                    Shell::AddLabel(panel, panel, "OpenShimCustomize_NoPreview1", line, "No preview in a mission.");
                    line.y += 34.0f;
                    Shell::AddLabel(panel, panel, "OpenShimCustomize_NoPreview2", line, "Your ship changes at once.");
                }

                Shell::AddLabel(panel, panel, "OpenShimCustomize_FinishHdr", kFinishHeadingRect, "FINISH");
                BuildFinishes(panel, btnSkin, std::make_index_sequence<kFinishCount>{});

                s.ui.colorHeading = Shell::AddLabel(panel, panel, "OpenShimCustomize_ColorHdr",
                                                    kColorHeadingRect, "COLOR");
                BuildColors(panel, btnSkin, std::make_index_sequence<kMaxColors>{});

                Shell::AddLabel(panel, panel, "OpenShimCustomize_ApplyLbl", kApplyLabelRect, "APPLY TO:");
                s.ui.applyAll = Shell::AddButton(panel, panel, "OpenShimCustomize_ApplyAll", kApplyAllRect,
                                                 "All Ships", btnSkin, 1.0f, 0.0f, &OnApplyAllClicked);
                s.ui.applyOne = Shell::AddButton(panel, panel, "OpenShimCustomize_ApplyOne", kApplyOneRect,
                                                 "This Ship Only", btnSkin, 1.0f, 0.0f, &OnApplyOneClicked);

                s.ui.status = Shell::AddLabel(panel, panel, "OpenShimCustomize_Status", kStatusRect, "");

                const bool back = Shell::AddButton(panel, nullptr, "OpenShimCustomize_Back", kBackRect,
                                                   ShimText("openshim_ui:back", "Back"), Shell::kSkinTopCorner,
                                                   1.0f, kBackTextOffset, &OnBackClicked) != nullptr;

                SelectSide(0);
                LogShimA(LogLevel::Info, "customize-ship", "[CUSTOMIZE] screen built (%zu ships across %zu sides)",
                         Paint::kShipCatalogCount, kSideCount);
                return back;
            }

            void OnCustomizeShipClosed(void*)
            {
                Preview::CloseFor("OpenShimCustomizeShip_Preview");
                g_State = State();
            }
        }

        void InstallCustomizeShipScreenIfPossible()
        {
            if (g_Installed)
                return;
            g_Installed = true;
            if (!Shell::RegisterScreen({ Shell::kCustomizeShipScreenId, "CustomizeShip",
                                         &BuildCustomizeShipScreen, &OnCustomizeShipClosed,
                                         &OnCustomizeShipTick }))
            {
                LogShimA(LogLevel::Warn, "customize-ship", "[CUSTOMIZE] shell screen registration failed");
                return;
            }
            LogShimA(LogLevel::Info, "customize-ship", "[CUSTOMIZE] installed (shell screen 0x%X)",
                     Shell::kCustomizeShipScreenId);
        }
    }
}
