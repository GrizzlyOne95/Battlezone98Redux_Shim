// lobby_briefing.cpp
// BZR Open Shim - Briefing button and page overlay on the multiplayer lobby
// (cUI_Multiplayer_Create, shell screen 0xF). See Docs/LOBBY_BRIEFING.md.
//
// The overlay lives on the lobby screen itself, not on a shell screen of its
// own: the lobby screen's refresh starts the game when the host launches and
// handles a kick, and a shell transition would destroy it (and rebuild it on
// return, re-running the host's settings write). So:
//   build   a stock-screen observer (ShellScreens::ObserveStockScreen) adds,
//           inside the factory call, a Briefing button to Middle_Overlay and a
//           hidden overlay view as the screen's FIRST child, so the click walk
//           (containers in child order, 0x007D2570) reaches it before
//           Middle_Overlay and, while it is shown, its rect swallows clicks.
//   draw    UiViewSetZOrder puts the overlay above the stock widgets.
//   keys    lobby vtable slots 2 (char), 4 (KeyPressed) and 5 (KeyReleased)
//           are wrapped; they pass through unless the overlay is open.
//           Slot 13 (per-frame update) stays with the map preview fix.
//   tick    the overlay view gets its own copy of the cUI_View vtable whose
//           slot 13 runs a tick after the stock update (the lobby update calls
//           slot 13 on each child) and whose slot 0 forgets the overlay as the
//           screen frees it. The tick re-checks the selected map and greys the
//           button when it has no <stem>.des.
#include <Windows.h>
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "bzr_string.h"
#include "des_reader.h"
#include "hook_engine.h"
#include "lobby_briefing_policy.h"
#include "openshim_assets.h"
#include "openshim_l10n_text.h"
#include "patcher.h"
#include "planet_video.h"
#include "shell_screens.h"
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

using BZROpenShim::L10n::ShimText;
using BZROpenShim::L10n::ShimFormat;

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Policy = LobbyBriefingPolicy;
            namespace Pages = BriefingPagesPolicy;
            namespace Shell = ShellScreens;

            constexpr uint32_t kCreateScreenId = 0xF;
            constexpr char kCreateRtti[] = ".?AVcUI_Multiplayer_Create@@";
            constexpr char kViewRtti[] = ".?AVcUI_View@@";

            // cUI_Multiplayer_Create (FUN_00796880).
            constexpr size_t kScreenMiddleOverlay = 0x150;
            constexpr size_t kScreenNetLobby = 0x1BC;
            constexpr size_t kScreenMapComponent = 0x1C8;
            // Lobby record (FUN_0056F900): the map file std::string.
            constexpr size_t kRecordMapFile = 0xDC;
            // Map component entry (MapComponentSelectedEntry): file name first.
            constexpr size_t kMapEntryFileName = 0x00;
            // cUI_View.
            constexpr size_t kUiChildBegin = 0x12C;
            constexpr size_t kUiChildEnd = 0x130;
            constexpr size_t kUiViewVtableSlots = 15;
            constexpr size_t kSlotDeletingDtor = 0;
            constexpr size_t kSlotChar = 2;
            constexpr size_t kSlotKeyPressed = 4;
            constexpr size_t kSlotKeyReleased = 5;
            constexpr size_t kSlotSetActive = 9;
            constexpr size_t kSlotUpdate = 13;
            // cUI_ScrollingTextBlock (ctor 0x007CD8D0).
            constexpr size_t kScrollingTextBlockSize = 0x295C;
            constexpr size_t kScrollDownArrow = 0x2954;
            constexpr size_t kScrollPosition = 0x2958;

            constexpr size_t kMapNameMax = 260;
            constexpr int kTextColour = 3;             // green, the stock briefing text colour
            constexpr uint32_t kVkEscape = 0x1B;
            // Render queue 0x3C + z: stock Middle_Overlay children sit at 1..6,
            // please_wait at 0xE and overlay messages at 0x10 stay on top.
            constexpr uint8_t kOverlayZ = 8;
            constexpr uint8_t kBackdropZ = 1;
            constexpr uint8_t kBackgroundZ = 2;
            constexpr uint8_t kContentZ = 3;

            // 1440x1080 design space, as the stock lobby ctor uses. The overlay
            // reaches kPadX past both sides of the design area so it also
            // covers the corner buttons a wide window anchors to its edges;
            // its children are placed relative to it, hence the + kPadX.
            constexpr float kPadX = 1200.0f;
            const Shell::Rect kOverlayRect{ -kPadX, 0.0f, 1440.0f + 2.0f * kPadX, 1080.0f };
            // The rest copies the single-player briefing screen (cUI_Mission
            // ctor FUN_0078F030; Docs/LOBBY_BRIEFING.md "RE facts").
            const Shell::Rect kBackgroundRect{ kPadX, 0.0f, 1440.0f, 1080.0f };       // Middle_Overlay
            const Shell::Rect kTitleRect{ kPadX + 904.0f, 85.0f, 416.0f, 100.0f };    // "Title"
            const Shell::Rect kTextRect{ kPadX + 904.0f, 119.0f, 416.0f, 837.0f };    // "Mission"
            const Shell::Rect kSidebarRect{ kPadX + 117.0f, 675.0f, 634.0f, 225.0f }; // "Planet"
            const Shell::Rect kImageRect{ kPadX + 100.0f, 95.0f, 700.0f, 515.0f };    // "movie"
            // Page arrows where the SP briefing pages put them (briefing_pages.cpp):
            // right of the picture, near its bottom; the page count under it.
            const Shell::Rect kPrevRect{ kPadX + 805.0f, 540.0f, 30.0f, 35.0f };
            const Shell::Rect kNextRect{ kPadX + 805.0f, 575.0f, 30.0f, 35.0f };
            const Shell::Rect kPageRect{ kPadX + 100.0f, 618.0f, 700.0f, 36.0f };
            // Top-corner Back, as the stock one (0,0,342,77, caption inset 28).
            // A null layout parent (as the stock one) does not reach the window
            // corner from inside this offset overlay (live 2026-11-29: drawn
            // off-screen), so BackRect() lays it out against the overlay at the
            // corner of the client's visible design width.
            const Shell::Rect kBackRect{ 0.0f, 0.0f, 342.0f, 77.0f };
            constexpr float kBackTextOffset = 28.0f;
            constexpr char kBackgroundTexture[] = "msnbrfus_center.png";
            // The shared shell backdrop photo (pc\ui\MainScreen), drawn behind the
            // centre panel across the visible width: it covers the lobby's own
            // widgets, which otherwise show through the panel art's gaps.
            constexpr char kBackdropTexture[] = "bckground_1920x1080.png";
            // Campaign INIs are a few KiB; anything far larger is not one.
            constexpr uintmax_t kMaxCampaignIniBytes = 256 * 1024;
            const Shell::ButtonSkin kUpArrowSkin{ "uparroff.png", "uparrclk.png", "uparron.png" };
            const Shell::ButtonSkin kDownArrowSkin{ "dnarroff.png", "dnarrclk.png", "dnarron.png" };
            // Left-column slot below Sync Join: ctor FUN_00796880 builds the
            // stock TeamButton here (:221) and hides it at once (:228). Searching
            // the decompile found no other lobby code that touches that widget,
            // and the slot showed empty live (co-op and team maps, host side).
            // The right-hand column (x 760/1060) is not
            // usable: its third row is the Any Nation control, whose value text
            // runs past its own box into the neighbouring slot, and that widget
            // sits earlier in the child order, so it also took the clicks.
            const Shell::Rect kButtonRect{ 50.0f, 575.0f, 300.0f, 60.0f };
            // The lobby button wears the stock settings buttons' label cell
            // (cUI_Multiplayer_SettingButton 0x007C3E30 loads sync_join_off /
            // _over / _on for each label), so it matches Sync Join and its
            // neighbours instead of the brighter mode-button art the overlay uses.
            const Shell::ButtonSkin kLobbySkin{ "sync_join_off.png", "sync_join_over.png", "sync_join_on.png" };

            using FnScrollingTextBlockCtor = void*(__thiscall*)(void* self, char flag, const char* name,
                                                               float x, float y, float w, float h,
                                                               void(__cdecl* onPageUp)(), void(__cdecl* onPageDown)(),
                                                               uint32_t flags, void* parent);
            using FnSetText = void(__thiscall*)(void* block, const char* text, int colourIndex);
            using FnScroll = void(__thiscall*)(void* block);
            using FnSetTextScale = void(__thiscall*)(void* block, float scale);
            using FnSetByte = void(__thiscall*)(void* widget, uint8_t value);
            using FnLobbyRecord = uint8_t*(__thiscall*)(void* netLobby);
            using FnSelectedEntry = const uint8_t*(__thiscall*)(void* component);
            using FnGameNew = void*(__cdecl*)(size_t size);
            using FnDeletingDtor = void*(__thiscall*)(void* self, unsigned flags);
            using FnUpdate = void(__thiscall*)(void* self);
            using FnKeyPressed = uint8_t(__thiscall*)(void* self, uint32_t key, uint32_t mods, uint32_t repeat);
            using FnKeyReleased = uint8_t(__thiscall*)(void* self, uint32_t key, uint32_t mods);
            using FnChar = uint8_t(__thiscall*)(void* self, uint32_t ch);
            // The text colour and movie rows briefing_pages.cpp binds.
            using FnSetColour = void(__thiscall*)(void* block, uint32_t rgb);
            using FnLoadMovie = void(__thiscall*)(void* view, const char* ogv, const char* audio);
            using FnPlayMovie = void(__thiscall*)(void* view, bool loop);

            uint32_t g_CreateVtable = 0, g_ScreenSlot = 0, g_UiViewVtable = 0;
            uint32_t g_KeyPressedAddr = 0, g_CharAddr = 0, g_KeyReleasedAddr = 0;
            uint32_t g_TextCtorAddr = 0, g_SetTextAddr = 0, g_SetTextScaleAddr = 0, g_ScrollUpAddr = 0, g_ScrollDownAddr = 0;
            uint32_t g_SetZAddr = 0, g_SetEnabledAddr = 0, g_RecordAddr = 0, g_SelectedEntryAddr = 0;
            // Optional: without them the overlay shows no planet video or tint.
            uint32_t g_SetColourAddr = 0, g_LoadMovieAddr = 0, g_PlayMovieAddr = 0;
            bool g_PlanetBound = false;
            FnGameNew g_GameNew = nullptr;

            FnDeletingDtor g_ViewDtor = nullptr;
            FnUpdate g_ViewUpdate = nullptr;
            // [0] is the RTTI locator copied from the stock table.
            uintptr_t g_OverlayVtable[1 + kUiViewVtableSlots] = {};

            bool g_Active = false;     // every hook and row in place
            bool g_GaveUp = false;
            bool g_TickFaultLogged = false;

            struct State
            {
                uint8_t* screen = nullptr;
                void* overlay = nullptr;
                void* button = nullptr;
                void* backdrop = nullptr;
                void* background = nullptr;
                void* text = nullptr;
                void* sidebar = nullptr;
                void* image = nullptr;
                void* movie = nullptr;
                void* title = nullptr;
                void* pageLabel = nullptr;
                void* prev = nullptr;
                void* next = nullptr;
                void* back = nullptr;
                bool open = false;
                bool swallowEscRelease = false;
                bool hiddenOnce = false;
                bool closePending = false;
                const wchar_t* lastRefusal = nullptr;
                // Selected map, and whether it has a briefing.
                bool mapKnown = false;
                std::string mapFile;
                std::string stem;
                bool hasBriefing = false;
                // Loaded pages while open.
                std::string shownStem;
                std::vector<std::string> pages;
                std::vector<std::string> images;
                std::vector<std::string> sidebars; // empty: show page 1's
                int page = 1;
                std::string loadedImage;
                // The SP campaign mission that shares this map's .bzn, looked
                // up once per stem (LookUpCampaignEntry).
                std::string entryStem;
                bool hasEntry = false;
                Policy::CampaignEntry entry;
                std::string planetStill;   // planetDisplay when it is an image
                bool movieShown = false;   // a planet video is loaded for this open
                uint32_t textRgb = 0, sidebarRgb = 0; // each block's stock RGB, read after its first SetText
                bool textRgbValid = false, sidebarRgbValid = false;
                std::string loadedBackground;
                std::string loadedMovie;
            };
            State g_State;

            // ---- SEH helpers (POD only) ----

            bool ScreenIsLive()
            {
                if (!g_State.screen || !g_ScreenSlot)
                    return false;
                __try
                {
                    return *reinterpret_cast<uint8_t* volatile*>(static_cast<uintptr_t>(g_ScreenSlot)) == g_State.screen;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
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

            void CopyBzrString(const uint8_t* source, char* out, size_t outSize)
            {
                const BzrString* s = reinterpret_cast<const BzrString*>(source);
                const char* data = BzrStringData(s);
                size_t length = s->size;
                if (length >= outSize)
                    length = outSize - 1;
                std::memcpy(out, data, length);
                out[length] = '\0';
            }

            // The map the lobby shows: the map list's selected entry (the
            // host's pick, or the record's map the refresh selected on a
            // client), else the lobby record's map file (record+0xDC).
            bool ReadMapFileSeh(uint8_t* screen, char* out, size_t outSize)
            {
                out[0] = '\0';
                __try
                {
                    void* component = *reinterpret_cast<void**>(screen + kScreenMapComponent);
                    if (component)
                    {
                        const uint8_t* entry =
                            reinterpret_cast<FnSelectedEntry>(static_cast<uintptr_t>(g_SelectedEntryAddr))(component);
                        if (entry)
                            CopyBzrString(entry + kMapEntryFileName, out, outSize);
                    }
                    if (!out[0])
                    {
                        void* lobby = *reinterpret_cast<void**>(screen + kScreenNetLobby);
                        uint8_t* record = lobby
                            ? reinterpret_cast<FnLobbyRecord>(static_cast<uintptr_t>(g_RecordAddr))(lobby)
                            : nullptr;
                        if (record)
                            CopyBzrString(record + kRecordMapFile, out, outSize);
                    }
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    out[0] = '\0';
                    return false;
                }
            }

            // cUI_Button overrides SetActive (slot 9, 0x007C27F0) to hide its
            // caption as well; the cUI_View one (0x007D3310) does not.
            void VirtualSetActive(void* widget, bool shown)
            {
                if (!widget)
                    return;
                __try
                {
                    const uintptr_t* vtable = *reinterpret_cast<uintptr_t* const*>(widget);
                    reinterpret_cast<FnSetByte>(vtable[kSlotSetActive])(widget, shown ? 1 : 0);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            void ViewSetActive(void* widget, bool shown)
            {
                if (widget && g_BzrFn_UiSetActive)
                    g_BzrFn_UiSetActive(widget, shown ? 1 : 0);
            }

            // Shown but click-through: the backdrop covers the whole design
            // area and the shell hit-tests in child order, so an input-active
            // backdrop took the Back button's clicks (live 2026-11-29, 4:3).
            void ShowDecor(void* widget, bool shown)
            {
                ViewSetActive(widget, shown);
                if (!widget || !shown)
                    return;
                __try
                {
                    static_cast<uint8_t*>(widget)[kUiViewInputActiveOffset] = 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            bool ViewInputActive(void* widget)
            {
                if (!widget)
                    return false;
                __try
                {
                    return static_cast<const uint8_t*>(widget)[kUiViewInputActiveOffset] != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void SetZ(void* widget, uint8_t z)
            {
                if (widget)
                    reinterpret_cast<FnSetByte>(static_cast<uintptr_t>(g_SetZAddr))(widget, z);
            }

            // ---- resources ----

            // Page reads go through the shared reader (des_reader.cpp).
            bool ResourceExists(const std::string& name)
            {
                return DesReader::ResourceExists(name);
            }

            bool ImageExists(const std::string& name)
            {
                return DesReader::ImageExists(name);
            }

            std::string LoadDes(const std::string& file)
            {
                return DesReader::LoadPage(file);
            }

            // ---- overlay state ----

            // cUI_TextBlock RGB at +0x100 (briefing_pages.cpp kTextBlockRgbOffset).
            constexpr size_t kTextBlockRgbOffset = 0x100;

            bool ReadBlockRgb(void* block, uint32_t& rgb)
            {
                if (!block || !HookEngine::ReadMemory(reinterpret_cast<uintptr_t>(block) + kTextBlockRgbOffset, &rgb,
                                                      sizeof(rgb)))
                    return false;
                rgb &= 0x00FFFFFFu;
                return true;
            }

            void SetBlockText(void* block, const std::string& text)
            {
                if (!block)
                    return;
                reinterpret_cast<FnSetText>(static_cast<uintptr_t>(g_SetTextAddr))(block, text.c_str(), kTextColour);
                // The SP screen tints its text with the campaign's descColor
                // after setting it. A map without descColor re-applies the stock
                // RGB (as briefing_pages does), so a tint never carries over.
                // Read before the block's first SetText (the build-time clear)
                // the RGB is a dark default; read after it, it is the stock
                // colour (both seen live). So capture it here, before any tint.
                State& s = g_State;
                if (!g_PlanetBound)
                    return;
                uint32_t& rgb = block == s.text ? s.textRgb : s.sidebarRgb;
                bool& rgbValid = block == s.text ? s.textRgbValid : s.sidebarRgbValid;
                if (!rgbValid)
                    rgbValid = ReadBlockRgb(block, rgb);
                const auto setColour = reinterpret_cast<FnSetColour>(static_cast<uintptr_t>(g_SetColourAddr));
                if (s.hasEntry && s.entry.hasDescColor)
                    setColour(block, s.entry.descColor);
                else if (rgbValid)
                    setColour(block, rgb);
            }

            void SetLabel(void* label, const char* text)
            {
                if (label)
                    Shell::SetLabelText(label, text);
            }

            void HideOverlay()
            {
                State& s = g_State;
                SetBlockText(s.text, "");
                SetBlockText(s.sidebar, "");
                SetLabel(s.title, "");
                SetLabel(s.pageLabel, "");
                VirtualSetActive(s.prev, false);
                VirtualSetActive(s.next, false);
                VirtualSetActive(s.back, false);
                ViewSetActive(s.image, false);
                ViewSetActive(s.movie, false);
                ViewSetActive(s.title, false);
                ViewSetActive(s.pageLabel, false);
                ViewSetActive(s.text, false);
                ViewSetActive(s.sidebar, false);
                ViewSetActive(s.background, false);
                ViewSetActive(s.backdrop, false);
                ViewSetActive(s.overlay, false);
            }

            void ShowSidebar(const std::string& text)
            {
                SetBlockText(g_State.sidebar, text);
                ViewSetActive(g_State.sidebar, !text.empty());
            }

            void ShowPage(int requested)
            {
                State& s = g_State;
                const int count = static_cast<int>(s.pages.size());
                const int page = Pages::ClampPage(requested, count);
                s.page = page;
                SetBlockText(s.text, s.pages[static_cast<size_t>(page - 1)]);
                // A page without its own sidebar keeps page 1's, as the SP pages do.
                const std::string& sidebar = s.sidebars[static_cast<size_t>(page - 1)];
                ShowSidebar(sidebar.empty() ? s.sidebars[0] : sidebar);
                // A page's own picture replaces the planet, as on the SP pages;
                // a page without one shows the planet video (or still).
                const std::string& pageImage = s.images[static_cast<size_t>(page - 1)];
                const bool planetVideo = pageImage.empty() && s.movieShown;
                const std::string& image = pageImage.empty() && !planetVideo ? s.planetStill : pageImage;
                if (!image.empty() && s.image && g_BzrFn_SetTextureOff)
                {
                    if (s.loadedImage != image)
                    {
                        g_BzrFn_SetTextureOff(s.image, image.c_str());
                        s.loadedImage = image;
                    }
                    ShowDecor(s.image, true);
                }
                else
                {
                    ViewSetActive(s.image, false);
                }
                if (planetVideo)
                    ShowDecor(s.movie, true);
                else
                    ViewSetActive(s.movie, false);
                VirtualSetActive(s.prev, page > 1);
                VirtualSetActive(s.next, page < count);
                const std::string pageText = ShimFormat("openshim_ui:lobbybrief_page", "Page %s",
                    std::to_string(page) + "/" + std::to_string(count));
                SetLabel(s.pageLabel, count > 1 ? pageText.c_str() : "");
            }

            bool LoadPages(const std::string& stem)
            {
                State& s = g_State;
                const int count = Policy::CountPages(stem, ResourceExists);
                s.pages.clear();
                s.images.clear();
                s.sidebars.clear();
                if (count < 1)
                    return false;
                for (int page = 1; page <= count; ++page)
                {
                    s.pages.push_back(LoadDes(Policy::PageTextFileName(stem, page)));
                    const std::string image = Policy::PageImageFileName(stem, page);
                    s.images.push_back(ImageExists(image) ? image : std::string());
                    const std::string sidebar = Policy::PageSidebarFileName(stem, page);
                    s.sidebars.push_back(ResourceExists(sidebar) ? LoadDes(sidebar) : std::string());
                }
                // Page 1's sidebar is the planet description, as on the SP screen,
                // unless the map ships its own <stem>_1p.des.
                if (s.sidebars[0].empty() && s.hasEntry && Policy::IsCustomPlanet(s.entry) &&
                    !s.entry.planetDesc.empty() && ResourceExists(s.entry.planetDesc))
                    s.sidebars[0] = LoadDes(s.entry.planetDesc);
                s.shownStem = stem;
                return true;
            }

            // ---- the SP campaign entry for this map ----

            // Where a map pack's own files can sit: the game's addon folder,
            // then every content root (as vehicle_list_mod_fix.cpp searches).
            std::filesystem::path FolderHoldingBzn(const std::string& stem)
            {
                const auto gameDir = Assets::ResolveAssetRuntimeEnvironment().gameDir;
                std::vector<std::filesystem::path> roots{ gameDir / "addon" };
                for (auto& root : Assets::GetContentRootCandidates(gameDir))
                    roots.push_back(std::move(root));
                std::error_code ec;
                for (const auto& root : roots)
                    if (!root.empty() && std::filesystem::is_regular_file(root / (stem + ".bzn"), ec))
                        return root;
                return {};
            }

            bool ReadSmallFile(const std::filesystem::path& file, std::string& out)
            {
                std::error_code ec;
                const uintmax_t size = std::filesystem::file_size(file, ec);
                if (ec || size == 0 || size > kMaxCampaignIniBytes)
                    return false;
                std::ifstream in(file, std::ios::binary);
                if (!in)
                    return false;
                out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                return !out.empty();
            }

            // A multiplayer map has no planet record, so the planet keys come
            // from the campaign INI beside the map whose [MISSIONn] names
            // <stem>.bzn (Docs/LOBBY_BRIEFING.md "Campaign look").
            void LookUpCampaignEntry(const std::string& stem)
            {
                State& s = g_State;
                if (s.entryStem == stem)
                    return;
                s.entryStem = stem;
                s.hasEntry = false;
                s.entry = Policy::CampaignEntry();
                std::filesystem::path found;
                std::filesystem::path folder;
                try
                {
                    folder = FolderHoldingBzn(stem);
                    std::error_code ec;
                    if (!folder.empty())
                        for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
                        {
                            const auto& path = it->path();
                            std::string ini;
                            if (_wcsicmp(path.extension().c_str(), L".ini") != 0 || !ReadSmallFile(path, ini))
                                continue;
                            if (Policy::FindCampaignEntry(ini, stem, s.entry))
                            {
                                s.hasEntry = true;
                                found = path;
                                break;
                            }
                        }
                }
                catch (...)
                {
                    s.hasEntry = false;
                    s.entry = Policy::CampaignEntry();
                }
                if (s.hasEntry)
                    Log(L"[LOBBYBRIEF] %hs: SP entry '%hs' in %ls (planet '%hs', display '%hs', desc '%hs', colour %ls)\n",
                        stem.c_str(), s.entry.missionName.c_str(), found.filename().c_str(), s.entry.planet.c_str(),
                        s.entry.planetDisplay.c_str(), s.entry.planetDesc.c_str(),
                        s.entry.hasDescColor ? L"set" : L"stock");
                else if (folder.empty())
                    Log(L"[LOBBYBRIEF] %hs: no map folder holds %hs.bzn; stock briefing look\n", stem.c_str(), stem.c_str());
                else
                    Log(L"[LOBBYBRIEF] %hs: no campaign INI in %ls names %hs.bzn; stock briefing look\n", stem.c_str(),
                        folder.c_str(), stem.c_str());
            }

            // Title, backdrop and planet media for the current entry.
            void ApplyCampaignLook(const std::string& stem)
            {
                State& s = g_State;
                LookUpCampaignEntry(stem);
                const Policy::CampaignEntry& e = s.entry;
                const bool custom = s.hasEntry && Policy::IsCustomPlanet(e);

                SetLabel(s.title, s.hasEntry && !e.missionName.empty() ? e.missionName.c_str() : stem.c_str());

                const std::string background =
                    s.hasEntry && !e.missionBG.empty() && ImageExists(e.missionBG) ? e.missionBG : kBackgroundTexture;
                if (s.background && s.loadedBackground != background)
                {
                    g_BzrFn_SetTextureOff(s.background, background.c_str());
                    s.loadedBackground = background;
                }

                s.planetStill.clear();
                s.movieShown = false;
                if (!custom || e.planetDisplay.empty())
                    return;
                if (!Policy::EndsWithNoCase(e.planetDisplay, ".ogv"))
                {
                    if (ImageExists(e.planetDisplay))
                        s.planetStill = e.planetDisplay;
                    return;
                }
                if (!s.movie || !g_PlanetBound)
                {
                    Log(L"[LOBBYBRIEF] %hs: planet video unavailable (movie bindings missing)\n", stem.c_str());
                    return;
                }
                if (!ResourceExists(e.planetDisplay))
                {
                    Log(L"[LOBBYBRIEF] %hs: planet video %hs not found\n", stem.c_str(), e.planetDisplay.c_str());
                    return;
                }
                // Reloading the clip a view already holds frees textures the
                // renderer still draws (live crash, eip 0xCCCCCC00), so load a
                // name once and only restart playback on reopen. A new name
                // stops the old clip first.
                if (_stricmp(s.loadedMovie.c_str(), e.planetDisplay.c_str()) != 0)
                {
                    if (!s.loadedMovie.empty())
                        reinterpret_cast<FnPlayMovie>(static_cast<uintptr_t>(g_PlayMovieAddr))(s.movie, false);
                    reinterpret_cast<FnLoadMovie>(static_cast<uintptr_t>(g_LoadMovieAddr))(
                        s.movie, e.planetDisplay.c_str(), nullptr);
                    s.loadedMovie = e.planetDisplay;
                }
                const bool loop = PlayPlanetVideoLoopInView(s.movie);
                if (!loop)
                    reinterpret_cast<FnPlayMovie>(static_cast<uintptr_t>(g_PlayMovieAddr))(s.movie, true);
                s.movieShown = true;
                Log(L"[LOBBYBRIEF] %hs: planet video %hs (%ls)\n", stem.c_str(), e.planetDisplay.c_str(),
                    loop ? L".pvi loop" : L"stock playback");
            }

            void CloseOverlay(const wchar_t* why)
            {
                State& s = g_State;
                if (!s.open)
                    return;
                s.open = false;
                s.closePending = false;
                HideOverlay();
                Log(L"[LOBBYBRIEF] closed (%ls)\n", why);
            }

            void OpenOverlay()
            {
                State& s = g_State;
                const wchar_t* refusal = !g_Active ? L"inactive" : !ScreenIsLive() ? L"lobby not live"
                    : s.open ? L"already open" : !s.overlay ? L"no overlay" : !s.hasBriefing ? L"no briefing" : nullptr;
                if (refusal)
                {
                    if (refusal != s.lastRefusal)
                        Log(L"[LOBBYBRIEF] Briefing click ignored (%ls)\n", refusal);
                    s.lastRefusal = refusal;
                    return;
                }
                s.lastRefusal = nullptr;
                LookUpCampaignEntry(s.stem);
                if (!LoadPages(s.stem))
                {
                    Log(L"[LOBBYBRIEF] %hs: no pages to show\n", s.stem.c_str());
                    return;
                }
                s.open = true;
                s.swallowEscRelease = false;
                s.closePending = false;
                ViewSetActive(s.overlay, true);
                ShowDecor(s.backdrop, true);
                ShowDecor(s.background, true);
                ViewSetActive(s.text, true);
                ShowDecor(s.title, true);
                ShowDecor(s.pageLabel, true);
                ApplyCampaignLook(s.stem);
                VirtualSetActive(s.back, true);
                ShowPage(1);
                Log(L"[LOBBYBRIEF] opened %hs (%d pages)\n", s.stem.c_str(), static_cast<int>(s.pages.size()));
            }

            void StepPage(int step)
            {
                if (g_State.open && ScreenIsLive())
                    ShowPage(g_State.page + step);
            }

            void ScrollUp(void* block)
            {
                if (!g_State.open || !block || !ScreenIsLive())
                    return;
                __try
                {
                    // The stock scroll does not clamp; the up arrow only shows above 0.
                    if (*reinterpret_cast<int*>(static_cast<uint8_t*>(block) + kScrollPosition) > 0)
                        reinterpret_cast<FnScroll>(static_cast<uintptr_t>(g_ScrollUpAddr))(block);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            void ScrollDown(void* block)
            {
                if (!g_State.open || !block || !ScreenIsLive())
                    return;
                void* arrow = nullptr;
                // The down arrow is shown only while there is more text below.
                if (ReadPointerSeh(block, kScrollDownArrow, arrow) && ViewInputActive(arrow))
                    reinterpret_cast<FnScroll>(static_cast<uintptr_t>(g_ScrollDownAddr))(block);
            }

            void __cdecl OnBriefingClicked() { OpenOverlay(); }
            void __cdecl OnBackClicked()
            {
                // Closed on the next tick: hiding the pressed button inside its
                // own click handler can leave the shell's press state on it.
                if (ScreenIsLive() && g_State.open)
                    g_State.closePending = true;
            }
            void __cdecl OnPrevClicked() { StepPage(-1); }
            void __cdecl OnNextClicked() { StepPage(1); }
            void __cdecl OnScrollUpClicked() { ScrollUp(g_State.text); }
            void __cdecl OnScrollDownClicked() { ScrollDown(g_State.text); }
            void __cdecl OnSidebarUpClicked() { ScrollUp(g_State.sidebar); }
            void __cdecl OnSidebarDownClicked() { ScrollDown(g_State.sidebar); }
            // Stock arrows attach a hover handler (briefing_pages.cpp MakeArrow).
            void __cdecl ArrowHoverNoop(void*) {}

            // A map without a briefing hides the button instead of greying it.
            void SetButtonEnabled(bool enabled)
            {
                State& s = g_State;
                if (!s.button)
                    return;
                VirtualSetActive(s.button, enabled);
            }

            // ---- per-frame tick (overlay view slot 13) ----

            void Tick()
            {
                State& s = g_State;
                if (!g_Active || !ScreenIsLive())
                    return;

                if (s.closePending)
                {
                    s.closePending = false;
                    CloseOverlay(L"Back button");
                }

                // The overlay was hidden at build; if anything shows it again
                // while closed, hide it once more so it cannot swallow clicks.
                if (!s.open && ViewInputActive(s.overlay))
                {
                    HideOverlay();
                    if (!s.hiddenOnce)
                    {
                        s.hiddenOnce = true;
                        Log(L"[LOBBYBRIEF] overlay was re-shown while closed; hidden again\n");
                    }
                }

                char map[kMapNameMax] = {};
                ReadMapFileSeh(s.screen, map, sizeof(map));
                if (s.mapKnown && s.mapFile == map)
                    return;
                s.mapKnown = true;
                s.mapFile = map;
                s.stem = Policy::MissionStemFromMapFile(s.mapFile);
                s.hasBriefing = Policy::HasBriefing(s.stem, ResourceExists);
                SetButtonEnabled(s.hasBriefing);
                Log(L"[LOBBYBRIEF] map '%hs': %ls\n", map,
                    s.hasBriefing ? L"briefing available" : (map[0] ? L"no .des, button hidden" : L"no map yet, button hidden"));

                if (s.open && (s.stem != s.shownStem || !s.hasBriefing))
                {
                    if (s.hasBriefing)
                        LookUpCampaignEntry(s.stem);
                    if (!s.hasBriefing || !LoadPages(s.stem))
                    {
                        CloseOverlay(L"map changed to one without a briefing");
                    }
                    else
                    {
                        ApplyCampaignLook(s.stem);
                        s.loadedImage.clear();
                        ShowPage(1);
                        Log(L"[LOBBYBRIEF] map changed while open; showing %hs\n", s.stem.c_str());
                    }
                }
            }

            bool TickGuarded(DWORD& code)
            {
                code = 0;
                __try
                {
                    Tick();
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    code = GetExceptionCode();
                    return false;
                }
            }

            void __fastcall OverlayUpdate(void* self, void* /*edx*/)
            {
                g_ViewUpdate(self);
                if (self != g_State.overlay)
                    return;
                DWORD code = 0;
                if (!TickGuarded(code) && !g_TickFaultLogged)
                {
                    g_TickFaultLogged = true;
                    Log(L"[LOBBYBRIEF] tick faulted (0x%08X)\n", code);
                }
            }

            void* __fastcall OverlayDeletingDtor(void* self, void* /*edx*/, unsigned flags)
            {
                // The screen frees its children as it closes; every widget
                // pointer kept here goes with it.
                if (self == g_State.overlay)
                    g_State = State();
                return g_ViewDtor(self, flags);
            }

            // ---- lobby vtable slots 2, 4, 5 ----

            FnChar g_OrigChar = nullptr;
            FnKeyPressed g_OrigKeyPressed = nullptr;
            FnKeyReleased g_OrigKeyReleased = nullptr;

            bool OpenOn(void* screen)
            {
                return g_State.open && screen == g_State.screen && ScreenIsLive();
            }

            uint8_t __fastcall CharHook(void* self, void* /*edx*/, uint32_t ch)
            {
                // While the overlay is open, typing must not reach the chat entry.
                if (OpenOn(self))
                    return 1;
                return g_OrigChar(self, ch);
            }

            uint8_t __fastcall KeyPressedHook(void* self, void* /*edx*/, uint32_t key, uint32_t mods, uint32_t repeat)
            {
                if (!OpenOn(self))
                {
                    if (key == kVkEscape && self == g_State.screen)
                    {
                        // A held Esc that closed the overlay keeps repeating;
                        // those repeats are ours too. A fresh press means the
                        // release was lost, so the next release is the lobby's.
                        if (repeat && g_State.swallowEscRelease)
                            return 1;
                        g_State.swallowEscRelease = false;
                    }
                    return g_OrigKeyPressed(self, key, mods, repeat);
                }
                switch (Policy::ActionForKey(key))
                {
                case Policy::KeyAction::Close:
                    CloseOverlay(L"Esc");
                    g_State.swallowEscRelease = true;
                    break;
                case Policy::KeyAction::Prev:
                    StepPage(-1);
                    break;
                case Policy::KeyAction::Next:
                    StepPage(1);
                    break;
                case Policy::KeyAction::ScrollUp:
                    ScrollUp(g_State.text);
                    break;
                case Policy::KeyAction::ScrollDown:
                    ScrollDown(g_State.text);
                    break;
                default:
                    break;
                }
                // Every key stops here while open (chat, map list, Enter).
                return 1;
            }

            uint8_t __fastcall KeyReleasedHook(void* self, void* /*edx*/, uint32_t key, uint32_t mods)
            {
                if (OpenOn(self))
                {
                    if (key == kVkEscape)
                        CloseOverlay(L"Esc");
                    return 1;
                }
                // The release of the Esc that closed the overlay is ours too.
                if (key == kVkEscape && g_State.swallowEscRelease && self == g_State.screen)
                {
                    g_State.swallowEscRelease = false;
                    return 1;
                }
                return g_OrigKeyReleased(self, key, mods);
            }

            // ---- build (stock screen observer, inside the factory call) ----

            void* MakeTextBlock(void* overlay, const char* name, const Shell::Rect& r, void(__cdecl* onUp)(),
                                void(__cdecl* onDown)())
            {
                void* memory = g_GameNew(kScrollingTextBlockSize);
                if (!memory)
                    return nullptr;
                std::memset(memory, 0, kScrollingTextBlockSize);
                void* block = reinterpret_cast<FnScrollingTextBlockCtor>(static_cast<uintptr_t>(g_TextCtorAddr))(
                    memory, 0, name, r.x, r.y, r.w, r.h, onUp, onDown, Shell::kControlFlags, overlay);
                if (block)
                {
                    // The block starts at text scale 0.75; the reflow and the stride probe
                    // both apply it, so pages skip lines (Docs/DATABASE_SCREEN.md, "Briefing
                    // scrolling"). 1.0 makes them agree.
                    reinterpret_cast<FnSetTextScale>(static_cast<uintptr_t>(g_SetTextScaleAddr))(block, 1.0f);
                    g_BzrFn_AddChild(overlay, block, 0);
                }
                return block;
            }

            // Overlay view first in the screen's child list (AddChild's third
            // argument inserts before that child, FUN_007D2110).
            void* MakeOverlay(uint8_t* screen, void* middle)
            {
                void* first = nullptr;
                void* begin = nullptr;
                void* end = nullptr;
                if (ReadPointerSeh(screen, kUiChildBegin, begin) && ReadPointerSeh(screen, kUiChildEnd, end) &&
                    begin && begin != end)
                    ReadPointerSeh(begin, 0, first);

                void* memory = g_GameNew(kUiViewSize);
                if (!memory)
                    return nullptr;
                std::memset(memory, 0, kUiViewSize);
                void* overlay = g_BzrFn_OverlayCtor(memory, "OpenShimLobbyBrief", kOverlayRect.x, kOverlayRect.y,
                                                    kOverlayRect.w, kOverlayRect.h, Shell::kControlFlags, middle, 0);
                if (!overlay)
                    return nullptr;
                if (*reinterpret_cast<uintptr_t*>(overlay) != g_UiViewVtable)
                {
                    Log(L"[LOBBYBRIEF] overlay view has an unexpected class; not built\n");
                    // Unknown class means an unknown dtor layout: leak this
                    // one view on a should-never-happen path rather than run
                    // the cUI_View dtor on an object that may not be one.
                    return nullptr;
                }
                // No texture on the overlay root: a textureless view draws
                // nothing, so the lobby's stock backdrop (the shared Top
                // Screen background and borders, as on the SP briefing
                // screen) shows around the centre backdrop panel. The
                // solid blackui quad this carried before painted the
                // full-width overlay rect black around the panels
                // (coop test 2026-12-12, #6).
                g_BzrFn_AddChild(screen, overlay, static_cast<int>(reinterpret_cast<intptr_t>(first)));
                *reinterpret_cast<uintptr_t*>(overlay) = reinterpret_cast<uintptr_t>(&g_OverlayVtable[1]);
                return overlay;
            }

            // The planet spin view, as the SP screen's "movie": a plain
            // cUI_View at the movie rect (briefing_pages.cpp MakeView).
            void* MakeMovieView(void* overlay)
            {
                if (!g_PlanetBound)
                    return nullptr;
                void* memory = g_GameNew(kUiViewSize);
                if (!memory)
                    return nullptr;
                std::memset(memory, 0, kUiViewSize);
                void* view = g_BzrFn_OverlayCtor(memory, "OpenShimLobbyBrief_Movie", kImageRect.x, kImageRect.y,
                                                 kImageRect.w, kImageRect.h, Shell::kControlFlags, overlay, 0);
                if (view)
                    g_BzrFn_AddChild(overlay, view, 0);
                return view;
            }

            // The shell scales by client height and centres the 1440 design
            // width, so a wider window shows (w*1080/h - 1440)/2 more design
            // units on each side.
            Shell::Rect BackRect()
            {
                Shell::Rect r = kBackRect;
                float width = 0.0f, height = 0.0f;
                if (Shell::ClientSize(width, height) && height > 0.0f)
                {
                    const float margin = (width * 1080.0f / height - 1440.0f) * 0.5f;
                    if (margin > 0.0f && margin < kPadX)
                        r.x -= margin;
                }
                r.x += kPadX;
                return r;
            }

            // The visible design width (see BackRect), in overlay space.
            Shell::Rect BackdropRect()
            {
                float margin = 0.0f, width = 0.0f, height = 0.0f;
                if (Shell::ClientSize(width, height) && height > 0.0f)
                    margin = (width * 1080.0f / height - 1440.0f) * 0.5f;
                if (margin < 0.0f)
                    margin = 0.0f;
                if (margin > kPadX)
                    margin = kPadX;
                return Shell::Rect{ kPadX - margin, 0.0f, 1440.0f + 2.0f * margin, 1080.0f };
            }

            void BuildOnScreen(uint8_t* screen)
            {
                void* middle = nullptr;
                if (!ReadPointerSeh(screen, kScreenMiddleOverlay, middle) || !middle)
                {
                    Log(L"[LOBBYBRIEF] lobby screen has no Middle_Overlay; not built\n");
                    return;
                }

                State s;
                s.screen = screen;
                g_State = s;
                g_State.button = Shell::AddButton(middle, middle, "OpenShimLobbyBrief_Button", kButtonRect,
                    ShimText("openshim_ui:lobbybrief_button", "Briefing"), kLobbySkin, 1.0f, 0.0f, &OnBriefingClicked);
                if (!g_State.button)
                {
                    g_State = State();
                    Log(L"[LOBBYBRIEF] Briefing button not built\n");
                    return;
                }
                void* overlay = MakeOverlay(screen, middle);
                if (!overlay)
                {
                    VirtualSetActive(g_State.button, false);
                    g_State = State();
                    Log(L"[LOBBYBRIEF] overlay not built; Briefing button hidden\n");
                    return;
                }
                g_State.overlay = overlay;
                g_State.backdrop = Shell::AddPanel(overlay, overlay, "OpenShimLobbyBrief_Backdrop", BackdropRect(),
                                                   kBackdropTexture, Shell::kControlFlags);
                g_State.background = Shell::AddPanel(overlay, overlay, "OpenShimLobbyBrief_Background",
                                                     kBackgroundRect, kBackgroundTexture, Shell::kControlFlags);
                g_State.image = Shell::AddPanel(overlay, overlay, "OpenShimLobbyBrief_Image", kImageRect, nullptr,
                                                Shell::kControlFlags);
                g_State.movie = MakeMovieView(overlay);
                g_State.title = Shell::AddLabel(overlay, overlay, "OpenShimLobbyBrief_Title", kTitleRect, "");
                g_State.text = MakeTextBlock(overlay, "OpenShimLobbyBrief_Text", kTextRect, &OnScrollUpClicked,
                                             &OnScrollDownClicked);
                g_State.sidebar = MakeTextBlock(overlay, "OpenShimLobbyBrief_Sidebar", kSidebarRect,
                                                &OnSidebarUpClicked, &OnSidebarDownClicked);
                g_State.pageLabel = Shell::AddLabel(overlay, overlay, "OpenShimLobbyBrief_Page", kPageRect, "");
                g_State.prev = Shell::AddButton(overlay, overlay, "OpenShimLobbyBrief_Prev", kPrevRect, "",
                                                kUpArrowSkin, 1.0f, 0.0f, &OnPrevClicked, &ArrowHoverNoop);
                g_State.next = Shell::AddButton(overlay, overlay, "OpenShimLobbyBrief_Next", kNextRect, "",
                                                kDownArrowSkin, 1.0f, 0.0f, &OnNextClicked, &ArrowHoverNoop);
                g_State.back = Shell::AddButton(overlay, overlay, "OpenShimLobbyBrief_Back", BackRect(),
                    ShimText("openshim_ui:back", "Back"), Shell::kSkinTopCorner, 1.0f, kBackTextOffset,
                    &OnBackClicked);

                if (!g_State.text || !g_State.back)
                {
                    // What was built belongs to the screen; keep it hidden and inert.
                    HideOverlay();
                    VirtualSetActive(g_State.button, false);
                    void* keepOverlay = g_State.overlay;
                    g_State = State();
                    g_State.overlay = keepOverlay; // the dtor hook still matches it
                    Log(L"[LOBBYBRIEF] overlay widgets not built; Briefing button hidden\n");
                    return;
                }

                const void* content[] = { g_State.background, g_State.title, g_State.text, g_State.sidebar,
                                          g_State.image, g_State.movie, g_State.pageLabel, g_State.prev, g_State.next,
                                          g_State.back };
                for (const void* widget : content)
                    SetZ(const_cast<void*>(widget), kContentZ);
                SetZ(g_State.background, kBackgroundZ); // the centre panel under the rest
                SetZ(g_State.backdrop, kBackdropZ);     // the shell photo under the panel
                SetZ(overlay, kOverlayZ); // re-applies every child's z on top

                HideOverlay();
                SetButtonEnabled(false);
                Tick();
                Log(L"[LOBBYBRIEF] Briefing button and overlay built\n");
            }

            bool ShouldEnable();

            void OnCreateScreenBuilt(void* screen)
            {
                if (!g_Active || !screen || !ShouldEnable())
                    return;
                if (*static_cast<uintptr_t*>(screen) != g_CreateVtable)
                {
                    Log(L"[LOBBYBRIEF] stock screen 0xF is not cUI_Multiplayer_Create; not built\n");
                    return;
                }
                BuildOnScreen(static_cast<uint8_t*>(screen));
            }

            bool ShouldEnable()
            {
                // The env kill switch wins; otherwise [Features] LobbyBriefing
                // (default on), read each time a lobby is built.
                if (EnvFlagEnabled("OPENSHIM_DISABLE_LOBBY_BRIEFING"))
                    return false;
                bool enabled = true;
                return !TryGetUserConfigBool("Features", "LobbyBriefing", enabled) || enabled;
            }

            bool SlotHolds(uintptr_t slot, uint32_t expected)
            {
                __try
                {
                    return *reinterpret_cast<const uint32_t*>(slot) == expected;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }
        }

        void InstallLobbyBriefingIfPossible()
        {
            if (g_Active || g_GaveUp)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_LOBBY_BRIEFING"))
            {
                g_GaveUp = true;
                Log(L"[LOBBYBRIEF] disabled by OPENSHIM_DISABLE_LOBBY_BRIEFING\n");
                return;
            }
            // Shared UI bindings resolve later on some launches; ask again next
            // time rather than letting the shell-screen binder give up for good.
            if (!g_BzrFn_ButtonCtor || !g_BzrFn_LabelCtor || !g_BzrFn_OverlayCtor || !g_BzrFn_AddChild ||
                !g_BzrFn_UiSetActive || !g_BzrFn_SetOnClick || !g_BzrFn_SetOnHover || !g_BzrFn_SetTextureOff ||
                !g_BzrFn_SetTextureOver || !g_BzrFn_SetTextureOn || !g_BzrFn_SetButtonLabel)
                return;

            g_GaveUp = true; // every early return below is final
            const HookEngine::EngineRow rows[] = {
                { "MultiplayerCreateVtable", &g_CreateVtable },
                { "MultiCreateScreenSlot", &g_ScreenSlot },
                { "UiViewVtable", &g_UiViewVtable },
                { "MultiCreateKeyPressed", &g_KeyPressedAddr },
                { "MultiCreateChar", &g_CharAddr },
                { "UiViewKeyReleased", &g_KeyReleasedAddr },
                { "ScrollingTextBlockCtor", &g_TextCtorAddr },
                { "ScrollingTextBlockSetText", &g_SetTextAddr },
                { "ScrollingTextBlockSetTextScale", &g_SetTextScaleAddr },
                { "ScrollingTextBlockScrollUp", &g_ScrollUpAddr },
                { "ScrollingTextBlockScrollDown", &g_ScrollDownAddr },
                { "UiViewSetZOrder", &g_SetZAddr },
                { "UiButtonSetEnabled", &g_SetEnabledAddr },
                { "AnyNationLobbyRecord", &g_RecordAddr },
                { "MapComponentSelectedEntry", &g_SelectedEntryAddr },
            };
            if (!HookEngine::BindEngineRows("Lobby briefing", rows))
                return;
            if (!VtableTypeNameMatches(g_CreateVtable, kCreateRtti) || !VtableTypeNameMatches(g_UiViewVtable, kViewRtti))
            {
                Log(L"[LOBBYBRIEF] vtable RTTI mismatch; lobby briefing off\n");
                return;
            }
            const HookEngine::EngineRow planetRows[] = {
                { "UiTextBlockSetColour", &g_SetColourAddr },
                { "UiViewLoadMovie", &g_LoadMovieAddr },
                { "UiViewPlayMovie", &g_PlayMovieAddr },
            };
            g_PlanetBound = HookEngine::BindEngineRows("Lobby briefing planet", planetRows);
            if (!g_PlanetBound)
                Log(L"[LOBBYBRIEF] planet video/colour rows unresolved; no planet video or text tint\n");
            HMODULE crt = GetModuleHandleW(L"MSVCR120.dll");
            g_GameNew = crt ? reinterpret_cast<FnGameNew>(GetProcAddress(crt, "??2@YAPAXI@Z")) : nullptr;
            // The page reader binds DescriptionFileLoad, Music::ResourceSize
            // and the Ogre image lookup (des_reader.cpp).
            if (!DesReader::Bind() || !g_GameNew)
            {
                Log(L"[LOBBYBRIEF] page reader or game allocator unresolved; lobby briefing off\n");
                return;
            }

            // The overlay view's own vtable: cUI_View's with the dtor and the
            // per-frame update replaced.
            const uintptr_t* stock = reinterpret_cast<const uintptr_t*>(static_cast<uintptr_t>(g_UiViewVtable));
            g_OverlayVtable[0] = stock[-1];
            std::memcpy(&g_OverlayVtable[1], stock, sizeof(uintptr_t) * kUiViewVtableSlots);
            g_ViewDtor = reinterpret_cast<FnDeletingDtor>(stock[kSlotDeletingDtor]);
            g_ViewUpdate = reinterpret_cast<FnUpdate>(stock[kSlotUpdate]);
            g_OverlayVtable[1 + kSlotDeletingDtor] = reinterpret_cast<uintptr_t>(&OverlayDeletingDtor);
            g_OverlayVtable[1 + kSlotUpdate] = reinterpret_cast<uintptr_t>(&OverlayUpdate);

            // All three lobby slots must still hold the stock handlers before
            // any is written.
            const uintptr_t charSlot = g_CreateVtable + kSlotChar * sizeof(void*);
            const uintptr_t pressedSlot = g_CreateVtable + kSlotKeyPressed * sizeof(void*);
            const uintptr_t releasedSlot = g_CreateVtable + kSlotKeyReleased * sizeof(void*);
            if (!SlotHolds(charSlot, g_CharAddr) || !SlotHolds(pressedSlot, g_KeyPressedAddr) ||
                !SlotHolds(releasedSlot, g_KeyReleasedAddr))
            {
                Log(L"[LOBBYBRIEF] lobby vtable slots 2/4/5 are not stock; lobby briefing off\n");
                return;
            }
            if (!Shell::ObserveStockScreen(kCreateScreenId, &OnCreateScreenBuilt))
            {
                Log(L"[LOBBYBRIEF] shell screen factory unavailable; lobby briefing off\n");
                return;
            }
            g_OrigChar = reinterpret_cast<FnChar>(static_cast<uintptr_t>(g_CharAddr));
            g_OrigKeyPressed = reinterpret_cast<FnKeyPressed>(static_cast<uintptr_t>(g_KeyPressedAddr));
            g_OrigKeyReleased = reinterpret_cast<FnKeyReleased>(static_cast<uintptr_t>(g_KeyReleasedAddr));
            if (!WritePointerValue(charSlot, reinterpret_cast<void*>(&CharHook)) ||
                !WritePointerValue(pressedSlot, reinterpret_cast<void*>(&KeyPressedHook)) ||
                !WritePointerValue(releasedSlot, reinterpret_cast<void*>(&KeyReleasedHook)))
            {
                // The hooks pass through while the overlay is closed, and it
                // never opens without g_Active, so a partial write is inert.
                Log(L"[LOBBYBRIEF] could not write the lobby vtable slots; lobby briefing off\n");
                return;
            }
            g_Active = true;
            g_GaveUp = false;
            Log(L"[LOBBYBRIEF] installed (lobby vtable slots 2/4/5, stock screen 0xF observer)\n");
        }
    }
}
