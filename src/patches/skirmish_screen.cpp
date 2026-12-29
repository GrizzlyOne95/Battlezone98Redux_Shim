// skirmish_screen.cpp
// BZR Open Shim - the Skirmish setup screen (issue #1227, phase 1).
//
// A SKIRMISH button on the stock Instant Action screen opens a screen with one
// row per setting (map, factions, AI mode, AI plan, start scrap, starting
// ship), each cycled with < / > buttons. LAUNCH writes the picks to the
// [Skirmish] section of openshim.ini, tells the native skirmish to re-read
// them, and starts the map as Instant Action (IaLaunch). The native skirmish
// (skirmish.cpp) then sets up both bases when the map loads.
//
// No engine addresses of its own: shell screens, IaLaunch and the ini helpers.

#include <cctype>
#include <Windows.h>
#include "bzn_load_trace.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "deferred_modable_rebuild.h"
#include "des_reader.h"
#include "global_cr_assets.h"
#include "hook_engine.h"
#include "openshim_assets.h"
#include "ia_launch.h"
#include "openshim_l10n_text.h"
#include "patcher.h"
#include "shell_screens.h"
#include "skirmish.h"
#include "skirmish_info_policy.h"
#include "skirmish_policy.h"
#include "skirmish_thumb_policy.h"
#include "vehicle_preview.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <process.h>
#include <set>
#include <string>
#include <vector>

using BZROpenShim::L10n::ShimText;

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Shell = ShellScreens;

            // Stock Instant Action screen (shell type 0x1B, cUI_InstantAction, built by
            // FUN_00789c20). Its Middle_Overlay (0,0,1440,1080, flags 0x60) is stored at
            // +0x148 (`param_1[0x52] = local_30` after the "Middle_Overlay" ctor); +0x14C
            // is its Launch button. The RTTI name is checked on the live object.
            constexpr uint32_t kInstantActionScreenId = 0x1B;
            constexpr uint32_t kMainMenuScreenId = 0x01;
            constexpr char kInstantActionRtti[] = ".?AVcUI_InstantAction@@";
            constexpr size_t kIaMiddleOverlay = 0x148;

            // SKIRMISH button on Instant Action: top centre, between the corner Back and
            // Launch buttons (342 wide each), where DATABASE sits on Single Player. The
            // screen's own widgets start at y 124 (Select title).
            const Shell::Rect kButtonRect{ 535.5f, 4.0f, 369.0f, 68.0f };

            // ---- screen layout: SKIRMISH_LAYOUT in resources/ui/custom_widgets/mkscreens.py,
            // which paints osh_skirmish_center.png (1440x1080 design space). Keep in step.
            constexpr char kPanelTexture[] = "osh_skirmish_center.png";
            const Shell::Rect kTitleRect{ 470.0f, 132.0f, 500.0f, 56.0f };
            const Shell::Rect kSettingsBox{ 168.0f, 228.0f, 600.0f, 600.0f };
            const Shell::Rect kMapBox{ 800.0f, 228.0f, 472.0f, 296.0f };
            const Shell::Rect kThumbRect{ 950.0f, 284.0f, 174.0f, 143.0f };  // <map>.bmp (108x89) at 1.6x
            const Shell::Rect kMapInfoRect{ 816.0f, 434.0f, 440.0f, 82.0f };  // map facts, two to a line
            const Shell::Rect kShipBox{ 800.0f, 544.0f, 472.0f, 284.0f };
            constexpr float kHeaderInset = 24.0f, kHeaderH = 44.0f;
            constexpr float kRowX = 184.0f, kRowY = 284.0f, kRowPitch = 52.0f, kRowH = 48.0f;
            constexpr float kLabelW = 236.0f, kArrowW = 56.0f, kValueW = 200.0f, kGap = 8.0f;
            constexpr float kPrevX = kRowX + kLabelW + kGap;
            constexpr float kValueX = kPrevX + kArrowW + kGap;
            constexpr float kNextX = kValueX + kValueW + kGap;
            constexpr float kTextInset = 12.0f;  // captions start inside their wells
            constexpr float kTextTop = 13.0f;    // labels draw from the top: centre one line in a 50 slot
            const Shell::Rect kNoteRect{ 184.0f, 752.0f, 568.0f, 56.0f };
            // The map picker: arrows either side of the thumbnail, the map name
            // in the box header.
            const Shell::Rect kMapPrevRect{ 856.0f, 328.0f, 56.0f, 56.0f };
            const Shell::Rect kMapNextRect{ 1160.0f, 328.0f, 56.0f, 56.0f };
            const Shell::Rect kPreviewRect{ 816.0f, 594.0f, 160.0f, 160.0f };
            const Shell::Rect kShipInfoRect{ 986.0f, 594.0f, 270.0f, 160.0f };  // ship description lines
            constexpr float kInfoLineH = 26.0f, kInfoTop = 4.0f;  // the text blocks' line pitch and top margin
            constexpr int kMapFacts = static_cast<int>(SkirmishInfoPolicy::kMaxFacts);
            constexpr int kShipLines = 6;
            const float kMapFactW = kMapInfoRect.w / 2.0f - kTextInset;
            const float kShipLineW = kShipInfoRect.w - 2.0f * kTextInset;
            const Shell::Rect kShipPrevRect{ 856.0f, 764.0f, 56.0f, 56.0f };
            const Shell::Rect kShipNameRect{ 920.0f, 764.0f, 232.0f, 56.0f };
            const Shell::Rect kShipNextRect{ 1160.0f, 764.0f, 56.0f, 56.0f };
            const Shell::Rect kLaunchRect{ 535.0f, 856.0f, 370.0f, 68.0f };
            const Shell::Rect kStatusRect{ 280.0f, 936.0f, 880.0f, 40.0f };
            const Shell::Rect kBackRect{ 0.0f, 0.0f, 342.0f, 77.0f };
            constexpr float kBackTextOffset = 28.0f;
            // Over painted slots: flat hover / press fills only (database_screen.cpp kToolSkin).
            const Shell::ButtonSkin kToolSkin{ nullptr, "osh_tool_hv.png", "osh_tool_ck.png" };
            // Without the painted panel: the stock tab skin. The to-main-menu skin neither
            // draws nor takes clicks on a custom screen.
            const Shell::ButtonSkin kScreenSkin{ "MultiplayerModeButton_off.png", "MultiplayerModeButton_over.png",
                                                 "MultiplayerModeButton_on.png" };

            struct Faction
            {
                const char* name;
                const char* recycler;
            };
            const Faction kFactions[] = { { "NSDF", "avrecy" }, { "CCA", "svrecy" }, { "CRA", "cvrecy" },
                                          { "Black Dogs", "bvrecy" } };
            constexpr int kFactionCount = 4;

            // Stock strategy maps with at least two pspwn_1 spawn points.
            // multst24 has one (live: "map has 1 spawn point(s)"), so skirmish
            // would stay off there: not offered.
            const char* const kStockMaps[] = { "multst01", "multst02", "multst03", "multst04", "multst11", "multst12",
                                               "multst25", "multst26", "multst28", "multst29", "multst31",
                                               "multst32", "multst33", "multst34", "multst35" };
            constexpr int kStockMapCount = 15;
            // pspwn_1 spawn points per stock map (counted in the bzn files); a
            // second AI needs 3.
            const unsigned kStockSpawns[] = { 4, 2, 4, 2, 2, 4, 2, 4, 3, 3, 3, 2, 2, 4, 4 };

            struct Mode
            {
                const char* key;
                const char* label;
            };
            const Mode kModes[] = { { "aip", "Basic" }, { "units", "Dynamic" }, { "full", "Advanced" },
                                    { "strategy", "Strategy Simulator" } };
            constexpr int kModeCount = 4;
            constexpr int kStrategyMode = 3;

            const int kScraps[] = { 20, 40, 60, 100 };
            constexpr int kScrapCount = 4;

            struct Ship
            {
                const char* odf;
                const char* name;
            };
            // Stock netveh.odf, by display name.
            const Ship kShips[] = {
                { "cvturr", "Adder" }, { "avtump", "Badger" }, { "bvtump", "BDog Badger" },
                { "bvltnk", "BDog Bobcat" }, { "bvhraz", "BDog Bomber" }, { "bvtank", "BDog Grizzly" },
                { "bsuser", "BDog Pilot" }, { "bvraz", "BDog Razor" }, { "avltnk", "Bobcat" },
                { "avltmp", "Bobcat EX" }, { "ssuser", "CCA Pilot" }, { "cvhmpa", "Chancellor" },
                { "csuser", "Chinese Pilot" }, { "bvrmpa", "Crimson Bastard" }, { "svtank", "Czar" },
                { "cvrckt", "Dragon" }, { "avlamp", "Eagle Lander" }, { "cvhtnk", "Emperor" },
                { "svfimp", "Flanker" }, { "svwamp", "Golem" }, { "svhraz", "Grendel" },
                { "avtank", "Grizzly" }, { "cvtmpa", "Kaksha" }, { "cvfigh", "Mongoose" },
                { "cvltnk", "Naga" }, { "asuser", "NSDF Pilot" }, { "svtump", "Pak" },
                { "cvhraz", "Phoenix" }, { "avfimp", "Razor" }, { "bvrdev", "Red Devil" },
                { "cvhmpb", "Regent" }, { "avwalk", "Sasquatch" }, { "avwamp", "Sasquatch AG" },
                { "bvrmpb", "Scarlet Git" }, { "avtamp", "Stealth Tank" }, { "svltnk", "Stoli" },
                { "avhrmp", "Thunderbolt" }, { "svrckt", "Tusker" }, { "cvhzmp", "Unix" },
                { "cvfimp", "Weasel" }, { "avrckt", "Wolverine" }, { "cvwamp", "Yeren" }, { "cvtnk", "Yeti" },
            };

            // The settings box rows first (BuildRow places row R at slot R),
            // then the map and ship pickers in their own boxes.
            enum Row
            {
                RowPlayer,
                RowAi,
                RowAiDiff,
                RowMode,
                RowWreckers,
                RowScrap,
                RowAi2,
                RowAi2Faction,
                RowAi2Diff,
                RowMap,
                RowShip,
                RowCount
            };

            // Difficulty choices: 0 = the game's own setting (key left out),
            // then Very Easy..Very Hard (ini 0..4).
            constexpr int kDiffCount = 6;
            const char* DiffLabel(int i);
            // Second AI: Off, Ally (with you), Enemy (with the first AI).
            // [Skirmish] Ai2 values (SkirmishPolicy::ParseAi2); ffa = free-for-all.
            constexpr int kAi2Count = 4;
            const char* const kAi2Keys[] = { "off", "ally", "enemy", "ffa" };

            struct State
            {
                int map = 0;
                int player = 0;
                int ai = 1;
                int aiDiff = 0;
                int ai2 = 0;
                int ai2Faction = 2;
                int ai2Diff = 0;
                int mode = 1;
                int plan = 0;
                int scrap = 1;
                bool wreckers = true;         // [Skirmish] AiWreckers
                int ship = 0;                 // 0 = map default, else index into `ships` + 1
                std::vector<std::string> plans;
                // Stock lists plus any ini value they do not hold, kept as an
                // extra choice so LAUNCH never rewrites a value the player left.
                std::vector<Faction> factions;
                std::vector<int> scraps;
                std::vector<const Ship*> ships;  // for the player's faction
                std::deque<std::string> owned;   // text of the extra choices (stable addresses)
                std::deque<Ship> extraShips;
                void* values[RowCount] = {};
                void* status = nullptr;
                void* thumb = nullptr;
                std::string thumbTexture;  // what `thumb` shows now
                void* mapFacts[kMapFacts] = {};
                void* shipLines[kShipLines] = {};
                void* note = nullptr;
                bool previewOpen = false;
            };
            State g_State;
            void* g_IaScreen = nullptr;
            bool g_Active = false;
            bool g_GaveUp = false;
            bool g_Launching = false;  // one LAUNCH per screen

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

            // ---- maps: the stock strategy maps, then workshop/addon ones ----
            struct MapChoice
            {
                std::string stem;   // lowercase, also the ini LastMap value
                std::string label;  // shown in the Map row
                bool stock;
                bool noScrap = false;  // no scrap pools found in the bzn
                unsigned spawns = 2;   // pspwn_1 spawn points
                std::filesystem::path folder;  // workshop/addon: where <stem>.bzn is
            };
            std::vector<MapChoice> g_Maps;
            std::mutex g_MapScanMutex;
            std::condition_variable g_MapScanCv;
            bool g_MapScanStarted = false;
            bool g_MapScanDone = false;
            std::vector<MapChoice> g_ScannedWorkshopMaps;

            void LowerAsciiInPlace(std::string& s)
            {
                for (char& ch : s)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }

            std::string LowerAscii(std::string s)
            {
                LowerAsciiInPlace(s);
                return s;
            }

            // `key = "value"` from an addon ini (first match, any section).
            std::string IniField(const std::string& text, const char* key)
            {
                const std::string lower = LowerAscii(text);
                const std::string want = LowerAscii(key);
                for (size_t at = lower.find(want); at != std::string::npos; at = lower.find(want, at + 1))
                {
                    if (at > 0 && lower[at - 1] != '\n' && lower[at - 1] != ' ' && lower[at - 1] != '\t')
                        continue;
                    size_t p = at + want.size();
                    while (p < text.size() && (text[p] == ' ' || text[p] == '\t'))
                        ++p;
                    if (p >= text.size() || text[p] != '=')
                        continue;
                    ++p;
                    const size_t end = text.find_first_of("\r\n", p);
                    std::string v = text.substr(p, end == std::string::npos ? std::string::npos : end - p);
                    const size_t a = v.find_first_not_of(" \t\"");
                    const size_t b = v.find_last_not_of(" \t\"");
                    return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
                }
                return std::string();
            }

            bool ReadSmallFile(const std::filesystem::path& path, std::string& out, size_t cap)
            {
                std::ifstream in(path, std::ios::binary | std::ios::ate);
                if (!in)
                    return false;
                const std::streamoff endPos = in.tellg();
                if (endPos < 0)
                    return false;
                const size_t toRead = std::min<size_t>(static_cast<size_t>(endPos), cap);
                out.resize(toRead);
                if (toRead == 0)
                    return true;
                in.seekg(0, std::ios::beg);
                in.read(out.data(), static_cast<std::streamsize>(toRead));
                const std::streamsize got = in.gcount();
                if (got < 0)
                    return false;
                out.resize(static_cast<size_t>(got));
                return true;
            }

            // A strategy map: <stem>.bzn whose mission class is MultSTMission,
            // beside a map ini that is not a "mod". Scripted maps (LuaMission
            // and others) are left out; their own Lua never runs here anyway.
            void AddWorkshopMapsIn(const std::filesystem::path& folder, std::set<std::string>& seen,
                                   std::vector<MapChoice>& out)
            {
                std::error_code ec;
                std::string iniText, bznText;
                for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
                {
                    const std::filesystem::path& ini = it->path();
                    if (_wcsicmp(ini.extension().c_str(), L".ini") != 0)
                        continue;
                    const std::string stem = LowerAscii(ini.stem().string());
                    // Queued names and VFS records hold 16 bytes: "<stem>.lua" + NUL.
                    if (stem.empty() || stem.size() > 11 || seen.count(stem))
                        continue;
                    // Filter on the small .ini before touching the .bzn.
                    if (!ReadSmallFile(ini, iniText, 64 * 1024))
                        continue;
                    if (_stricmp(IniField(iniText, "mapType").c_str(), "mod") == 0)
                        continue;
                    // Co-op missions (CR's campaign ports and others) are also
                    // MultSTMission maps; their tag is the only difference.
                    const std::string tags = LowerAscii(IniField(iniText, "customtags"));
                    if (tags.find("coop") != std::string::npos || tags.find("co-op") != std::string::npos)
                        continue;
                    // MPI, deathmatch and other multiplayer maps can use the same
                    // mission class, but start with an enemy base already built
                    // and their own script (Workshop "Alien Dunes", gameType M).
                    const std::string gameType = IniField(iniText, "gameType");
                    if (!SkirmishPolicy::IsStrategyGameType(gameType.c_str()))
                    {
                        // Deathmatch maps are the bulk and no surprise: not logged.
                        if (_stricmp(gameType.c_str(), "D") != 0)
                            Log(L"[SKIRMISHUI] map %hs left out: gameType %.8hs is not strategy\n", stem.c_str(), gameType.c_str());
                        continue;
                    }
                    const std::filesystem::path bzn = folder / (stem + ".bzn");
                    if (!ReadSmallFile(bzn, bznText, 8u * 1024 * 1024))
                        continue;
                    if (bznText.find("MultSTMission") == std::string::npos)
                        continue;
                    // Object ODF names are plain text in the bzn. Skirmish needs
                    // two pspwn_1 spawn points (checked again at load) and a
                    // geyser for each Recycler; custom geyser/scrap ODFs usually
                    // carry the word in their name or label.
                    LowerAsciiInPlace(bznText);
                    const auto has = [&](const char* token) { return bznText.find(token) != std::string::npos; };
                    // A spawn point's ODF name stands alone; its label starts with
                    // the same text but goes on (binary: "pspwn_18_spawnpnt").
                    unsigned spawns = 0;
                    for (size_t at = bznText.find("pspwn_1"); at != std::string::npos;
                         at = bznText.find("pspwn_1", at + 7))
                    {
                        const char next = at + 7 < bznText.size() ? bznText[at + 7] : '\0';
                        if (!std::isalnum(static_cast<unsigned char>(next)) && next != '_')
                            ++spawns;
                    }
                    if (spawns < 2 || !(has("geiz") || has("geyser")))
                    {
                        Log(L"[SKIRMISHUI] map %hs left out: %hs (%u spawn point(s))\n", stem.c_str(),
                            spawns < 2 ? "fewer than 2 pspwn_1 spawn points" : "no geysers", spawns);
                        continue;
                    }
                    const bool noScrap = !(has("npscr") || has("scrap"));
                    std::string label = IniField(iniText, "missionName");
                    if (label.empty())
                        label = stem;
                    if (label.size() > 18)
                        label = label.substr(0, 16) + "..";
                    seen.insert(stem);
                    out.push_back({ stem, label, false, noScrap, spawns, folder });
                }
            }

            unsigned __stdcall WorkshopMapScanThreadProc(void*)
            {
                const HookEngine::CodeHoldExclusion holdExclusion;
                std::set<std::string> seen;
                for (int i = 0; i < kStockMapCount; ++i)
                    seen.insert(kStockMaps[i]);
                std::vector<MapChoice> found;
                try
                {
                    // Not mission loads: keep them out of the BZN load trace.
                    const BznLoadTraceQuietScope quiet;
                    const auto gameDir = Assets::ResolveAssetRuntimeEnvironment().gameDir;
                    std::vector<std::filesystem::path> roots{ gameDir / "addon" };
                    for (auto& root : Assets::GetContentRootCandidates(gameDir))
                        roots.push_back(std::move(root));
                    std::error_code ec;
                    for (const auto& root : roots)
                    {
                        AddWorkshopMapsIn(root, seen, found);
                        for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
                            if (it->is_directory(ec))
                                AddWorkshopMapsIn(it->path(), seen, found);
                    }
                }
                catch (...)
                {
                }
                {
                    std::lock_guard<std::mutex> lock(g_MapScanMutex);
                    g_ScannedWorkshopMaps = std::move(found);
                    g_MapScanDone = true;
                }
                g_MapScanCv.notify_all();
                return 0;
            }

            // Start the workshop/addon scan off the main UI thread as soon as
            // the shell reaches the main menu, so opening Skirmish does not
            // stall for hundreds of milliseconds reading .ini/.bzn files.
            void StartWorkshopMapPreScan()
            {
                if (!Hooks::AreSkirmishScriptsServed() ||
                    !DeferredModableRebuild::MissionMountArmed() ||
                    !Skirmish::CanMountWorkshopMaps())
                {
                    return;
                }
                std::lock_guard<std::mutex> lock(g_MapScanMutex);
                if (g_MapScanStarted)
                    return;
                g_MapScanStarted = true;
                HANDLE thread = reinterpret_cast<HANDLE>(
                    _beginthreadex(nullptr, 0, &WorkshopMapScanThreadProc, nullptr, 0, nullptr));
                if (thread)
                {
                    SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
                    CloseHandle(thread);
                }
                else
                {
                    g_MapScanStarted = false;
                }
            }

            void BuildMapList()
            {
                if (!g_Maps.empty())
                    return;
                for (int i = 0; i < kStockMapCount; ++i)
                    g_Maps.push_back({ kStockMaps[i], kStockMaps[i], true, false, kStockSpawns[i] });
                // Without CR's skirmish scripts a workshop map's own Lua would
                // run; offer workshop maps only when it can be replaced.
                if (!Hooks::AreSkirmishScriptsServed())
                {
                    Log(L"[SKIRMISHUI] workshop maps not offered: Campaign Reimagined's skirmish scripts are not served\n");
                    return;
                }
                // A single-player mount never finds a multiplayer map; the
                // mission mount bridge mounts it (Skirmish::MountLaunchedMap).
                if (!DeferredModableRebuild::MissionMountArmed() || !Skirmish::CanMountWorkshopMaps())
                {
                    Log(L"[SKIRMISHUI] workshop maps not offered: the mission mount bridge or its rows are unavailable\n");
                    return;
                }
                StartWorkshopMapPreScan();
                std::vector<MapChoice> workshopMaps;
                bool usedBackground = false;
                {
                    std::unique_lock<std::mutex> lock(g_MapScanMutex);
                    if (g_MapScanStarted)
                    {
                        g_MapScanCv.wait(lock, [] { return g_MapScanDone; });
                        workshopMaps = g_ScannedWorkshopMaps;
                        usedBackground = true;
                    }
                }
                if (!usedBackground)
                {
                    // Fallback if thread creation failed.
                    std::set<std::string> seen;
                    for (int i = 0; i < kStockMapCount; ++i)
                        seen.insert(kStockMaps[i]);
                    try
                    {
                        const BznLoadTraceQuietScope quiet;
                        const auto gameDir = Assets::ResolveAssetRuntimeEnvironment().gameDir;
                        std::vector<std::filesystem::path> roots{ gameDir / "addon" };
                        for (auto& root : Assets::GetContentRootCandidates(gameDir))
                            roots.push_back(std::move(root));
                        std::error_code ec;
                        for (const auto& root : roots)
                        {
                            AddWorkshopMapsIn(root, seen, workshopMaps);
                            for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
                                if (it->is_directory(ec))
                                    AddWorkshopMapsIn(it->path(), seen, workshopMaps);
                        }
                    }
                    catch (...)
                    {
                    }
                }
                for (auto& m : workshopMaps)
                    g_Maps.push_back(std::move(m));
                Log(L"[SKIRMISHUI] maps: %u stock, %u workshop/addon\n", static_cast<unsigned>(kStockMapCount),
                    static_cast<unsigned>(g_Maps.size() - kStockMapCount));
            }

            std::string IniString(const char* key)
            {
                std::string value;
                if (!TryGetUserConfigString("Skirmish", key, value))
                    return std::string();
                return TrimAsciiCopy(value);
            }

            int FactionOf(const std::string& recycler, int fallback)
            {
                State& s = g_State;
                if (recycler.empty())
                    return fallback;
                for (size_t i = 0; i < s.factions.size(); ++i)
                    if (_stricmp(recycler.c_str(), s.factions[i].recycler) == 0)
                        return static_cast<int>(i);
                const char* text = s.owned.emplace_back(recycler).c_str();
                s.factions.push_back({ text, text });
                return static_cast<int>(s.factions.size()) - 1;
            }

            void RebuildShips()
            {
                State& s = g_State;
                s.ships.clear();
                const char letter = s.factions[s.player].recycler[0];
                for (const Ship& ship : kShips)
                    if (ship.odf[0] == letter)
                        s.ships.push_back(&ship);
            }

            void LoadState()
            {
                g_State = State();
                State& s = g_State;
                s.factions.assign(kFactions, kFactions + kFactionCount);
                s.scraps.assign(kScraps, kScraps + kScrapCount);
                BuildMapList();
                const std::string map = IniString("LastMap");
                for (size_t i = 0; i < g_Maps.size(); ++i)
                    if (_stricmp(map.c_str(), g_Maps[i].stem.c_str()) == 0)
                        s.map = static_cast<int>(i);
                s.player = FactionOf(IniString("PlayerRecycler"), 0);
                s.ai = FactionOf(IniString("AiRecycler"), 1);
                s.ai2Faction = FactionOf(IniString("Ai2Recycler"), 2);
                const auto diffOf = [](const std::string& v) {
                    if (v.empty())
                        return 0;
                    const int d = atoi(v.c_str());
                    return (d >= 0 && d <= 4 && v.find_first_not_of("0123456789") == std::string::npos) ? d + 1 : 0;
                };
                s.aiDiff = diffOf(IniString("AiDifficulty"));
                s.ai2Diff = diffOf(IniString("Ai2Difficulty"));
                const std::string ai2 = IniString("Ai2");
                for (int i = 0; i < kAi2Count; ++i)
                    if (_stricmp(ai2.c_str(), kAi2Keys[i]) == 0)
                        s.ai2 = i;
                const std::string wreckers = IniString("AiWreckers");
                s.wreckers = wreckers.empty() || atoi(wreckers.c_str()) != 0;
                const std::string mode = IniString("AiMode");
                for (int i = 0; i < kModeCount; ++i)
                    if (_stricmp(mode.c_str(), kModes[i].key) == 0)
                        s.mode = i;
                // "auto": the AI faction's own plan (skirm_<xx>.aip). The old
                // default inst01.aip builds CCA units only, so it reads as auto.
                s.plans.push_back("auto");
                const std::string plan = IniString("AiPlan");
                if (!plan.empty() && _stricmp(plan.c_str(), "inst01.aip") != 0 && _stricmp(plan.c_str(), "auto") != 0)
                {
                    s.plans.push_back(plan);
                    s.plan = 1;
                }
                const int scrap = atoi(IniString("StartScrap").c_str());
                if (scrap > 0)
                {
                    bool known = false;
                    for (int i = 0; i < kScrapCount; ++i)
                        if (kScraps[i] == scrap)
                        {
                            s.scrap = i;
                            known = true;
                        }
                    if (!known)
                    {
                        s.scraps.push_back(scrap);
                        s.scrap = kScrapCount;
                    }
                }
                RebuildShips();
                const std::string ship = IniString("PlayerShip");
                for (size_t i = 0; i < s.ships.size(); ++i)
                    if (_stricmp(ship.c_str(), s.ships[i]->odf) == 0)
                        s.ship = static_cast<int>(i) + 1;
                if (!ship.empty() && s.ship == 0)
                {
                    const char* text = s.owned.emplace_back(ship).c_str();
                    s.ships.push_back(&s.extraShips.emplace_back(Ship{ text, text }));
                    s.ship = static_cast<int>(s.ships.size());
                }
            }

            // aiCore runs only from Campaign Reimagined's scripts; without them
            // every mode plays the build plan (Skirmish falls back on its own).
            bool AiCoreAvailable() { return Hooks::AreSkirmishScriptsServed(); }

            const char* ModeNote()
            {
                if (g_State.mode != 0 && !AiCoreAvailable())
                    return ShimText("openshim_ui:skirmish_note_nocr", "Needs Campaign Reimagined: plan used.");
                if (g_State.mode == kStrategyMode && !Hooks::IsSkirmishStrategyServed())
                    return ShimText("openshim_ui:skirmish_note_oldcr", "Update Campaign Reimagined: plan used.");
                switch (g_State.mode)
                {
                case kStrategyMode: return ShimText("openshim_ui:skirmish_note_strategy", "Experimental: AI plays by your rules.");
                case 0: return ShimText("openshim_ui:skirmish_note_basic", "Classic AI that follows its build plan.");
                case 1: return ShimText("openshim_ui:skirmish_note_dynamic", "Plan builds the base; aiCore leads units.");
                default: return ShimText("openshim_ui:skirmish_note_advanced", "aiCore builds, expands and attacks.");
                }
            }

            const char* DiffLabel(int i)
            {
                switch (i)
                {
                case 1: return ShimText("openshim_ui:skirmish_diff_0", "Very Easy");
                case 2: return ShimText("openshim_ui:skirmish_diff_1", "Easy");
                case 3: return ShimText("openshim_ui:skirmish_diff_2", "Normal");
                case 4: return ShimText("openshim_ui:skirmish_diff_3", "Hard");
                case 5: return ShimText("openshim_ui:skirmish_diff_4", "Very Hard");
                default: return ShimText("openshim_ui:skirmish_diff_game", "Game setting");
                }
            }

            // The note under the rows: the mode note, unless a second AI is
            // picked on a map with too few spawn points for it.
            const char* NoteText()
            {
                if (g_State.ai2 != 0 && !g_Maps.empty() && g_Maps[g_State.map].spawns < 3)
                    return ShimText("openshim_ui:skirmish_note_ai2_spawns", "This map has 2 spawns: no second AI.");
                return ModeNote();
            }

            std::string ValueText(int row)
            {
                const State& s = g_State;
                switch (row)
                {
                case RowMap: return g_Maps[s.map].label;
                case RowPlayer: return s.factions[s.player].name;
                case RowAi: return s.factions[s.ai].name;
                case RowMode: return kModes[s.mode].label;
                case RowAiDiff: return DiffLabel(s.aiDiff);
                case RowAi2:
                    return s.ai2 == 1   ? ShimText("openshim_ui:skirmish_ai2_ally", "Ally")
                           : s.ai2 == 2 ? ShimText("openshim_ui:skirmish_ai2_enemy", "Enemy")
                           : s.ai2 == 3 ? ShimText("openshim_ui:skirmish_ai2_ffa", "Free-for-all")
                                        : ShimText("openshim_ui:skirmish_ai2_off", "Off");
                case RowAi2Faction: return s.ai2 == 0 ? std::string("-") : std::string(s.factions[s.ai2Faction].name);
                case RowAi2Diff: return s.ai2 == 0 ? std::string("-") : std::string(DiffLabel(s.ai2Diff));
                case RowWreckers:
                    // Only CR's aiCore builds wreckers; the plans have none.
                    if (s.mode == 0 || !AiCoreAvailable())
                        return "-";
                    return s.wreckers ? ShimText("openshim_ui:skirmish_wreckers_on", "On")
                                      : ShimText("openshim_ui:skirmish_wreckers_off", "Off");
                case RowScrap: return std::to_string(s.scraps[s.scrap]);
                case RowShip:
                    return s.ship == 0 ? std::string(ShimText("openshim_ui:skirmish_ship_default", "Map default"))
                                       : std::string(s.ships[s.ship - 1]->name);
                }
                return std::string();
            }

            // `<stem>.des` through the game file system; empty when there is none.
            std::string DesText(const std::string& stem)
            {
                const std::string file = stem + ".des";
                return DesReader::Bind() && DesReader::ResourceExists(file) ? DesReader::LoadPage(file) : std::string();
            }

            // One label per line; the ones past the text are blanked.
            void SetInfoLines(void* const* labels, int count, const std::vector<std::string>& lines, float width)
            {
                for (int i = 0; i < count; ++i)
                    Shell::SetLabelText(labels[i], i < static_cast<int>(lines.size())
                                                       ? Hooks::FitShellLabelText(lines[i], width).c_str()
                                                       : "");
            }

            // The ship box: the 3D model of the picked ship and the stock lobby's
            // description of it, or nothing for the map's own.
            void RefreshShip()
            {
                const State& s = g_State;
                const std::string odf = s.ship != 0 ? s.ships[s.ship - 1]->odf : "";
                const std::string mesh = odf.empty() ? std::string() : VehiclePreview::MeshStemForOdf(odf);
                std::string text = odf.empty() ? std::string() : DesText(odf);
                // The pilots' .des is named after their mesh (asuser: aspilo.des).
                // Not for other ships: a modded one may share a stock mesh only.
                if (text.empty() && odf.size() == 6 && odf.compare(2, 4, "user") == 0)
                    text = DesText(mesh);
                SetInfoLines(s.shipLines, kShipLines,
                             SkirmishInfoPolicy::ShipLines(text, kShipLines,
                                                           [](const std::string& line) {
                                                               return Hooks::FitShellLabelText(line, kShipLineW) == line;
                                                           }),
                             kShipLineW);
                if (!s.previewOpen)
                    return;
                if (odf.empty() || !VehiclePreview::Show(mesh))
                    VehiclePreview::Hide();
            }

            // The facts under the map picture, from the map's .des. A workshop
            // map's folder is not mounted here, so its files are read there:
            // <stem>.mpdes first, which the waiting room shows in place of the
            // .des (map_folder_items.h).
            void RefreshMapFacts()
            {
                const MapChoice& map = g_Maps[g_State.map];
                std::vector<std::string> facts;
                if (map.stock)
                    facts = SkirmishInfoPolicy::MapFacts(DesText(map.stem));
                else if (!map.folder.empty())
                {
                    std::string text;
                    for (const char* ext : { ".mpdes", ".des" })
                        if (facts.empty() && ReadSmallFile(map.folder / (map.stem + ext), text, 64 * 1024))
                            facts = SkirmishInfoPolicy::MapFacts(text);
                }
                SetInfoLines(g_State.mapFacts, kMapFacts, facts, kMapFactW);
            }

            // The MP lobby's map picture: the <map>.bmp each map ships (the
            // /shellmap render). The shell never mounts a workshop map's
            // folder, so its picture is a PNG copy of the file there
            // (SkirmishThumbPolicy). Hidden when the map has none.
            bool g_StatusIsScrapNote = false;
            bool g_StatusHasMessage = false;  // SetStatus text the note must not replace

            // Workshop map stem -> its picture's texture name, empty when it
            // has none or it could not be copied. Copied once per process.
            std::map<std::string, std::string> g_FolderThumbs;

            // The texture to show for `map`, or empty (SkirmishThumbPolicy).
            std::string ThumbTexture(const MapChoice& map)
            {
                namespace Thumb = SkirmishThumbPolicy;
                if (!map.stock)
                {
                    const auto cached = g_FolderThumbs.find(map.stem);
                    if (cached != g_FolderThumbs.end())
                        return cached->second;
                }
                std::error_code ec;
                const std::filesystem::path bmp = map.folder / Thumb::BmpName(map.stem);
                const bool mounted = map.stock && DesReader::ImageExists(Thumb::BmpName(map.stem));
                const bool onDisk = !map.stock && !map.folder.empty() && std::filesystem::is_regular_file(bmp, ec);
                std::string texture;
                switch (Thumb::Pick(map.stock, mounted, onDisk))
                {
                case Thumb::Source::Mounted:
                    texture = Thumb::BmpName(map.stem);
                    break;
                case Thumb::Source::MapFolder:
                    if (Hooks::WriteUiImageCopy(bmp, Thumb::CopyTextureName(map.stem)))
                        texture = Thumb::CopyTextureName(map.stem);
                    break;
                case Thumb::Source::None:
                    break;
                }
                if (map.stock)
                    return texture;
                Log(L"[SKIRMISHUI] map %hs picture: %hs\n", map.stem.c_str(),
                    !texture.empty() ? texture.c_str() : onDisk ? "copy failed, hidden" : "none in its folder");
                g_FolderThumbs[map.stem] = texture;
                return texture;
            }

            void RefreshThumb()
            {
                State& s = g_State;
                if (!s.thumb)
                    return;
                const std::string name = g_BzrFn_SetTextureOff ? ThumbTexture(g_Maps[s.map]) : std::string();
                const bool have = !name.empty();
                if (have && s.thumbTexture != name)
                {
                    g_BzrFn_SetTextureOff(s.thumb, name.c_str());
                    s.thumbTexture = name;
                }
                if (g_BzrFn_UiSetActive)
                    g_BzrFn_UiSetActive(s.thumb, have ? 1 : 0);
                // The note owns the status line only while it shows; other
                // messages (off, single player only, write failed) stay.
                if (!s.status)
                    return;
                if (g_StatusHasMessage)
                    return;
                if (g_Maps[s.map].noScrap)
                {
                    Shell::SetLabelText(s.status, ShimText("openshim_ui:skirmish_map_no_scrap",
                                                           "No scrap pools on this map: slow economy."));
                    g_StatusIsScrapNote = true;
                }
                else if (g_StatusIsScrapNote)
                {
                    Shell::SetLabelText(s.status, "");
                    g_StatusIsScrapNote = false;
                }
            }

            void RefreshRow(int row)
            {
                if (row == RowMap)
                {
                    RefreshThumb();
                    RefreshMapFacts();
                }
                if (g_State.values[row])
                    Shell::SetLabelText(g_State.values[row], ValueText(row).c_str());
                if (row == RowShip)
                    RefreshShip();
                if ((row == RowMode || row == RowAi2 || row == RowMap) && g_State.note)
                    Shell::SetLabelText(g_State.note, NoteText());
            }

            void RefreshAll()
            {
                for (int r = 0; r < RowCount; ++r)
                    RefreshRow(r);
            }

            int Wrap(int value, int step, int count)
            {
                return ((value + step) % count + count) % count;
            }

            template <int R>
            void __cdecl OnCycle(int step)
            {
                State& s = g_State;
                switch (R)
                {
                case RowMap: s.map = Wrap(s.map, step, static_cast<int>(g_Maps.size())); break;
                case RowPlayer:
                    s.player = Wrap(s.player, step, static_cast<int>(s.factions.size()));
                    RebuildShips();
                    s.ship = 0;  // ships are per faction
                    RefreshRow(RowShip);
                    break;
                case RowAi: s.ai = Wrap(s.ai, step, static_cast<int>(s.factions.size())); break;
                case RowMode:
                    s.mode = Wrap(s.mode, step, kModeCount);
                    RefreshRow(RowWreckers);
                    break;
                case RowWreckers:
                    if (s.mode != 0 && AiCoreAvailable())
                        s.wreckers = !s.wreckers;
                    break;
                case RowAiDiff: s.aiDiff = Wrap(s.aiDiff, step, kDiffCount); break;
                case RowAi2:
                    s.ai2 = Wrap(s.ai2, step, kAi2Count);
                    RefreshRow(RowAi2Faction);
                    RefreshRow(RowAi2Diff);
                    break;
                case RowAi2Faction:
                    if (s.ai2 != 0)
                        s.ai2Faction = Wrap(s.ai2Faction, step, static_cast<int>(s.factions.size()));
                    break;
                case RowAi2Diff:
                    if (s.ai2 != 0)
                        s.ai2Diff = Wrap(s.ai2Diff, step, kDiffCount);
                    break;
                case RowScrap: s.scrap = Wrap(s.scrap, step, static_cast<int>(s.scraps.size())); break;
                case RowShip: s.ship = Wrap(s.ship, step, static_cast<int>(s.ships.size()) + 1); break;
                }
                RefreshRow(R);
            }

            template <int R>
            void __cdecl OnPrev()
            {
                OnCycle<R>(-1);
            }

            template <int R>
            void __cdecl OnNext()
            {
                OnCycle<R>(1);
            }

            void SetStatus(const char* text)
            {
                if (g_State.status)
                    Shell::SetLabelText(g_State.status, text);
                g_StatusIsScrapNote = false;
                g_StatusHasMessage = text && *text;
            }

            void __cdecl OnBackClicked()
            {
                Shell::Back(Shell::LiveScreen(Shell::kSkirmishScreenId));
            }

            void __cdecl OnLaunchClicked()
            {
                const State& s = g_State;
                if (g_Launching)
                    return;
                if (!Skirmish::IsActive())
                {
                    SetStatus(ShimText("openshim_ui:skirmish_off", "Skirmish is off: set [Skirmish] Enabled = 1 and restart"));
                    return;
                }
                if (!IsSinglePlayerSession())
                {
                    SetStatus(ShimText("openshim_ui:skirmish_sp_only", "Skirmish is single player only."));
                    return;
                }
                const std::string scrap = std::to_string(s.scraps[s.scrap]);
                const std::string plan = s.plans[s.plan];
                const char* ship = s.ship == 0 ? "" : s.ships[s.ship - 1]->odf;
                // Difficulty "Game setting" writes -1 (an empty value would read
                // as 0, Very Easy): both sides then use the game's difficulty.
                const std::string aiDiff = std::to_string(s.aiDiff - 1);
                const std::string ai2Diff = std::to_string(s.ai2Diff - 1);
                const ShimConfigValue values[] = {
                    { "Skirmish", "PlayerRecycler", s.factions[s.player].recycler },
                    { "Skirmish", "AiRecycler", s.factions[s.ai].recycler },
                    { "Skirmish", "AiDifficulty", aiDiff.c_str() },
                    { "Skirmish", "Ai2", kAi2Keys[s.ai2] },
                    { "Skirmish", "Ai2Recycler", s.factions[s.ai2Faction].recycler },
                    { "Skirmish", "Ai2Difficulty", ai2Diff.c_str() },
                    { "Skirmish", "AiMode", kModes[s.mode].key },
                    { "Skirmish", "AiWreckers", s.wreckers ? "1" : "0" },
                    { "Skirmish", "AiPlan", plan.c_str() },
                    { "Skirmish", "StartScrap", scrap.c_str() },
                    { "Skirmish", "PlayerShip", ship },
                    { "Skirmish", "LastMap", g_Maps[s.map].stem.c_str() },
                };
                if (!WriteShimUserConfigValues(values, sizeof(values) / sizeof(values[0])))
                {
                    SetStatus(ShimText("openshim_ui:skirmish_write_failed", "Could not save openshim.ini."));
                    return;
                }
                Skirmish::ReloadConfig();
                const MapChoice& map = g_Maps[s.map];
                Skirmish::SetLaunchedMap(map.stock ? "" : map.stem.c_str());
                const std::string bzn = map.stem + ".bzn";
                const char* why = nullptr;
                if (!IaLaunch::Launch(bzn.c_str(), &why))
                {
                    Skirmish::SetLaunchedMap("");
                    Log(L"[SKIRMISHUI] launch of %hs failed: %hs\n", bzn.c_str(), why ? why : "unknown");
                    SetStatus(why ? why : "Launch failed.");
                    return;
                }
                g_Launching = true;
                Log(L"[SKIRMISHUI] launched %hs\n", bzn.c_str());
            }

            // ---- build ----

            const char* RowLabel(int row)
            {
                switch (row)
                {
                case RowMap: return ShimText("openshim_ui:skirmish_row_map", "Map");
                case RowPlayer: return ShimText("openshim_ui:skirmish_row_player", "Your faction");
                case RowAi: return ShimText("openshim_ui:skirmish_row_ai", "AI faction");
                case RowAiDiff: return ShimText("openshim_ui:skirmish_row_ai_diff", "AI difficulty");
                case RowMode: return ShimText("openshim_ui:skirmish_row_mode", "AI mode");
                case RowAi2: return ShimText("openshim_ui:skirmish_row_ai2", "Second AI");
                case RowAi2Faction: return ShimText("openshim_ui:skirmish_row_ai2_faction", "Second AI faction");
                case RowAi2Diff: return ShimText("openshim_ui:skirmish_row_ai2_diff", "Second AI difficulty");
                case RowWreckers: return ShimText("openshim_ui:skirmish_row_wreckers", "AI wreckers");
                case RowScrap: return ShimText("openshim_ui:skirmish_row_scrap", "Start scrap");
                default: return ShimText("openshim_ui:skirmish_row_ship", "Starting ship");
                }
            }

            struct Containers
            {
                void* panel;     // the full-screen overlay: layout space for everything
                void* settings;  // parent of the settings box widgets
                void* map;       // parent of the map box widgets
                void* ship;      // parent of the ship box widgets
                const Shell::ButtonSkin* skin;
            };

            Shell::Rect Inset(const Shell::Rect& r)
            {
                return { r.x + kTextInset, r.y + kTextTop, r.w - 2.0f * kTextInset, r.h - kTextTop };
            }

            void AddArrows(const Containers& c, void* parent, int row, const Shell::Rect& prev, const Shell::Rect& next,
                           void(__cdecl* onPrev)(), void(__cdecl* onNext)())
            {
                char name[48] = {};
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_Prev%d", row);
                Shell::AddButton(parent, c.panel, name, prev, "<", *c.skin, 1.0f, 0.0f, onPrev);
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_Next%d", row);
                Shell::AddButton(parent, c.panel, name, next, ">", *c.skin, 1.0f, 0.0f, onNext);
            }

            void AddInfoLabel(const Containers& c, void* parent, const char* kind, int i, const Shell::Rect& r, void*& out)
            {
                char name[48] = {};
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_%s%d", kind, i);
                out = Shell::AddLabel(parent, c.panel, name, r, "");
            }

            template <int R>
            void BuildRow(const Containers& c)
            {
                const float y = kRowY + kRowPitch * static_cast<float>(R);
                char name[48] = {};
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_Label%d", R);
                Shell::AddLabel(c.settings, c.panel, name, Inset({ kRowX, y, kLabelW, kRowH }), RowLabel(R));
                _snprintf_s(name, _TRUNCATE, "OpenShimSkirmish_Value%d", R);
                g_State.values[R] =
                    Shell::AddLabel(c.settings, c.panel, name, Inset({ kValueX, y, kValueW, kRowH }), "");
                AddArrows(c, c.settings, R, { kPrevX, y, kArrowW, kRowH }, { kNextX, y, kArrowW, kRowH }, &OnPrev<R>,
                          &OnNext<R>);
            }

            void AddHeader(const Containers& c, void* parent, const char* name, const Shell::Rect& box, const char* text)
            {
                Shell::AddLabel(parent, c.panel, name, { box.x + kHeaderInset, box.y, box.w - 2.0f * kHeaderInset, kHeaderH },
                                text);
            }

            // Without the painted panel: a plate per box. A plate takes input before its
            // later siblings, so each box's widgets are its children (campaign_reset.cpp).
            void* BoxContainer(void* panel, const char* name, const Shell::Rect& box, bool painted)
            {
                if (painted || !Shell::IsTextureDeployed("uiplate.png"))
                    return panel;
                void* plate = Shell::AddPanel(panel, panel, name, box, "uiplate.png", Shell::kControlFlags);
                return plate ? plate : panel;
            }

            bool BuildSkirmishScreen(void* screen)
            {
                g_Launching = false;
                LoadState();
                const bool painted = Shell::IsTextureDeployed(kPanelTexture) &&
                                     Shell::IsTextureDeployed("osh_tool_hv.png") &&
                                     Shell::IsTextureDeployed("osh_tool_ck.png");
                if (!painted)
                    Log(L"[SKIRMISHUI] painted panel not deployed; plates and stock skins\n");
                void* panel = Shell::AddPanel(screen, nullptr, "OpenShimSkirmish_Overlay",
                                              { 0.0f, 0.0f, 1440.0f, 1080.0f }, painted ? kPanelTexture : nullptr);
                if (!panel)
                    return false;
                Containers c{ panel, nullptr, nullptr, nullptr, painted ? &kToolSkin : &kScreenSkin };
                c.settings = BoxContainer(panel, "OpenShimSkirmish_SettingsPlate", kSettingsBox, painted);
                c.map = BoxContainer(panel, "OpenShimSkirmish_MapPlate", kMapBox, painted);
                c.ship = BoxContainer(panel, "OpenShimSkirmish_ShipPlate", kShipBox, painted);
                Shell::AddLabel(panel, panel, "OpenShimSkirmish_Title", kTitleRect,
                                ShimText("openshim_ui:skirmish_title", "SKIRMISH"), Shell::kTitleLabelFlags);

                AddHeader(c, c.settings, "OpenShimSkirmish_SettingsHeader", kSettingsBox,
                          ShimText("openshim_ui:skirmish_settings", "BATTLE"));
                BuildRow<RowPlayer>(c);
                BuildRow<RowAi>(c);
                BuildRow<RowAiDiff>(c);
                BuildRow<RowMode>(c);
                BuildRow<RowWreckers>(c);
                BuildRow<RowScrap>(c);
                BuildRow<RowAi2>(c);
                BuildRow<RowAi2Faction>(c);
                BuildRow<RowAi2Diff>(c);
                g_State.note = Shell::AddLabel(c.settings, panel, "OpenShimSkirmish_Note", Inset(kNoteRect), "");

                AddHeader(c, c.ship, "OpenShimSkirmish_ShipHeader", kShipBox,
                          ShimText("openshim_ui:skirmish_row_ship", "Starting ship"));
                // The 3D model sits in the preview square; before the ship labels so
                // they draw over nothing of it.
                g_State.previewOpen = false;
                VehiclePreview::Open(c.ship, kPreviewRect, "OpenShimSkirmish_Preview");
                g_State.previewOpen = true;
                g_State.values[RowShip] =
                    Shell::AddLabel(c.ship, panel, "OpenShimSkirmish_ValueShip", Inset(kShipNameRect), "");
                AddArrows(c, c.ship, RowShip, kShipPrevRect, kShipNextRect, &OnPrev<RowShip>, &OnNext<RowShip>);
                for (int i = 0; i < kShipLines; ++i)
                    AddInfoLabel(c, c.ship, "ShipInfo", i,
                                 { kShipInfoRect.x + kTextInset, kShipInfoRect.y + kInfoTop + kInfoLineH * static_cast<float>(i),
                                   kShipLineW, kInfoLineH },
                                 g_State.shipLines[i]);

                // The map box header is the picked map's name.
                g_State.values[RowMap] = Shell::AddLabel(
                    c.map, panel, "OpenShimSkirmish_ValueMap",
                    { kMapBox.x + kHeaderInset, kMapBox.y, kMapBox.w - 2.0f * kHeaderInset, kHeaderH }, "");
                g_State.thumb = Shell::AddPanel(c.map, panel, "OpenShimSkirmish_Thumb", kThumbRect, nullptr,
                                               Shell::kControlFlags);
                AddArrows(c, c.map, RowMap, kMapPrevRect, kMapNextRect, &OnPrev<RowMap>, &OnNext<RowMap>);
                for (int i = 0; i < kMapFacts; ++i)
                    AddInfoLabel(c, c.map, "MapInfo", i,
                                 { kMapInfoRect.x + kTextInset + (i % 2 ? kMapInfoRect.w / 2.0f : 0.0f),
                                   kMapInfoRect.y + kInfoTop + kInfoLineH * static_cast<float>(i / 2), kMapFactW, kInfoLineH },
                                 g_State.mapFacts[i]);

                Shell::AddButton(panel, panel, "OpenShimSkirmish_Launch", kLaunchRect,
                                 ShimText("openshim_ui:skirmish_launch", "LAUNCH"), *c.skin, 1.0f, 0.0f,
                                 &OnLaunchClicked);
                g_State.status = Shell::AddLabel(panel, panel, "OpenShimSkirmish_Status", kStatusRect, "");
                g_StatusIsScrapNote = false;
                g_StatusHasMessage = false;
                if (!Skirmish::IsActive())
                    SetStatus(ShimText("openshim_ui:skirmish_off", "Skirmish is off: set [Skirmish] Enabled = 1 and restart"));
                const bool back = Shell::AddButton(panel, nullptr, "OpenShimSkirmish_Back", kBackRect,
                                                   ShimText("openshim_ui:back", "Back"), Shell::kSkinTopCorner, 1.0f,
                                                   kBackTextOffset, &OnBackClicked) != nullptr;
                RefreshAll();
                return back;
            }

            void OnSkirmishClosed(void*)
            {
                VehiclePreview::CloseFor("OpenShimSkirmish_Preview");
                g_State = State();
            }

            void OnSkirmishTick(void*)
            {
                VehiclePreview::Tick();
            }

            // ---- Instant Action button ----

            void __cdecl OnSkirmishButtonClicked()
            {
                Log(L"[SKIRMISHUI] SKIRMISH clicked\n");
                if (!g_IaScreen || !Shell::RequestScreen(g_IaScreen, Shell::kSkirmishScreenId))
                    Log(L"[SKIRMISHUI] could not request the Skirmish screen\n");
            }

            // Main menu (stock screen 1): a workshop map latch that was used
            // ends here, so Load Game and later stock loads do not inherit it.
            void OnMainMenuBuilt(void* /*screen*/)
            {
                Skirmish::OnMainMenuBuilt();
                if (g_Active && !EnvFlagEnabled("OPENSHIM_DISABLE_SKIRMISH"))
                    StartWorkshopMapPreScan();
            }

            void OnInstantActionBuilt(void* screen)
            {
                Skirmish::SetLaunchedMap("");  // a plain IA load of a workshop map stays stock
                if (!g_Active || !screen || EnvFlagEnabled("OPENSHIM_DISABLE_SKIRMISH"))
                    return;
                void* vtable = nullptr;
                if (!ReadPointerSeh(screen, 0, vtable) ||
                    !VtableTypeNameMatches(reinterpret_cast<uintptr_t>(vtable), kInstantActionRtti))
                {
                    Log(L"[SKIRMISHUI] stock screen 0x1B is not cUI_InstantAction; no button\n");
                    return;
                }
                void* middle = nullptr;
                if (!ReadPointerSeh(screen, kIaMiddleOverlay, middle) || !middle)
                    return;
                g_IaScreen = screen;
                if (!Shell::AddButton(middle, middle, "OpenShimSkirmish_Button", kButtonRect,
                                      ShimText("openshim_ui:skirmish_button", "SKIRMISH"), Shell::kSkinToMainMenu,
                                      1.0f, 0.0f, &OnSkirmishButtonClicked))
                    Log(L"[SKIRMISHUI] SKIRMISH button not built\n");
            }
        }

        // Mode stress `ui skirmish`: the stock screen that carries the button.
        uint32_t SkirmishStressScreen(const char*& why)
        {
            why = g_Active ? nullptr : "the Skirmish screen is not installed";
            return why ? 0 : kInstantActionScreenId;
        }

        bool IsSkirmishWorkshopMap(const char* stem)
        {
            if (!stem || !stem[0])
                return false;
            BuildMapList();
            for (const MapChoice& map : g_Maps)
                if (!map.stock && _stricmp(map.stem.c_str(), stem) == 0)
                    return true;
            return false;
        }

        void InstallSkirmishScreenIfPossible()
        {
            if (g_Active || g_GaveUp)
                return;
            if (!g_BzrFn_ButtonCtor || !g_BzrFn_LabelCtor || !g_BzrFn_OverlayCtor || !g_BzrFn_AddChild ||
                !g_BzrFn_UiSetActive || !g_BzrFn_SetOnClick || !g_BzrFn_SetTextureOff || !g_BzrFn_SetTextureOver ||
                !g_BzrFn_SetTextureOn || !g_BzrFn_SetButtonLabel)
                return;
            g_GaveUp = true;  // every early return below is final
            VehiclePreview::Bind();
            if (!Shell::RegisterScreen({ Shell::kSkirmishScreenId, "Skirmish", &BuildSkirmishScreen,
                                         &OnSkirmishClosed, &OnSkirmishTick }))
            {
                Log(L"[SKIRMISHUI] shell screens unavailable; off\n");
                return;
            }
            g_Active = true;
            if (!Shell::ObserveStockScreen(kInstantActionScreenId, &OnInstantActionBuilt))
            {
                g_Active = false;
                Log(L"[SKIRMISHUI] shell screen factory unavailable; off\n");
                return;
            }
            if (!Shell::ObserveStockScreen(kMainMenuScreenId, &OnMainMenuBuilt))
                Log(L"[SKIRMISHUI] main menu not observed; a used workshop map latch clears only on Instant Action\n");
            g_GaveUp = false;
            Log(L"[SKIRMISHUI] installed (Instant Action button, shell screen 0x%X)\n", Shell::kSkirmishScreenId);
        }
    }
}
