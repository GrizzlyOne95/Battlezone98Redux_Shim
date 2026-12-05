// database_screen.cpp
// BZR Open Shim - the single-player Database screen (Docs/DATABASE_SCREEN.md):
// a DATABASE button on the stock Single Player screen opens an OpenShim shell
// screen with faction tabs on the left, a paged entry list under them, and the
// selected entry on the right. Back and Esc return to Single Player.
//
// Content: resources/database/oshdb.cfg, embedded in the DLL; an oshdb.cfg
// the game's file system finds (the enabled mod, e.g. Campaign Reimagined)
// merges over it (DatabasePolicy::MergeContent). Units show their .inf header
// and live ODF stats; the Briefings tab shows each mission's .des pages
// through the lobby Briefing overlay's reader (des_reader.cpp).
//
// Engine sites: no new addresses. The button rides the stock-screen observer
// (ShellScreens::ObserveStockScreen) for shell screen 2; files are read with
// the PathBlock::ReadFile row; the text block uses the ScrollingTextBlock rows
// the lobby overlay already binds.
//
// Widgets can only be created inside the build call (bans_screen.cpp), so the
// tab buttons, list rows and page buttons are built once and re-texted.

#include <Windows.h>
#include <Psapi.h>
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "database_policy.h"
#include "database_content_resources.h"
#include "des_reader.h"
#include "engine_globals.h"
#include "hook_engine.h"
#include "lobby_briefing_policy.h"
#include "ogre_runtime.h"
#include "openshim_l10n_text.h"
#include "patcher.h"
#include "shell_screens.h"
#include "ui_decor.h"

#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

using BZROpenShim::L10n::ShimText;
using BZROpenShim::L10n::ShimFormat;

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Db = DatabasePolicy;
            namespace Brief = LobbyBriefingPolicy;
            namespace Shell = ShellScreens;

            // ---- stock Single Player screen (cUI_SinglePlayer) ----
            // Shell factory case 2 (FUN_007c7ad0 lines 88-107): operator_new(0x180)
            // then the ctor FUN_007bf440. Its vtable (0x008A0350, stored at
            // 0x007BF489) carries the RTTI name below; it is checked on the live
            // object, so no address row is needed.
            constexpr uint32_t kSinglePlayerScreenId = 2;
            constexpr char kSinglePlayerRtti[] = ".?AVcUI_SinglePlayer@@";
            // Middle_Overlay (0,0,1440,1080, flags 0x60): FUN_007bf440 stores it
            // at +0x14C (decompile `param_1[0x53] = local_4bc`; GOG exe
            // 0x007BF5A8 `mov [eax+0x14c], ecx`).
            constexpr size_t kSpMiddleOverlay = 0x14C;
            // Training prompt: FUN_007bf440 lines 63-66 store FUN_004894f0()'s
            // result at +0x17C (GOG exe 0x007BF4D5 `mov [ecx+0x17c], al`), and
            // line 132 builds the normal screen only when it is zero; otherwise
            // the screen offers the training missions instead. No button then.
            constexpr size_t kSpTrainingPrompt = 0x17C;

            // ---- DATABASE button position: MOVE IT HERE ----
            // Design space 1440x1080 of the Single Player Middle_Overlay. Top
            // centre: the stock Red Odyssey button is 369x68 with the same
            // tomnoff skin at bottom centre (y 1012); this mirrors it at the top,
            // between the top-corner Back (x 0..342) and Campaign buttons and
            // above the posters video (y 85). x = (1440 - 369) / 2.
            const Shell::Rect kDatabaseButtonRect{ 535.5f, 4.0f, 369.0f, 68.0f };

            // ---- Database screen layout (1440x1080 design space) ----
            // These rects mirror DATABASE_LAYOUT in
            // resources/ui/custom_widgets/mkscreens.py, which paints the
            // boxes, tab slots, row wells and footer slots into
            // osh_database_center.png. Change both together.
            constexpr const char* kPanelTexture = "osh_database_center.png";
            const Shell::Rect kTitleRect{ 470.0f, 132.0f, 500.0f, 56.0f };
            constexpr size_t kMaxTabs = 7;
            // Seven slots span the list box left edge to the detail box right edge (x 228..1212).
            constexpr float kTabX = 228.0f, kTabY = 236.0f, kTabW = 132.0f, kTabH = 40.0f, kTabPitch = 142.0f;
            constexpr size_t kRowsPerPage = 14;
            constexpr float kRowX = 244.0f, kRowY = 300.0f, kRowW = 368.0f, kRowH = 36.0f, kRowPitch = 40.0f;
            constexpr size_t kMaxRowChars = 30;  // fits the 368 px well
            constexpr size_t kMaxTabChars = 12;  // fits the 132 px slot
            const Shell::Rect kListPrevRect{ 244.0f, 872.0f, 110.0f, 36.0f };
            const Shell::Rect kListNextRect{ 518.0f, 872.0f, 110.0f, 36.0f };
            const Shell::Rect kListPageRect{ 358.0f, 872.0f, 156.0f, 36.0f };
            const Shell::Rect kDetailTitleRect{ 660.0f, 292.0f, 536.0f, 36.0f };
            // 260x260 square, reserved for a later 3D preview. Pictures are
            // letterboxed inside it (see ShowImage).
            const Shell::Rect kImageRect{ 798.0f, 346.0f, 260.0f, 260.0f };
            // Loading-screen pictures are wide. UNVERIFIED aspect (no size
            // query exists); 16:9 is assumed, so a 4:3 picture is slightly
            // squeezed until the real size is read.
            constexpr float kPictureAspect = 16.0f / 9.0f;
            const Shell::Rect kTextRect{ 660.0f, 618.0f, 536.0f, 240.0f };
            const Shell::Rect kPagePrevRect{ 660.0f, 872.0f, 110.0f, 36.0f };
            const Shell::Rect kPageNextRect{ 1086.0f, 872.0f, 110.0f, 36.0f };
            const Shell::Rect kPageLabelRect{ 774.0f, 872.0f, 308.0f, 36.0f };
            const Shell::Rect kBackRect{ 0.0f, 0.0f, 342.0f, 77.0f };
            constexpr float kBackTextOffset = 28.0f;
            // Selected tab / row highlight: a tinted quad behind the buttons
            // (SLOT_PRESS and SLOT_HOVER of mkscreens.py).
            constexpr const char* kHighlightTexture = "osh_preview_white.png";
            constexpr uint32_t kTabHighlightColour = 0xFF005400; // as the row: brighter greens hide the caption
            constexpr uint32_t kRowHighlightColour = 0xFF005400;
            // Fallback skins when the painted art is not deployed.
            const Shell::ButtonSkin kStockTabSkin{ "MultiplayerModeButton_off.png", "MultiplayerModeButton_over.png",
                                                   "MultiplayerModeButton_on.png" };
            const Shell::ButtonSkin kStockRowSkin{ nullptr, "optionhv.png", "optionck.png" };
            // Flat hover / click skins over slots and wells painted in the panel.
            const Shell::ButtonSkin kToolSkin{ nullptr, "osh_tool_hv.png", "osh_tool_ck.png" };

            // cUI_ScrollingTextBlock (ctor 0x007CD8D0), as lobby_briefing.cpp.
            constexpr size_t kScrollingTextBlockSize = 0x295C;
            constexpr size_t kScrollDownArrow = 0x2954;
            constexpr size_t kScrollPosition = 0x2958;
            constexpr float kTextScale = 1.0f;
            constexpr int kTextColour = 3;  // green, the stock briefing text colour

            constexpr int kFileReadMax = 1024 * 1024;

            using FnScrollingTextBlockCtor = void*(__thiscall*)(void* self, char flag, const char* name,
                                                               float x, float y, float w, float h,
                                                               void(__cdecl* onPageUp)(), void(__cdecl* onPageDown)(),
                                                               uint32_t flags, void* parent);
            using FnSetText = void(__thiscall*)(void* block, const char* text, int colourIndex);
            using FnScroll = void(__thiscall*)(void* block);
            using FnSetTextScale = void(__thiscall*)(void* block, float scale);
            using FnGameNew = void*(__cdecl*)(size_t size);
            using FnReadFile = int(__cdecl*)(const char* name, int* size, void* buffer, int capacity);

            bool g_Active = false;
            bool g_GaveUp = false;
            uint32_t g_TextCtorAddr = 0, g_SetTextAddr = 0, g_SetTextScaleAddr = 0, g_ScrollUpAddr = 0, g_ScrollDownAddr = 0;
            FnGameNew g_GameNew = nullptr;
            FnReadFile g_ReadFile = nullptr;

            // The Single Player screen the button was last built on. The button
            // is its child, so a click always comes while it is live.
            void* g_SpScreen = nullptr;

            // ---- list model ----

            enum class EntryKind
            {
                Unit,
                Relic,
                Mission,
                Other,
            };

            struct Entry
            {
                EntryKind kind = EntryKind::Other;
                const Db::Section* section = nullptr;
                std::string caption;
                std::string mission;  // Mission: the .des stem
            };

            struct Ui
            {
                std::array<void*, kMaxTabs> tabs{};
                std::array<void*, kRowsPerPage> rows{};
                void* listPrev = nullptr;
                void* listNext = nullptr;
                void* listPage = nullptr;
                void* tabQuad = nullptr;
                void* rowQuad = nullptr;
                void* detailTitle = nullptr;
                void* image = nullptr;
                void* text = nullptr;
                void* pagePrev = nullptr;
                void* pageNext = nullptr;
                void* pageLabel = nullptr;
            };

            struct State
            {
                Db::Content content;
                std::vector<const Db::Section*> tabs;
                size_t tab = 0;
                std::vector<Entry> entries;
                size_t listPage = 0;
                int selected = -1;
                // Briefing pages of the selected mission.
                std::vector<std::string> pages;
                std::vector<std::string> pageImages;
                int page = 1;
                std::string loadedImage;
                std::map<std::string, Db::InfHeader> infCache;
                std::map<std::string, std::string> weaponNames;
                std::map<std::string, std::string> unitNames;
                // Relic .inf text by ODF: found flag and the raw text.
                std::map<std::string, std::pair<bool, std::string>> relicInfs;
                Ui ui;
            };
            State g_State;

            // ---- file reads ----

            bool SafeReadFile(const char* name, int& size, void* buffer, int capacity)
            {
                __try
                {
                    return g_ReadFile(name, &size, buffer, capacity) != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // The game's own file read, so mod and packed files resolve as the
            // game loads them. Same two-attempt contract as kill_ticker.cpp: a
            // loose file reports its size before failing on a short buffer.
            bool ReadGameText(const std::string& file, std::string& out)
            {
                out.clear();
                if (!g_ReadFile || file.empty())
                    return false;
                // Absent files never reach the engine read (it logs a miss).
                const size_t known = DesReader::ResourceSize(file);
                if (known == 0)
                    return false;
                const size_t capacity = known <= static_cast<size_t>(kFileReadMax) ? known + 1
                                                                                  : static_cast<size_t>(kFileReadMax);
                std::vector<char> buffer(capacity);
                for (int attempt = 0; attempt < 2; ++attempt)
                {
                    int size = 0;
                    if (SafeReadFile(file.c_str(), size, buffer.data(), static_cast<int>(buffer.size())) &&
                        size > 0 && static_cast<size_t>(size) <= buffer.size())
                    {
                        out.assign(buffer.data(), static_cast<size_t>(size));
                        return true;
                    }
                    const int retry = size > static_cast<int>(buffer.size()) ? size : 0;
                    if (attempt > 0 || retry <= 0 || retry > kFileReadMax)
                        break;
                    buffer.resize(static_cast<size_t>(retry));
                }
                Log(L"[DATABASE] could not read %hs (%zu bytes; cap %d)\n", file.c_str(), known, kFileReadMax);
                return false;
            }

            bool ReadEmbeddedContent(std::string& out)
            {
                HMODULE module = nullptr;
                if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                        reinterpret_cast<LPCSTR>(&g_State), &module))
                    return false;
                HRSRC resource = FindResourceA(module, MAKEINTRESOURCEA(IDR_OPENSHIM_DATABASE_CONTENT), RT_RCDATA);
                HGLOBAL loaded = resource ? LoadResource(module, resource) : nullptr;
                const void* data = loaded ? LockResource(loaded) : nullptr;
                const DWORD size = resource ? SizeofResource(module, resource) : 0;
                if (!data || size == 0)
                    return false;
                out.assign(static_cast<const char*>(data), size);
                return true;
            }

            void LogErrors(const char* source, const std::vector<std::string>& errors)
            {
                for (const std::string& e : errors)
                    Log(L"[DATABASE] %hs %hs\n", source, e.c_str());
            }

            // Stock content, with a mod's oshdb.cfg merged over it.
            Db::Content LoadContent()
            {
                std::string text;
                std::vector<std::string> errors;
                Db::Content stock;
                if (ReadEmbeddedContent(text))
                    stock = Db::ParseContent(text, &errors);
                else
                    Log(L"[DATABASE] embedded content missing; only a mod's %hs can fill the screen\n",
                        Db::kContentFileName);
                LogErrors("embedded content", errors);

                if (!ReadGameText(Db::kContentFileName, text))
                    return stock;
                errors.clear();
                const Db::Content override = Db::ParseContent(text, &errors);
                LogErrors("override", errors);
                Log(L"[DATABASE] %hs from the game file system merged (%zu sections)\n", Db::kContentFileName,
                    override.sections.size());
                std::vector<std::string> warnings;
                const Db::Content merged = Db::MergeContent(stock, override, &warnings);
                LogErrors("override", warnings);
                return merged;
            }

            const Db::InfHeader& InfFor(const std::string& odf)
            {
                auto found = g_State.infCache.find(odf);
                if (found != g_State.infCache.end())
                    return found->second;
                std::string text;
                Db::InfHeader header;
                if (ReadGameText(odf + ".inf", text))
                    header = Db::ParseInfHeader(text);
                return g_State.infCache.emplace(odf, header).first->second;
            }

            const std::pair<bool, std::string>& RelicInfFor(const std::string& odf)
            {
                auto found = g_State.relicInfs.find(odf);
                if (found != g_State.relicInfs.end())
                    return found->second;
                std::string text;
                const bool ok = ReadGameText(odf + ".inf", text);
                return g_State.relicInfs.emplace(odf, std::make_pair(ok, text)).first->second;
            }

            // [GameObjectClass] unitName of an ODF, for units with no .inf header.
            std::string OdfUnitName(const std::string& odf)
            {
                auto found = g_State.unitNames.find(odf);
                if (found != g_State.unitNames.end())
                    return found->second;
                std::string text;
                std::string name;
                if (ReadGameText(odf + ".odf", text))
                    name = Db::ParseOdf(text).Get("GameObjectClass", "unitName");
                g_State.unitNames.emplace(odf, name);
                return name;
            }

            std::string WeaponName(const std::string& weaponOdf)
            {
                auto found = g_State.weaponNames.find(weaponOdf);
                if (found != g_State.weaponNames.end())
                    return found->second;
                std::string text;
                std::string name;
                if (ReadGameText(weaponOdf + ".odf", text))
                    name = Db::ParseOdf(text).Get("WeaponClass", "wpnName");
                g_State.weaponNames.emplace(weaponOdf, name);
                return name;
            }

            // ---- widgets ----

            // Cuts to `maxChars` bytes with "...", never inside a UTF-8 sequence.
            std::string CutText(const std::string& text, size_t maxChars)
            {
                if (text.size() <= maxChars)
                    return text;
                size_t cut = maxChars - 3;
                while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
                    --cut;  // text[cut] is a continuation byte: back up to its lead byte
                return text.substr(0, cut) + "...";
            }

            void SetShown(void* view, bool shown)
            {
                if (view && g_BzrFn_UiSetActive)
                    g_BzrFn_UiSetActive(view, shown ? 1 : 0);
            }

            void SetCaption(void* button, const std::string& text)
            {
                if (button && g_BzrFn_SetButtonLabel)
                    g_BzrFn_SetButtonLabel(button, text.c_str());
            }

            void SetLabel(void* label, const std::string& text)
            {
                if (label)
                    Shell::SetLabelText(label, text.c_str());
            }

            void SetDetailText(const std::string& text)
            {
                if (g_State.ui.text)
                    reinterpret_cast<FnSetText>(static_cast<uintptr_t>(g_SetTextAddr))(
                        g_State.ui.text, Brief::ClipPageText(text).c_str(), kTextColour);
            }

            void ShowImage(const std::string& image)
            {
                State& s = g_State;
                if (image.empty() || !s.ui.image || !g_BzrFn_SetTextureOff || !DesReader::ImageExists(image))
                {
                    SetShown(s.ui.image, false);
                    return;
                }
                if (s.loadedImage != image)
                {
                    g_BzrFn_SetTextureOff(s.ui.image, image.c_str());
                    s.loadedImage = image;
                    // Letterbox inside the square so the picture is never stretched.
                    const float h = kImageRect.w / kPictureAspect;
                    Shell::SetPanelRectColor(s.ui.image,
                        { kImageRect.x, kImageRect.y + (kImageRect.h - h) * 0.5f, kImageRect.w, h }, 0xFFFFFFFF);
                }
                SetShown(s.ui.image, true);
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

            bool ReadByteSeh(const void* object, size_t offset, uint8_t& out)
            {
                out = 0;
                __try
                {
                    out = static_cast<const uint8_t*>(object)[offset];
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool ViewInputActive(void* widget)
            {
                uint8_t active = 0;
                return widget && ReadByteSeh(widget, kUiViewInputActiveOffset, active) && active != 0;
            }

            void __cdecl OnScrollUp()
            {
                void* block = g_State.ui.text;
                if (!block)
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

            void __cdecl OnScrollDown()
            {
                void* block = g_State.ui.text;
                void* arrow = nullptr;
                // The down arrow is shown only while there is more text below.
                if (block && ReadPointerSeh(block, kScrollDownArrow, arrow) && ViewInputActive(arrow))
                    reinterpret_cast<FnScroll>(static_cast<uintptr_t>(g_ScrollDownAddr))(block);
            }

            // ---- 3D unit preview (Docs/DATABASE_SCREEN.md "3D unit preview") ----
            // Reuses the stock MP vehicle picker's preview: a
            // cUI_VehiclePreviewWindow showing the "SniperTex" render target,
            // with a viewport on it in RenderGlobals +0x24 and the model built by
            // VehiclePreviewBuildModel into the single game SceneManager. The
            // screen is a shell screen, so no mission scene shares that manager.
            // Any fault turns the preview off for the session; the picture
            // square then shows the unit's picture as before.
            namespace Preview
            {
                // RenderGlobals members (FUN_0067d0c0 lines 7-19; FUN_0067ccf0 line 19).
                constexpr size_t kSceneManagerOff = 0x08, kCameraOff = 0x18, kPreviewViewportOff = 0x24;
                // SceneManager destroyAllEntities / destroyAllLights (FUN_0067d0c0 lines 7-8).
                constexpr size_t kSmDestroyAllEntities = 0x198, kSmDestroyAllLights = 0x140;
                // RenderTarget addViewport (+0x2C, the MP picker setup FUN_007a9590 line 152) and
                // removeViewport (+0x40, FUN_0067d0c0 line 17, FUN_007aa360 line 19).
                constexpr size_t kRtAddViewport = 0x2C, kRtRemoveViewport = 0x40;
                constexpr size_t kPreviewWindowSize = 0x144;  // operator_new size before the ctor
                // z order, material binding, viewport settings and mask copy FUN_007a9590
                // lines 145-161 (the picker also calls the shadow setup FUN_00680fe0; the
                // preview viewport has shadows off, so it is skipped).
                constexpr uint32_t kPreviewZ = 4, kVisibilityMask = 8;
                // Operand sites inside the bound functions, cross-checked against the data rows
                // (GOG exe: 0x0067D1DD node, 0x0067D23C entity, 0x0067D250 light, 0x0067D5D5 camera
                // distance in the build; 0x0067D0C4 RenderGlobals, 0x0067D157 render target in
                // RenderSceneTeardown; 0x007AA0E6 fade in the update).
                constexpr size_t kBuildNodeOperand = 0x5D, kBuildEntityOperand = 0xBC, kBuildLightOperand = 0xD0,
                                 kBuildDistanceOperand = 0x455, kTeardownGlobalsOperand = 0x04,
                                 kTeardownRtOperand = 0x97, kUpdateFadeOperand = 0xE6;

                using FnCtor = void*(__thiscall*)(void*, const char*, float, float, float, float, uint32_t, void*);
                using FnSetZ = void(__thiscall*)(void*, uint32_t);
                using FnBind = void(__thiscall*)(void*, const char*, const char*);
                using FnAddViewport = void*(__thiscall*)(void*, void*, int, float, float, float, float);
                using FnRemoveViewport = void(__thiscall*)(void*, int);
                using FnBuild = void(__cdecl*)(const char*, float, float, float);
                using FnVoid = void(__cdecl*)();
                using FnNodeDestroy = void(__cdecl*)(void*);
                using FnThis = void(__thiscall*)(void*);
                using FnFadeDtor = void*(__thiscall*)(void*, int);
                using FnGetZ = int(__thiscall*)(const void*);
                using FnSetClear = void(__thiscall*)(void*, bool, unsigned);
                using FnSetColour = void(__thiscall*)(void*, const float*);
                using FnSetBool = void(__thiscall*)(void*, bool);
                using FnSetMask = void(__thiscall*)(void*, unsigned);
                using FnGetBox = const float*(__thiscall*)(const void*);  // AxisAlignedBox: min[3], max[3], extent
                using FnSetPosition = void(__thiscall*)(void*, float, float, float);
                using FnGetFov = const float*(__thiscall*)(const void*);  // Radian: one float

                uint32_t g_CtorAddr = 0, g_SetZAddr = 0, g_BindAddr = 0, g_BuildAddr = 0, g_UpdateAddr = 0,
                         g_NodeDestroyAddr = 0, g_TeardownAddr = 0;
                uint32_t g_RtSlot = 0, g_NodeSlot = 0, g_EntitySlot = 0, g_LightSlot = 0, g_FadeSlot = 0,
                         g_DistanceSlot = 0;
                uintptr_t g_GlobalsSlot = 0;
                FnGetZ g_GetZ = nullptr;
                FnSetClear g_SetClear = nullptr;
                FnSetColour g_SetColour = nullptr;
                FnSetBool g_SetOverlays = nullptr, g_SetShadows = nullptr;
                FnSetMask g_SetMask = nullptr;
                FnGetBox g_GetBox = nullptr;
                FnSetPosition g_SetPosition = nullptr;
                FnGetFov g_GetFov = nullptr;

                bool g_Bound = false;
                bool g_Faulted = false;
                void* g_View = nullptr;   // child of the screen panel: the shell destroys it
                bool g_Ours = false;      // we added the +0x24 viewport
                bool g_HasModel = false;  // the node / entity / light slots hold our model
                bool g_Fitted = false;
                std::string g_Stem;
                unsigned g_Builds = 0;
                std::wstring g_LastDecision;

                template <typename T>
                T& At(uintptr_t address)
                {
                    return *reinterpret_cast<T*>(address);
                }

                // Change-only decision log: a line is written only when it differs from the last.
                void Decide(const wchar_t* fmt, ...)
                {
                    wchar_t line[512] = {};
                    va_list args;
                    va_start(args, fmt);
                    _vsnwprintf_s(line, _countof(line), _TRUNCATE, fmt, args);
                    va_end(args);
                    if (g_LastDecision == line)
                        return;
                    g_LastDecision = line;
                    Log(L"[DATABASE] preview %ls\n", line);
                }

                size_t PrivateKb()
                {
                    using FnInfo = BOOL(WINAPI*)(HANDLE, PROCESS_MEMORY_COUNTERS_EX*, DWORD);
                    static const FnInfo info = reinterpret_cast<FnInfo>(
                        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32GetProcessMemoryInfo"));
                    PROCESS_MEMORY_COUNTERS_EX counters{};
                    counters.cb = sizeof(counters);
                    if (!info || !info(GetCurrentProcess(), &counters, sizeof(counters)))
                        return 0;
                    return counters.PrivateUsage / 1024;
                }

                void RttiName(const void* object, char* buffer, size_t size)
                {
                    __try
                    {
                        const uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(object);
                        const uintptr_t locator = *reinterpret_cast<const uintptr_t*>(vtable - 4);
                        const uintptr_t type = *reinterpret_cast<const uintptr_t*>(locator + 0x0C);
                        _snprintf_s(buffer, size, _TRUNCATE, "%s", reinterpret_cast<const char*>(type + 8));
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        _snprintf_s(buffer, size, _TRUNCATE, "?");
                    }
                }

                bool OperandsMatchSeh()
                {
                    __try
                    {
                        return At<uint32_t>(g_BuildAddr + kBuildNodeOperand) == g_NodeSlot &&
                               At<uint32_t>(g_BuildAddr + kBuildEntityOperand) == g_EntitySlot &&
                               At<uint32_t>(g_BuildAddr + kBuildLightOperand) == g_LightSlot &&
                               At<uint32_t>(g_BuildAddr + kBuildDistanceOperand) == g_DistanceSlot &&
                               At<uint32_t>(g_TeardownAddr + kTeardownGlobalsOperand) == g_GlobalsSlot &&
                               At<uint32_t>(g_TeardownAddr + kTeardownRtOperand) == g_RtSlot &&
                               At<uint32_t>(g_UpdateAddr + kUpdateFadeOperand) == g_FadeSlot;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return false;
                    }
                }

                // Called once from InstallDatabaseScreenIfPossible. A failure leaves the
                // screen working with pictures only.
                void Bind()
                {
                    const HookEngine::EngineRow rows[] = {
                        { "VehiclePreviewWindowCtor", &g_CtorAddr },
                        { "UiViewSetZOrder", &g_SetZAddr },
                        { "UiViewSetMaterialTexture", &g_BindAddr },
                        { "VehiclePreviewBuildModel", &g_BuildAddr },
                        { "VehiclePreviewUpdate", &g_UpdateAddr },
                        { "VehiclePreviewNodeDestroy", &g_NodeDestroyAddr },
                        { "RenderSceneTeardown", &g_TeardownAddr },
                        { "SniperTexRenderTarget", &g_RtSlot },
                        { "VehiclePreviewNode", &g_NodeSlot },
                        { "VehiclePreviewEntity", &g_EntitySlot },
                        { "TerrainMasterLight", &g_LightSlot },
                        { "VehiclePreviewFade", &g_FadeSlot },
                        { "VehiclePreviewCameraDistance", &g_DistanceSlot },
                    };
                    if (!HookEngine::BindEngineRows("Database 3D preview", rows))
                    {
                        Decide(L"off: engine rows unbound; pictures only");
                        return;
                    }
                    g_GlobalsSlot = EngineGlobals::RenderGlobals();
                    g_GetZ = reinterpret_cast<FnGetZ>(OgreRuntime::ResolveExport("?getZOrder@Viewport@Ogre@@QBEHXZ"));
                    g_SetClear = reinterpret_cast<FnSetClear>(
                        OgreRuntime::ResolveExport("?setClearEveryFrame@Viewport@Ogre@@QAEX_NI@Z"));
                    g_SetColour = reinterpret_cast<FnSetColour>(
                        OgreRuntime::ResolveExport("?setBackgroundColour@Viewport@Ogre@@QAEXABVColourValue@2@@Z"));
                    g_SetOverlays = reinterpret_cast<FnSetBool>(
                        OgreRuntime::ResolveExport("?setOverlaysEnabled@Viewport@Ogre@@QAEX_N@Z"));
                    g_SetShadows = reinterpret_cast<FnSetBool>(
                        OgreRuntime::ResolveExport("?setShadowsEnabled@Viewport@Ogre@@QAEX_N@Z"));
                    g_SetMask = reinterpret_cast<FnSetMask>(
                        OgreRuntime::ResolveExport("?setVisibilityMask@Viewport@Ogre@@QAEXI@Z"));
                    g_GetBox = reinterpret_cast<FnGetBox>(
                        OgreRuntime::ResolveExport("?getBoundingBox@Entity@Ogre@@UBEABVAxisAlignedBox@2@XZ"));
                    g_SetPosition = reinterpret_cast<FnSetPosition>(
                        OgreRuntime::ResolveExport("?setPosition@Node@Ogre@@UAEXMMM@Z"));
                    g_GetFov = reinterpret_cast<FnGetFov>(
                        OgreRuntime::ResolveExport("?getFOVy@Frustum@Ogre@@UBEABVRadian@2@XZ"));
                    if (!g_GetZ || !g_SetClear || !g_SetColour || !g_SetOverlays || !g_SetShadows || !g_SetMask ||
                        !g_GetBox || !g_SetPosition || !g_GetFov)
                    {
                        Decide(L"off: Ogre exports unresolved; pictures only");
                        return;
                    }
                    if (!g_GlobalsSlot || !OperandsMatchSeh())
                    {
                        Decide(L"off: data rows do not match the code operands; pictures only");
                        return;
                    }
                    g_Bound = true;
                }

                void Fault(const wchar_t* step, DWORD code)
                {
                    g_Faulted = true;
                    if (g_View)
                        SetShown(g_View, false);
                    Decide(L"off: fault 0x%08X in %ls; pictures only for this session", code, step);
                }

                uintptr_t Globals()
                {
                    return At<uintptr_t>(g_GlobalsSlot);
                }

                // The window is decoration: it must never take clicks (as PlaceHighlight).
                void ZeroInputActive(void* view)
                {
                    if (view)
                        *reinterpret_cast<uint8_t*>(static_cast<uint8_t*>(view) + kUiViewInputActiveOffset) = 0;
                }

                DWORD OpenSeh(void* panel, const wchar_t*& declined)
                {
                    __try
                    {
                        const uintptr_t g = Globals();
                        void* rt = At<void*>(g_RtSlot);
                        void* camera = g ? At<void*>(g + kCameraOff) : nullptr;
                        if (!g || !rt || !camera)
                        {
                            declined = L"render target or camera missing";
                            return 0;
                        }
                        // Someone else (the MP picker) still owns the preview slots.
                        if (At<void*>(g + kPreviewViewportOff) || At<void*>(g_NodeSlot) || At<void*>(g_FadeSlot))
                        {
                            declined = L"preview slots busy";
                            return 0;
                        }
                        void* memory = g_GameNew(kPreviewWindowSize);
                        if (!memory)
                        {
                            declined = L"allocation failed";
                            return 0;
                        }
                        std::memset(memory, 0, kPreviewWindowSize);
                        void* view = reinterpret_cast<FnCtor>(static_cast<uintptr_t>(g_CtorAddr))(
                            memory, "OpenShimDatabase_Preview", kImageRect.x, kImageRect.y, kImageRect.w,
                            kImageRect.h, Shell::kControlFlags, panel);
                        if (!view)
                        {
                            declined = L"window ctor failed";
                            return 0;
                        }
                        reinterpret_cast<FnSetZ>(static_cast<uintptr_t>(g_SetZAddr))(view, kPreviewZ);
                        reinterpret_cast<FnBind>(static_cast<uintptr_t>(g_BindAddr))(view, "scope", "SniperTex");
                        g_BzrFn_AddChild(panel, view, 0);
                        g_View = view;
                        SetShown(view, false);
                        ZeroInputActive(view);
                        void** vtable = *reinterpret_cast<void***>(rt);
                        void* viewport = reinterpret_cast<FnAddViewport>(vtable[kRtAddViewport / 4])(
                            rt, camera, 0, 0.0f, 0.0f, 1.0f, 1.0f);
                        if (!viewport)
                        {
                            declined = L"addViewport failed";
                            return 0;
                        }
                        At<void*>(g + kPreviewViewportOff) = viewport;
                        g_Ours = true;
                        const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
                        g_SetClear(viewport, true, 3);  // FBT_COLOUR | FBT_DEPTH
                        g_SetColour(viewport, black);
                        g_SetOverlays(viewport, false);
                        g_SetShadows(viewport, false);
                        g_SetMask(viewport, kVisibilityMask);
                        return 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return GetExceptionCode() ? GetExceptionCode() : 1;
                    }
                }

                void Close();

                void Open(void* panel)
                {
                    // A new screen built before the old one was destroyed: give back
                    // the old viewport and model first, or the slots stay busy and a
                    // second z-0 viewport on SniperTex makes Ogre throw.
                    if (g_Ours)
                        Close();
                    g_View = nullptr;
                    g_Ours = false;
                    g_HasModel = false;
                    g_Fitted = false;
                    g_Stem.clear();
                    g_Builds = 0;
                    if (!g_Bound || g_Faulted)
                        return;
                    const wchar_t* declined = nullptr;
                    if (const DWORD code = OpenSeh(panel, declined))
                    {
                        Fault(L"open", code);
                        return;
                    }
                    if (declined)
                    {
                        if (g_View)
                            SetShown(g_View, false);
                        Decide(L"declined: %ls; pictures only", declined);
                        return;
                    }
                    char rtName[96] = {};
                    RttiName(At<void*>(g_RtSlot), rtName, sizeof(rtName));
                    Decide(L"ready on %hs (private %u KB)", rtName, static_cast<unsigned>(PrivateKb()));
                }

                // Same order as the model build's own reset (FUN_0067d180): node, then every
                // entity and light. The slots are nulled so no stale pointer is left for the
                // frame render's lazy sun rebuild (0x00682540 rebuilds only a null light).
                DWORD DestroyModelSeh()
                {
                    __try
                    {
                        // The build makes the light before the entity and node, so a
                        // half-made build can leave a light with no node: clear it too.
                        void* node = At<void*>(g_NodeSlot);
                        if (node)
                            reinterpret_cast<FnNodeDestroy>(static_cast<uintptr_t>(g_NodeDestroyAddr))(node);
                        if (node || At<void*>(g_EntitySlot) || At<void*>(g_LightSlot))
                        {
                            void* sm = At<void*>(Globals() + kSceneManagerOff);
                            void** vtable = *reinterpret_cast<void***>(sm);
                            reinterpret_cast<FnThis>(vtable[kSmDestroyAllEntities / 4])(sm);
                            reinterpret_cast<FnThis>(vtable[kSmDestroyAllLights / 4])(sm);
                        }
                        At<void*>(g_NodeSlot) = nullptr;
                        At<void*>(g_EntitySlot) = nullptr;
                        At<void*>(g_LightSlot) = nullptr;
                        return 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return GetExceptionCode() ? GetExceptionCode() : 1;
                    }
                }

                // Non-unit entries, units without a mesh, empty selection.
                void Hide()
                {
                    if (!g_Ours)
                        return;
                    SetShown(g_View, false);
                    if (!g_HasModel || g_Faulted)
                        return;
                    g_HasModel = false;
                    g_Stem.clear();
                    if (const DWORD code = DestroyModelSeh())
                        Fault(L"model destroy", code);
                }

                DWORD BuildSeh(const char* stem, bool& built)
                {
                    built = false;
                    __try
                    {
                        // The three floats the MP picker passes (FUN_007aa560 line 152).
                        reinterpret_cast<FnBuild>(static_cast<uintptr_t>(g_BuildAddr))(stem, 10.0f, 10.0f, 10.0f);
                        built = At<void*>(g_EntitySlot) != nullptr && At<void*>(g_NodeSlot) != nullptr;
                        return 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return GetExceptionCode() ? GetExceptionCode() : 1;
                    }
                }

                // True when the model of `stem` is up; false leaves the picture to the caller.
                bool Show(const std::string& stem)
                {
                    if (!g_Ours || g_Faulted)
                        return false;
                    if (g_HasModel && stem == g_Stem)
                    {
                        SetShown(g_View, true);
                        ZeroInputActive(g_View);
                        return true;
                    }
                    if (stem.empty() || !DesReader::ImageExists(stem + ".mesh"))
                    {
                        Hide();
                        Decide(L"declined: no %hs.mesh; picture shown", stem.c_str());
                        return false;
                    }
                    LARGE_INTEGER frequency, start, end;
                    QueryPerformanceFrequency(&frequency);
                    QueryPerformanceCounter(&start);
                    bool built = false;
                    const DWORD code = BuildSeh(stem.c_str(), built);
                    QueryPerformanceCounter(&end);
                    if (code)
                    {
                        Fault(L"model build", code);
                        return false;
                    }
                    g_HasModel = true;  // the slots hold whatever the build made; Hide clears them
                    g_Stem = stem;
                    if (!built)
                    {
                        Hide();
                        Decide(L"declined: %hs.mesh built no entity; picture shown", stem.c_str());
                        return false;
                    }
                    ++g_Builds;
                    g_Fitted = false;
                    SetShown(g_View, true);
                    ZeroInputActive(g_View);
                    Decide(L"shows %hs (build %.2f ms)", stem.c_str(),
                           1000.0 * static_cast<double>(end.QuadPart - start.QuadPart) /
                               static_cast<double>(frequency.QuadPart));
                    return true;
                }

                // Camera fit, once per model, after the update has set the camera FOV.
                DWORD FitSeh(Db::PreviewFit& fit, float& stockDistance)
                {
                    __try
                    {
                        void* camera = At<void*>(Globals() + kCameraOff);
                        const float fovY = *g_GetFov(camera);
                        const float* box = g_GetBox(At<void*>(g_EntitySlot));
                        const int extent = *reinterpret_cast<const int*>(box + 6);  // 1 = EXTENT_FINITE
                        stockDistance = At<float>(g_DistanceSlot);
                        if (extent == 1)
                            fit = Db::FitPreview(box, box + 3, fovY);
                        if (fit.ok)
                        {
                            At<float>(g_DistanceSlot) = fit.distance;
                            g_SetPosition(At<void*>(g_NodeSlot), 0.0f, fit.nodeY, 0.0f);
                        }
                        return 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return GetExceptionCode() ? GetExceptionCode() : 1;
                    }
                }

                DWORD UpdateSeh()
                {
                    __try
                    {
                        reinterpret_cast<FnVoid>(static_cast<uintptr_t>(g_UpdateAddr))();
                        return 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return GetExceptionCode() ? GetExceptionCode() : 1;
                    }
                }

                void Tick()
                {
                    if (!g_Ours || !g_HasModel || g_Faulted)
                        return;
                    if (const DWORD code = UpdateSeh())
                    {
                        Fault(L"per-frame update", code);
                        return;
                    }
                    if (g_Fitted)
                        return;
                    g_Fitted = true;
                    Db::PreviewFit fit;
                    float stockDistance = 0.0f;
                    if (const DWORD code = FitSeh(fit, stockDistance))
                    {
                        Fault(L"camera fit", code);
                        return;
                    }
                    // Re-place the camera at the fitted distance now, not next frame.
                    if (fit.ok)
                        if (const DWORD code = UpdateSeh())
                        {
                            Fault(L"per-frame update", code);
                            return;
                        }
                    if (fit.ok)
                        Decide(L"fit %hs: distance %.1f (stock %.1f), node y %.2f", g_Stem.c_str(), fit.distance,
                               stockDistance, fit.nodeY);
                    else
                        Decide(L"fit %hs: bounds unusable; stock camera kept", g_Stem.c_str());
                }

                // As the MP picker dtor FUN_007aa360 lines 17-32, plus nulling the entity
                // and light slots it leaves behind.
                DWORD CloseSeh(int& z)
                {
                    z = -1;
                    __try
                    {
                        const uintptr_t g = Globals();
                        void* viewport = g ? At<void*>(g + kPreviewViewportOff) : nullptr;
                        if (viewport)
                        {
                            void* rt = At<void*>(g_RtSlot);
                            z = g_GetZ(viewport);
                            reinterpret_cast<FnRemoveViewport>((*reinterpret_cast<void***>(rt))[kRtRemoveViewport / 4])(
                                rt, z);
                            At<void*>(g + kPreviewViewportOff) = nullptr;
                        }
                        void* fade = At<void*>(g_FadeSlot);
                        if (fade)
                        {
                            reinterpret_cast<FnFadeDtor>((*reinterpret_cast<void***>(fade))[0])(fade, 1);
                            At<void*>(g_FadeSlot) = nullptr;
                        }
                        void* node = At<void*>(g_NodeSlot);
                        if (node)
                            reinterpret_cast<FnNodeDestroy>(static_cast<uintptr_t>(g_NodeDestroyAddr))(node);
                        if (node || At<void*>(g_EntitySlot) || At<void*>(g_LightSlot))
                            reinterpret_cast<FnVoid>(static_cast<uintptr_t>(g_TeardownAddr))();
                        At<void*>(g_NodeSlot) = nullptr;
                        At<void*>(g_EntitySlot) = nullptr;
                        At<void*>(g_LightSlot) = nullptr;
                        return 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return GetExceptionCode() ? GetExceptionCode() : 1;
                    }
                }

                void Close()
                {
                    if (!g_Ours)
                        return;
                    g_Ours = false;
                    g_View = nullptr;
                    const bool hadModel = g_HasModel;
                    g_HasModel = false;
                    int z = -1;
                    if (const DWORD code = CloseSeh(z))
                    {
                        Fault(L"teardown", code);
                        return;
                    }
                    // One line per screen close (not change-only), for the leak check.
                    Log(L"[DATABASE] preview closed: builds=%u model=%d viewport z=%d node=0x%08X entity=0x%08X "
                        L"light=0x%08X private %u KB\n",
                        g_Builds, hadModel ? 1 : 0, z, At<unsigned>(g_NodeSlot), At<unsigned>(g_EntitySlot),
                        At<unsigned>(g_LightSlot), static_cast<unsigned>(PrivateKb()));
                    g_LastDecision.clear();
                }
            }

            // ---- detail pane ----

            void ShowBriefingPage(int requested)
            {
                State& s = g_State;
                const int count = static_cast<int>(s.pages.size());
                const bool paged = count > 1;
                if (count < 1)
                {
                    SetShown(s.ui.pagePrev, false);
                    SetShown(s.ui.pageNext, false);
                    SetCaption(s.ui.pagePrev, "");
                    SetCaption(s.ui.pageNext, "");
                    SetLabel(s.ui.pageLabel, "");
                    return;
                }
                const int page = BriefingPagesPolicy::ClampPage(requested, count);
                s.page = page;
                SetDetailText(s.pages[static_cast<size_t>(page - 1)]);
                ShowImage(s.pageImages[static_cast<size_t>(page - 1)]);
                SetShown(s.ui.pagePrev, paged);
                SetShown(s.ui.pageNext, paged);
                SetCaption(s.ui.pagePrev, paged ? ShimText("openshim_ui:database_prev", "Prev") : "");
                SetCaption(s.ui.pageNext, paged ? ShimText("openshim_ui:database_next", "Next") : "");
                SetLabel(s.ui.pageLabel, paged ? ShimFormat("openshim_ui:database_page", "Page %s",
                    std::to_string(page) + "/" + std::to_string(count)) : std::string());
            }

            Db::Labels LocalizedLabels()
            {
                Db::Labels l;
                l.role = ShimText("openshim_ui:database_role", "Role");
                l.model = ShimText("openshim_ui:database_model", "Model");
                l.designations = ShimText("openshim_ui:database_designations", "Model numbers");
                l.scrapCost = ShimText("openshim_ui:database_scrap", "Scrap cost");
                l.armor = ShimText("openshim_ui:database_armor", "Armor");
                l.ammo = ShimText("openshim_ui:database_ammo", "Ammo");
                l.speed = ShimText("openshim_ui:database_speed", "Speed");
                l.speedUnit = ShimText("openshim_ui:database_speed_unit", "m/s");
                l.weapons = ShimText("openshim_ui:database_weapons", "Weapons");
                l.slot = ShimText("openshim_ui:database_slot", "Slot");
                l.noWeapons = ShimText("openshim_ui:database_no_weapons", "none");
                l.odf = ShimText("openshim_ui:database_odf", "ODF");
                l.noOdf = ShimText("openshim_ui:database_no_odf", "ODF not found");
                l.noInf = ShimText("openshim_ui:database_no_inf", "No .inf found");
                l.lore = ShimText("openshim_ui:database_notes", "Notes");
                return l;
            }

            void ShowUnit(const Entry& entry)
            {
                const Db::Section& unit = *entry.section;
                const std::string& odfName = unit.id;
                const Db::InfHeader& inf = InfFor(odfName);
                Db::UnitDetail detail;
                detail.odf = odfName;
                detail.role = unit.Has("name") ? unit.Get("name") : inf.role;
                detail.model = unit.Has("model") ? unit.Get("model") : inf.model;
                for (const std::string& d : unit.GetAll("designation"))
                    detail.designations.push_back(Db::ParseDesignation(d));
                detail.lore = unit.Get("lore");
                std::string odfText;
                detail.odfFound = ReadGameText(odfName + ".odf", odfText);
                const Db::Odf odf = detail.odfFound ? Db::ParseOdf(odfText) : Db::Odf();
                if (detail.odfFound)
                    detail.stats = Db::ReadStats(odf, &WeaponName);
                SetLabel(g_State.ui.detailTitle, entry.caption);
                SetDetailText(Db::FormatUnitDetail(detail, LocalizedLabels()));
                // The 3D model when the unit has a mesh, else its picture.
                if (Preview::Show(Db::PreviewMeshStem(odf, odfName)))
                    SetShown(g_State.ui.image, false);
                else
                    ShowImage(unit.Get("icon"));
            }

            // Relics: the unit preview path, with the whole .inf as the text.
            void ShowRelic(const Entry& entry)
            {
                const Db::Section& relic = *entry.section;
                const std::string& odfName = relic.id;
                const std::pair<bool, std::string>& inf = RelicInfFor(odfName);
                std::string odfText;
                const Db::Odf odf = ReadGameText(odfName + ".odf", odfText) ? Db::ParseOdf(odfText) : Db::Odf();
                SetLabel(g_State.ui.detailTitle, entry.caption);
                SetDetailText(Db::FormatRelicDetail(odfName, inf.first, inf.second, LocalizedLabels()));
                if (Preview::Show(Db::PreviewMeshStem(odf, odfName)))
                    SetShown(g_State.ui.image, false);
                else
                    ShowImage(relic.Get("icon"));
            }

            void ShowMission(const Entry& entry)
            {
                State& s = g_State;
                Preview::Hide();
                const std::string& stem = entry.mission;
                const std::string label = entry.section->Get("label", entry.section->id);
                const std::string source = entry.section->Get("source");
                SetLabel(s.ui.detailTitle, label + ": " + stem + (source.empty() ? std::string() : " (" + source + ")"));
                const int count = Brief::CountPages(stem, DesReader::ResourceExists);
                for (int page = 1; page <= count; ++page)
                {
                    s.pages.push_back(DesReader::LoadPage(Brief::PageTextFileName(stem, page)));
                    const std::string image = Brief::PageImageFileName(stem, page);
                    s.pageImages.push_back(DesReader::ImageExists(image) ? image : std::string());
                }
                if (count < 1)
                {
                    SetDetailText(ShimFormat("openshim_ui:database_no_briefing", "No briefing found (%s).",
                                             Brief::PageOneFileName(stem)));
                    ShowImage("");
                }
                ShowBriefingPage(1);
            }

            void ShowOther(const Entry& entry)
            {
                std::string text;
                for (const std::string& line : entry.section->GetAll("text"))
                    text += line + "\n";
                SetLabel(g_State.ui.detailTitle, entry.caption);
                SetDetailText(text);
                Preview::Hide();
                ShowImage(entry.section->Get("icon"));
            }

            void ShowSelected()
            {
                State& s = g_State;
                s.pages.clear();
                s.pageImages.clear();
                s.page = 1;
                ShowBriefingPage(1);  // no pages: hides the page controls
                if (s.selected < 0 || static_cast<size_t>(s.selected) >= s.entries.size())
                {
                    SetLabel(s.ui.detailTitle, "");
                    SetDetailText("");
                    Preview::Hide();
                    ShowImage("");
                    return;
                }
                const Entry& entry = s.entries[static_cast<size_t>(s.selected)];
                switch (entry.kind)
                {
                case EntryKind::Unit:
                    ShowUnit(entry);
                    break;
                case EntryKind::Relic:
                    ShowRelic(entry);
                    break;
                case EntryKind::Mission:
                    ShowMission(entry);
                    break;
                default:
                    ShowOther(entry);
                    break;
                }
            }

            // ---- list ----

            // Moves a highlight quad onto `rect`, or hides it. The quad is
            // decoration: it never takes input.
            // True when the quad is shown; false (no quad, nothing selected, or
            // a renderer SetPanelRectColor does not support) lets the caller
            // mark the selection with a "> " prefix instead.
            bool PlaceHighlight(void* quad, const Shell::Rect* rect, uint32_t colour)
            {
                if (!quad)
                    return false;
                if (!rect || !Shell::SetPanelRectColor(quad, *rect, colour))
                {
                    SetShown(quad, false);
                    return false;
                }
                SetShown(quad, true);
                *reinterpret_cast<uint8_t*>(static_cast<uint8_t*>(quad) + kUiViewInputActiveOffset) = 0;
                return true;
            }

            void RefreshList()
            {
                State& s = g_State;
                const size_t pages = Db::PageCount(s.entries.size(), kRowsPerPage);
                if (s.listPage >= pages)
                    s.listPage = pages - 1;
                const Shell::Rect tabRect{ kTabX + kTabPitch * static_cast<float>(s.tab), kTabY, kTabW, kTabH };
                const bool tabQuadShown =
                    PlaceHighlight(s.ui.tabQuad, s.tab < s.tabs.size() ? &tabRect : nullptr, kTabHighlightColour);
                const int selectedRow = s.selected - static_cast<int>(s.listPage * kRowsPerPage);
                const Shell::Rect rowRect{ kRowX, kRowY + kRowPitch * static_cast<float>(selectedRow), kRowW, kRowH };
                const bool rowQuadShown = PlaceHighlight(s.ui.rowQuad,
                               s.selected >= 0 && selectedRow >= 0 && selectedRow < static_cast<int>(kRowsPerPage)
                                   ? &rowRect : nullptr,
                               kRowHighlightColour);
                for (size_t row = 0; row < kRowsPerPage; ++row)
                {
                    const size_t index = s.listPage * kRowsPerPage + row;
                    std::string caption;
                    if (index < s.entries.size())
                        caption = (!rowQuadShown && static_cast<int>(index) == s.selected ? "> " : "") +
                                  CutText(s.entries[index].caption, kMaxRowChars);
                    SetCaption(s.ui.rows[row], caption);
                }
                const bool paged = pages > 1;
                SetShown(s.ui.listPrev, paged);
                SetShown(s.ui.listNext, paged);
                SetCaption(s.ui.listPrev, paged ? ShimText("openshim_ui:database_prev", "Prev") : "");
                SetCaption(s.ui.listNext, paged ? ShimText("openshim_ui:database_next", "Next") : "");
                SetLabel(s.ui.listPage, paged ? ShimFormat("openshim_ui:database_page", "Page %s",
                    std::to_string(s.listPage + 1) + "/" + std::to_string(pages)) : std::string());
                for (size_t t = 0; t < kMaxTabs; ++t)
                {
                    std::string caption;
                    if (t < s.tabs.size())
                        caption = (!tabQuadShown && t == s.tab ? "> " : "") +
                                  CutText(s.tabs[t]->Get("label", s.tabs[t]->id), kMaxTabChars);
                    SetCaption(s.ui.tabs[t], caption);
                }
            }

            void BuildEntries()
            {
                State& s = g_State;
                s.entries.clear();
                if (s.tab >= s.tabs.size())
                    return;
                for (const Db::Section* section : s.content.InTab(s.tabs[s.tab]->id))
                {
                    if (section->kind == Db::kKindUnit)
                    {
                        const Db::InfHeader& inf = InfFor(section->id);
                        Entry e;
                        e.kind = EntryKind::Unit;
                        e.section = section;
                        const std::string model = section->Has("model") ? section->Get("model") : inf.model;
                        const std::string role = section->Has("name") ? section->Get("name") : inf.role;
                        e.caption = Db::UnitCaption(model, role,
                                                    model.empty() && role.empty() ? OdfUnitName(section->id) : std::string(),
                                                    section->id);
                        s.entries.push_back(e);
                    }
                    else if (section->kind == Db::kKindRelic)
                    {
                        const std::string nameKey = section->Get("name");
                        const std::pair<bool, std::string>& inf = RelicInfFor(section->id);
                        const std::string infName = Db::InfName(inf.second);
                        Entry e;
                        e.kind = EntryKind::Relic;
                        e.section = section;
                        e.caption = Db::RelicCaption(nameKey, infName,
                                                     Db::Trim(nameKey).empty() && infName.empty()
                                                         ? OdfUnitName(section->id) : std::string(),
                                                     section->id);
                        s.entries.push_back(e);
                    }
                    else if (section->kind == Db::kKindCampaign)
                    {
                        const std::string label = section->Get("label", section->id);
                        for (const std::string& value : section->GetAll("missions"))
                            for (const std::string& mission : Db::SplitList(value))
                            {
                                Entry e;
                                e.kind = EntryKind::Mission;
                                e.section = section;
                                e.mission = mission;
                                e.caption = label + " - " + mission;
                                s.entries.push_back(e);
                            }
                    }
                    else
                    {
                        Entry e;
                        e.section = section;
                        e.caption = section->Get("label", section->id);
                        s.entries.push_back(e);
                    }
                }
            }

            void SelectTab(size_t tab)
            {
                State& s = g_State;
                if (tab >= s.tabs.size())
                    return;
                s.tab = tab;
                s.listPage = 0;
                BuildEntries();
                s.selected = s.entries.empty() ? -1 : 0;
                RefreshList();
                ShowSelected();
            }

            template <size_t Tab>
            void __cdecl OnTabClicked()
            {
                if (g_State.ui.tabs[Tab])
                    SelectTab(Tab);
            }

            template <size_t Row>
            void __cdecl OnRowClicked()
            {
                State& s = g_State;
                const size_t index = s.listPage * kRowsPerPage + Row;
                if (!s.ui.rows[Row] || index >= s.entries.size())
                    return;
                s.selected = static_cast<int>(index);
                RefreshList();
                ShowSelected();
            }

            void __cdecl OnListPrev()
            {
                State& s = g_State;
                const size_t pages = Db::PageCount(s.entries.size(), kRowsPerPage);
                s.listPage = s.listPage ? s.listPage - 1 : pages - 1;
                RefreshList();
            }

            void __cdecl OnListNext()
            {
                State& s = g_State;
                s.listPage = (s.listPage + 1) % Db::PageCount(s.entries.size(), kRowsPerPage);
                RefreshList();
            }

            void __cdecl OnPagePrev()
            {
                if (!g_State.pages.empty())
                    ShowBriefingPage(g_State.page - 1);
            }

            void __cdecl OnPageNext()
            {
                if (!g_State.pages.empty())
                    ShowBriefingPage(g_State.page + 1);
            }

            void __cdecl OnBackClicked()
            {
                Shell::Back(Shell::LiveScreen(Shell::kDatabaseScreenId));
            }

            // ---- build ----

            template <size_t... I>
            void BuildTabs(void* panel, const Shell::ButtonSkin& skin, std::index_sequence<I...>)
            {
                constexpr void(__cdecl* callbacks[])() = { &OnTabClicked<I>... };
                char name[48] = {};
                for (size_t t = 0; t < kMaxTabs; ++t)
                {
                    _snprintf_s(name, _TRUNCATE, "OpenShimDatabase_Tab%zu", t);
                    g_State.ui.tabs[t] = Shell::AddButton(panel, panel, name,
                        { kTabX + kTabPitch * static_cast<float>(t), kTabY, kTabW, kTabH }, "", skin, 1.0f, 0.0f,
                        callbacks[t]);
                }
            }

            template <size_t... I>
            void BuildRows(void* panel, const Shell::ButtonSkin& skin, std::index_sequence<I...>)
            {
                constexpr void(__cdecl* callbacks[])() = { &OnRowClicked<I>... };
                char name[48] = {};
                for (size_t r = 0; r < kRowsPerPage; ++r)
                {
                    _snprintf_s(name, _TRUNCATE, "OpenShimDatabase_Row%zu", r);
                    g_State.ui.rows[r] = Shell::AddButton(panel, panel, name,
                        { kRowX, kRowY + kRowPitch * static_cast<float>(r), kRowW, kRowH }, "", skin, 1.0f, 0.0f,
                        callbacks[r]);
                }
            }

            // Fallback when the painted panel is missing: stock plates and
            // borders around the list and detail boxes (list_box / detail_box
            // in mkscreens.py), so the screen does not float on the bare
            // shell background.
            const Shell::Rect kListBoxRect{ 228.0f, 288.0f, 400.0f, 630.0f };
            const Shell::Rect kDetailBoxRect{ 644.0f, 288.0f, 568.0f, 630.0f };

            void BuildFrame(void* panel, const Shell::Rect& frame, const char* tag)
            {
                if (!Shell::IsTextureDeployed("uiplate.png"))
                    return;
                char name[64] = {};
                _snprintf_s(name, _TRUNCATE, "OpenShimDatabase_%sPlate", tag);
                Shell::AddPanel(panel, panel, name, frame, "uiplate.png", Shell::kControlFlags);
                if (!Shell::IsTextureDeployed("uiline.png"))
                    return;
                UiDecorPanelDesc desc;
                desc.rect = { frame.x, frame.y, frame.w, frame.h };
                UiDecorPiece pieces[kUiDecorMaxPanelPieces] = {};
                const size_t count = BuildUiDecorPanel(desc, pieces, kUiDecorMaxPanelPieces);
                for (size_t i = 0; i < count; ++i)
                {
                    _snprintf_s(name, _TRUNCATE, "OpenShimDatabase_%sBorder%zu", tag, i);
                    Shell::AddPanel(panel, panel, name, { pieces[i].rect.x, pieces[i].rect.y, pieces[i].rect.width,
                                                          pieces[i].rect.height }, pieces[i].texture,
                                    Shell::kControlFlags);
                }
            }

            void* MakeTextBlock(void* panel)
            {
                void* memory = g_GameNew(kScrollingTextBlockSize);
                if (!memory)
                    return nullptr;
                std::memset(memory, 0, kScrollingTextBlockSize);
                void* block = reinterpret_cast<FnScrollingTextBlockCtor>(static_cast<uintptr_t>(g_TextCtorAddr))(
                    memory, 0, "OpenShimDatabase_Text", kTextRect.x, kTextRect.y, kTextRect.w, kTextRect.h,
                    &OnScrollUp, &OnScrollDown, Shell::kControlFlags, panel);
                if (block)
                {
                    // The block defaults to text scale 0.75. Its page reflow applies that scale
                    // and the stride probe applies it again, so at 0.75 the probe overestimates
                    // the lines a page shows and each page break skips lines (Docs/DATABASE_SCREEN.md
                    // "Briefing scrolling"). 1.0 makes them agree; stock sets 1.0 on its own blocks
                    // only when FUN_004344A0() == 2 (FUN_00792000 lines 212-213).
                    reinterpret_cast<FnSetTextScale>(static_cast<uintptr_t>(g_SetTextScaleAddr))(
                        block, kTextScale);
                    g_BzrFn_AddChild(panel, block, 0);
                }
                return block;
            }

            bool BuildDatabaseScreen(void* screen)
            {
                g_State = State();
                State& s = g_State;
                s.content = LoadContent();
                s.tabs = s.content.OfKind(Db::kKindTab);
                if (s.tabs.size() > kMaxTabs)
                {
                    Log(L"[DATABASE] %zu tabs in the content; showing the first %zu\n", s.tabs.size(), kMaxTabs);
                    s.tabs.resize(kMaxTabs);
                }

                const bool hasArt = Shell::IsTextureDeployed(kPanelTexture);
                if (!hasArt)
                    Log(L"[DATABASE] %hs is not deployed; the Database screen falls back to stock plates and skins\n",
                        kPanelTexture);
                void* panel = Shell::AddPanel(screen, nullptr, "OpenShimDatabase_Overlay",
                                              { 0.0f, 0.0f, 1440.0f, 1080.0f }, hasArt ? kPanelTexture : nullptr);
                if (!panel)
                    return false;
                if (!hasArt)
                {
                    BuildFrame(panel, kListBoxRect, "List");
                    BuildFrame(panel, kDetailBoxRect, "Detail");
                }
                Shell::AddLabel(panel, panel, "OpenShimDatabase_Title", kTitleRect,
                                ShimText("openshim_ui:database_title", "DATABASE"), Shell::kTitleLabelFlags);

                const bool flat = hasArt && Shell::IsTextureDeployed("osh_tool_hv.png") &&
                                  Shell::IsTextureDeployed("osh_tool_ck.png");
                const Shell::ButtonSkin& tabSkin = flat ? kToolSkin : kStockTabSkin;
                const Shell::ButtonSkin& rowSkin = flat ? kToolSkin : kStockRowSkin;
                // Highlight quads first, so they sit behind every button.
                if (Shell::IsTextureDeployed(kHighlightTexture))
                {
                    s.ui.tabQuad = Shell::AddPanel(panel, panel, "OpenShimDatabase_TabQuad", { 0.0f, 0.0f, 1.0f, 1.0f },
                                                   kHighlightTexture, Shell::kControlFlags);
                    s.ui.rowQuad = Shell::AddPanel(panel, panel, "OpenShimDatabase_RowQuad", { 0.0f, 0.0f, 1.0f, 1.0f },
                                                   kHighlightTexture, Shell::kControlFlags);
                    SetShown(s.ui.tabQuad, false);
                    SetShown(s.ui.rowQuad, false);
                }

                BuildTabs(panel, tabSkin, std::make_index_sequence<kMaxTabs>{});
                BuildRows(panel, rowSkin, std::make_index_sequence<kRowsPerPage>{});
                s.ui.listPage = Shell::AddLabel(panel, panel, "OpenShimDatabase_ListPage", kListPageRect, "");
                s.ui.listPrev = Shell::AddButton(panel, panel, "OpenShimDatabase_ListPrev", kListPrevRect,
                    ShimText("openshim_ui:database_prev", "Prev"), tabSkin, 1.0f, 0.0f, &OnListPrev);
                s.ui.listNext = Shell::AddButton(panel, panel, "OpenShimDatabase_ListNext", kListNextRect,
                    ShimText("openshim_ui:database_next", "Next"), tabSkin, 1.0f, 0.0f, &OnListNext);

                s.ui.detailTitle = Shell::AddLabel(panel, panel, "OpenShimDatabase_DetailTitle", kDetailTitleRect, "");
                s.ui.image = Shell::AddPanel(panel, panel, "OpenShimDatabase_Image", kImageRect, nullptr,
                                             Shell::kControlFlags);
                Preview::Open(panel);  // over the picture square; hidden until a unit with a mesh
                s.ui.text = MakeTextBlock(panel);
                s.ui.pageLabel = Shell::AddLabel(panel, panel, "OpenShimDatabase_PageLabel", kPageLabelRect, "");
                s.ui.pagePrev = Shell::AddButton(panel, panel, "OpenShimDatabase_PagePrev", kPagePrevRect,
                    ShimText("openshim_ui:database_prev", "Prev"), tabSkin, 1.0f, 0.0f, &OnPagePrev);
                s.ui.pageNext = Shell::AddButton(panel, panel, "OpenShimDatabase_PageNext", kPageNextRect,
                    ShimText("openshim_ui:database_next", "Next"), tabSkin, 1.0f, 0.0f, &OnPageNext);

                const bool back = Shell::AddButton(panel, nullptr, "OpenShimDatabase_Back", kBackRect,
                                                   ShimText("openshim_ui:back", "Back"), Shell::kSkinTopCorner, 1.0f,
                                                   kBackTextOffset, &OnBackClicked) != nullptr;
                if (s.tabs.empty())
                {
                    Log(L"[DATABASE] the content defines no tabs; the screen is empty\n");
                    RefreshList();
                    ShowSelected();
                }
                else
                {
                    SelectTab(0);
                }
                Log(L"[DATABASE] screen built: %zu tabs, %zu sections\n", s.tabs.size(), s.content.sections.size());
                return back;
            }

            // The widgets die with the screen; drop every pointer to them.
            void OnDatabaseClosed(void*)
            {
                Preview::Close();
                g_State = State();
            }

            // ---- Single Player button ----

            void __cdecl OnDatabaseButtonClicked()
            {
                if (!g_SpScreen || !Shell::RequestScreen(g_SpScreen, Shell::kDatabaseScreenId))
                    Log(L"[DATABASE] could not request the Database screen\n");
            }

            bool ShouldEnable();

            void OnSinglePlayerBuilt(void* screen)
            {
                if (!g_Active || !screen || !ShouldEnable())
                    return;
                uintptr_t vtable = 0;
                void* vtablePointer = nullptr;
                if (!ReadPointerSeh(screen, 0, vtablePointer))
                    return;
                vtable = reinterpret_cast<uintptr_t>(vtablePointer);
                if (!VtableTypeNameMatches(vtable, kSinglePlayerRtti))
                {
                    Log(L"[DATABASE] stock screen 2 is not cUI_SinglePlayer; no button\n");
                    return;
                }
                uint8_t trainingPrompt = 0;
                if (!ReadByteSeh(screen, kSpTrainingPrompt, trainingPrompt) || trainingPrompt != 0)
                {
                    Log(L"[DATABASE] Single Player shows the training prompt; no button this time\n");
                    return;
                }
                void* middle = nullptr;
                if (!ReadPointerSeh(screen, kSpMiddleOverlay, middle) || !middle)
                {
                    Log(L"[DATABASE] Single Player screen has no Middle_Overlay; no button\n");
                    return;
                }
                g_SpScreen = screen;
                if (!Shell::AddButton(middle, middle, "OpenShimDatabase_Button", kDatabaseButtonRect,
                                      ShimText("openshim_ui:database_button", "DATABASE"), Shell::kSkinToMainMenu,
                                      1.0f, 0.0f, &OnDatabaseButtonClicked))
                {
                    Log(L"[DATABASE] DATABASE button not built\n");
                    return;
                }
                Log(L"[DATABASE] DATABASE button added to Single Player\n");
            }

            void OnDatabaseTick(void*)
            {
                Preview::Tick();
            }

            bool ShouldEnable()
            {
                return !EnvFlagEnabled("OPENSHIM_DISABLE_DATABASE");
            }
        }

        void InstallDatabaseScreenIfPossible()
        {
            if (g_Active || g_GaveUp)
                return;
            // The setting is read per Single Player build (OnSinglePlayerBuilt),
            // so the Options row applies without a restart.
            // Shared UI bindings resolve later on some launches; ask again next
            // time rather than giving up for good.
            if (!g_BzrFn_ButtonCtor || !g_BzrFn_LabelCtor || !g_BzrFn_OverlayCtor || !g_BzrFn_AddChild ||
                !g_BzrFn_UiSetActive || !g_BzrFn_SetOnClick || !g_BzrFn_SetOnHover || !g_BzrFn_SetTextureOff ||
                !g_BzrFn_SetTextureOver || !g_BzrFn_SetTextureOn || !g_BzrFn_SetButtonLabel)
                return;

            g_GaveUp = true;  // every early return below is final
            const HookEngine::EngineRow rows[] = {
                { "ScrollingTextBlockCtor", &g_TextCtorAddr },
                { "ScrollingTextBlockSetText", &g_SetTextAddr },
                { "ScrollingTextBlockSetTextScale", &g_SetTextScaleAddr },
                { "ScrollingTextBlockScrollUp", &g_ScrollUpAddr },
                { "ScrollingTextBlockScrollDown", &g_ScrollDownAddr },
            };
            if (!HookEngine::BindEngineRows("Database screen", rows))
                return;
            g_ReadFile = reinterpret_cast<FnReadFile>(
                static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("PathBlock::ReadFile")));
            HMODULE crt = GetModuleHandleW(L"MSVCR120.dll");
            g_GameNew = crt ? reinterpret_cast<FnGameNew>(GetProcAddress(crt, "??2@YAPAXI@Z")) : nullptr;
            if (!g_ReadFile || !g_GameNew || !DesReader::Bind())
            {
                Log(L"[DATABASE] file read, game allocator or page reader unresolved; Database off\n");
                return;
            }
            Preview::Bind();
            if (!Shell::RegisterScreen({ Shell::kDatabaseScreenId, "Database", &BuildDatabaseScreen,
                                         &OnDatabaseClosed, &OnDatabaseTick }))
            {
                Log(L"[DATABASE] shell screens unavailable; Database off\n");
                return;
            }
            g_Active = true;
            if (!Shell::ObserveStockScreen(kSinglePlayerScreenId, &OnSinglePlayerBuilt))
            {
                // Registered but unreachable: harmless, nothing requests it.
                g_Active = false;
                Log(L"[DATABASE] shell screen factory unavailable; Database off\n");
                return;
            }
            g_GaveUp = false;
            Log(L"[DATABASE] installed (Single Player button, shell screen 0x%X)\n", Shell::kDatabaseScreenId);
        }

        uint32_t DatabaseStressScreen(const char*& why)
        {
            why = g_Active && ShouldEnable() ? nullptr : "the Database is not installed";
            return why ? 0 : kSinglePlayerScreenId;
        }
    }
}
