// save_side_data.cpp
// BZR Open Shim - what a stock save loses.
//
//   1. A MAS Grenade switches a unit's team for ten seconds (#1826). The save
//      holds the switched team but not the grenade that would switch it back, so
//      after a load the unit stays on the wrong side. The unit gets its own team
//      back just before the save; in the running game the grenade switches it
//      again on its next tick.
//   2. The text a script passes to AddObjective (#1827) is not in the save, so
//      those objectives were gone after a load. The texts go into a small file
//      next to the save and are handed back when the panel is rebuilt. The save
//      itself is unchanged, and the file is ignored unless it was written for
//      exactly that save. A script that adds the same objective again after the
//      load replaces the restored one instead of doubling it.
//   3. Producer rally points are OpenShim's own and were gone after a load.
//      They get a side file of the same kind; producer_rally_points.cpp puts
//      them back once the loaded mission runs.
//
// Offsets and entry contracts were read on exact GOG Redux 2.2.301.
#include "save_side_data.h"

#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"
#include "rally_save_policy.h"
#include "save_side_data_policy.h"
#include "skirmish.h"

#include <Windows.h>

#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Data = SaveSideData;

            constexpr char kMissionSaveName[] = "Save Side Data Mission Save";
            constexpr char kNormalSaveName[] = "Save Side Data Normal Save";
            constexpr char kLoadName[] = "Save Side Data Load";
            constexpr char kPanelAddName[] = "Objective Text Panel Load";
            constexpr char kScriptAddName[] = "Objective Text Script Add";

            constexpr wchar_t kExtension[] = L".openshim-objectives";
            constexpr wchar_t kRallyExtension[] = L".openshim-rallies";
            constexpr uintmax_t kMaxSaveBytes = 256u * 1024u * 1024u;

            // Objective panel: count, then entries of name[16], text, colour.
            constexpr size_t kPanelCount = 0x08;
            constexpr size_t kPanelEntries = 0x0C;
            constexpr size_t kPanelEntrySize = 0x18;
            constexpr size_t kPanelEntryText = 0x10;

            // TeamSwitcher.
            constexpr size_t kSwitcherShared = 0x14;
            constexpr size_t kSwitcherTarget = 0xF0;
            constexpr size_t kSwitcherTeam = 0x138;
            constexpr size_t kSharedFlags = 0x14;
            constexpr uint32_t kSharedEnded = 0x200;
            // Unit: the team interface, whose slots 1 and 2 read and set it.
            constexpr size_t kUnitTeamInterface = 0x18;

            using FnSaveGame = uint32_t(__cdecl*)(char* path, int type);
            using FnLoadGame = uint32_t(__cdecl*)(char* path, int headerOnly);
            using FnPanelAdd = void(__thiscall*)(void* self, const char* name, uint32_t color, float seconds,
                                                 const char* text);
            using FnPanelRemove = void(__thiscall*)(void* self, const char* name);
            using FnItemSize = int(__cdecl*)(const char* name);
            using FnObjectFromHandle = void*(__cdecl*)(int handle);
            using FnSimulate = void(__thiscall*)(void* self, float seconds);

            FnSaveGame g_SaveGame = nullptr;
            FnLoadGame g_LoadGame = nullptr;
            FnPanelAdd g_PanelAdd = nullptr;
            FnPanelRemove g_PanelRemove = nullptr;
            FnItemSize g_ItemSize = nullptr;
            uint8_t* g_Panel = nullptr;

            FnSimulate g_SwitcherSimulate = nullptr;
            FnObjectFromHandle g_ObjectFromHandle = nullptr;

            Data::TeamSwitches g_Switches;
            std::vector<Data::ObjectiveText> g_Pending;  // texts for the load in progress
            uint32_t g_PendingIndex = 0;
            std::vector<std::string> g_Restored;         // names whose text we put back

            template <typename T>
            T& Field(void* base, size_t offset)
            {
                return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
            }

            bool BindPanel()
            {
                static const bool bound = [] {
                    uint32_t panel = 0, remove = 0, itemSize = 0;
                    const HookEngine::EngineRow rows[] = {
                        { "ObjectivePanel", &panel },
                        { "ObjectiveListRemove", &remove },
                        { "ResourceItemSize", &itemSize },
                    };
                    if (!HookEngine::BindEngineRows("Objective texts in saves", rows))
                        return false;
                    g_Panel = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(panel));
                    g_PanelRemove = reinterpret_cast<FnPanelRemove>(static_cast<uintptr_t>(remove));
                    g_ItemSize = reinterpret_cast<FnItemSize>(static_cast<uintptr_t>(itemSize));
                    return true;
                }();
                return bound;
            }

            // --- 1. team switches -------------------------------------------

            void* TeamInterface(void* unit)
            {
                return static_cast<uint8_t*>(unit) + kUnitTeamInterface;
            }

            int TeamOf(void* unit)
            {
                void* const face = TeamInterface(unit);
                using Fn = int(__thiscall*)(void*);
                return (*reinterpret_cast<Fn**>(face))[1](face);
            }

            void SetTeamOf(void* unit, int team)
            {
                void* const face = TeamInterface(unit);
                using Fn = void(__thiscall*)(void*, int);
                (*reinterpret_cast<Fn**>(face))[2](face, team);
            }

            void* SwitcherTargetUnit(void* self)
            {
                const int handle = Field<int>(self, kSwitcherTarget);
                return handle ? g_ObjectFromHandle(handle) : nullptr;
            }

            // TeamSwitcher::Simulate, thiscall(float), slot reached through the
            // ordnance vtable. It ends the switch, or keeps the unit switched.
            void __fastcall SwitcherSimulateDetour(void* self, void*, float seconds)
            {
                void* const before = SwitcherTargetUnit(self);
                const int teamBefore = before ? TeamOf(before) : -1;
                const int handle = Field<int>(self, kSwitcherTarget);

                g_SwitcherSimulate(self, seconds);

                if (handle == 0)
                    return; // still in flight
                void* const after = SwitcherTargetUnit(self);
                void* const shared = Field<void*>(self, kSwitcherShared);
                const bool ended = !after || !shared || (Field<uint32_t>(shared, kSharedFlags) & kSharedEnded) != 0;
                g_Switches.Tick(self, handle, teamBefore, after ? TeamOf(after) : -1,
                                Field<int>(self, kSwitcherTeam), ended);
            }

            // --- 2. objective texts -----------------------------------------

            std::filesystem::path SidePath(const char* savePath, const wchar_t* extension)
            {
                std::filesystem::path path(savePath);
                path += extension;
                return path;
            }

            bool ReadWhole(const std::filesystem::path& path, std::string& out)
            {
                std::error_code error;
                const uintmax_t size = std::filesystem::file_size(path, error);
                if (error || size > kMaxSaveBytes)
                    return false;
                std::ifstream file(path, std::ios::binary);
                if (!file)
                    return false;
                out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
                return !file.bad() && out.size() == size;
            }

            // Entries whose text did not come from a file the panel can read
            // again by name.
            std::vector<Data::ObjectiveText> PanelTexts()
            {
                std::vector<Data::ObjectiveText> texts;
                const int count = Field<int>(g_Panel, kPanelCount);
                if (count <= 0 || count > static_cast<int>(Data::kMaxObjectives))
                    return texts;
                for (int i = 0; i < count; ++i)
                {
                    void* const entry = g_Panel + kPanelEntries + static_cast<size_t>(i) * kPanelEntrySize;
                    const char* const text = Field<const char*>(entry, kPanelEntryText);
                    const char* const name = static_cast<const char*>(entry);
                    if (!text)
                        continue;
                    const size_t length = strnlen(text, Data::kMaxText + 1);
                    if (length == 0 || length > Data::kMaxText)
                        continue;
                    Data::ObjectiveText saved;
                    saved.index = static_cast<uint32_t>(i);
                    saved.name.assign(name, strnlen(name, Data::kNameSize - 1));
                    if (!saved.name.empty() && g_ItemSize(saved.name.c_str()) > 0)
                        continue;
                    saved.text.assign(text, length);
                    texts.push_back(std::move(saved));
                }
                return texts;
            }

            bool WriteWhole(const std::filesystem::path& path, const std::string& bytes)
            {
                std::ofstream file(path, std::ios::binary | std::ios::trunc);
                file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                file.close();
                return !file.fail();
            }

            // --- 3. rally points --------------------------------------------

            void WriteRallies(const char* savePath)
            {
                const std::filesystem::path path = SidePath(savePath, kRallyExtension);
                const std::vector<RallySave::SavedRally> rallies = CollectProducerRalliesForSave();
                std::error_code error;
                if (rallies.empty())
                {
                    std::filesystem::remove(path, error);
                    return;
                }
                std::string save;
                const bool written =
                    ReadWhole(savePath, save) && WriteWhole(path, RallySave::Encode(Data::Identify(save), rallies));
                Log(written ? L"[SAVESIDE] kept %u rally point(s) next to %hs\n"
                            : L"[SAVESIDE] could not keep %u rally point(s) next to %hs\n",
                    static_cast<unsigned>(rallies.size()), savePath);
            }

            // The rallies of the mission file about to load; none for a new
            // game or a save without them.
            std::vector<RallySave::SavedRally> ReadRallies(const char* savePath)
            {
                std::string encoded, save;
                if (!savePath || !ReadWhole(SidePath(savePath, kRallyExtension), encoded))
                    return {};
                Data::SaveId id;
                std::vector<RallySave::SavedRally> rallies;
                if (!RallySave::Decode(encoded, id, rallies) || !ReadWhole(savePath, save) ||
                    !(Data::Identify(save) == id))
                {
                    Log(L"[SAVESIDE] the rally points next to %hs belong to another save; ignored\n", savePath);
                    return {};
                }
                return rallies;
            }

            void WriteTexts(const char* savePath)
            {
                const std::filesystem::path path = SidePath(savePath, kExtension);
                const std::vector<Data::ObjectiveText> texts = PanelTexts();
                std::error_code error;
                if (texts.empty())
                {
                    std::filesystem::remove(path, error);
                    return;
                }
                std::string save;
                bool written = false;
                if (ReadWhole(savePath, save))
                    written = WriteWhole(path, Data::Encode(Data::Identify(save), texts));
                Log(written ? L"[SAVESIDE] kept %u objective text(s) next to %hs\n"
                            : L"[SAVESIDE] could not keep %u objective text(s) next to %hs\n",
                    static_cast<unsigned>(texts.size()), savePath);
            }

            void ReadTexts(const char* savePath)
            {
                g_Pending.clear();
                g_PendingIndex = 0;
                std::string encoded, save;
                if (!savePath || !ReadWhole(SidePath(savePath, kExtension), encoded))
                    return;
                Data::SaveId id;
                std::vector<Data::ObjectiveText> texts;
                if (!Data::Decode(encoded, id, texts) || !ReadWhole(savePath, save) || !(Data::Identify(save) == id))
                {
                    Log(L"[SAVESIDE] the objective texts next to %hs belong to another save; ignored\n", savePath);
                    return;
                }
                g_Pending = std::move(texts);
            }

            // --- the hooked calls -------------------------------------------

            uint32_t __cdecl SaveGameDetour(char* path, int type)
            {
                BeforeNativeSave();
                const uint32_t result = g_SaveGame(path, type);
                AfterNativeSave(path, (result & 0xFF) != 0);
                return result;
            }

            uint32_t __cdecl LoadGameDetour(char* path, int headerOnly)
            {
                ResetSaveSideData();
                Skirmish::NoteMissionLoading(path);
                try
                {
                    ReadTexts(path);
                }
                catch (...)
                {
                    g_Pending.clear();
                }
                // Every mission load, so a new game drops what an earlier save
                // still had waiting.
                QueueProducerRalliesFromSave({});
                try
                {
                    QueueProducerRalliesFromSave(ReadRallies(path));
                }
                catch (...)
                {
                    Log(L"[SAVESIDE] reading the rally points failed\n");
                }
                const uint32_t result = g_LoadGame(path, headerOnly);
                g_Pending.clear();
                return result;
            }

            // The panel's Load adds its entries back in order, always with no
            // text.
            void __fastcall PanelLoadAddDetour(void* self, void*, const char* name, uint32_t color, float seconds,
                                               const char* text)
            {
                const uint32_t index = g_PendingIndex++;
                if (!text)
                {
                    text = Data::TextFor(g_Pending, index, name);
                    if (text)
                    {
                        g_Restored.emplace_back(name, strnlen(name, Data::kNameSize - 1));
                        Log(L"[SAVESIDE] objective \"%hs\" has its text back\n", g_Restored.back().c_str());
                    }
                }
                g_PanelAdd(self, name, color, seconds, text);
            }

            // AddObjective from a script or a mission.
            void __fastcall ScriptAddDetour(void* self, void*, const char* name, uint32_t color, float seconds,
                                            const char* text)
            {
                if (name && !g_Restored.empty())
                {
                    for (size_t i = 0; i < g_Restored.size(); ++i)
                    {
                        if (std::strncmp(name, g_Restored[i].c_str(), Data::kNameSize - 1) != 0)
                            continue;
                        // The stored 15-character name: stock Remove compares 16, so
                        // a longer script name matches only with ObjectiveRemoveNameCompare.
                        g_PanelRemove(self, g_Restored[i].c_str());
                        g_Restored.erase(g_Restored.begin() + static_cast<std::ptrdiff_t>(i));
                        break;
                    }
                }
                g_PanelAdd(self, name, color, seconds, text);
            }

            struct Row
            {
                const char* name;
                void* detour;
                void** original;
                bool needsPanel;
            };

            const Row kRows[] = {
                { kMissionSaveName, reinterpret_cast<void*>(SaveGameDetour), reinterpret_cast<void**>(&g_SaveGame), false },
                { kNormalSaveName, reinterpret_cast<void*>(SaveGameDetour), reinterpret_cast<void**>(&g_SaveGame), false },
                { kLoadName, reinterpret_cast<void*>(LoadGameDetour), reinterpret_cast<void**>(&g_LoadGame), false },
                { kPanelAddName, reinterpret_cast<void*>(PanelLoadAddDetour), reinterpret_cast<void**>(&g_PanelAdd), true },
                { kScriptAddName, reinterpret_cast<void*>(ScriptAddDetour), reinterpret_cast<void**>(&g_PanelAdd), true },
            };

            const Row* FindRow(const char* name)
            {
                for (const Row& row : kRows)
                    if (std::strcmp(name, row.name) == 0)
                        return &row;
                return nullptr;
            }
        }

        void BeforeNativeSave()
        {
            if (!g_ObjectFromHandle || !IsSinglePlayerSession())
                return;
            for (const Data::TeamSwitch& entry : g_Switches.NewestFirst())
            {
                void* const unit = g_ObjectFromHandle(entry.target);
                if (!unit || TeamOf(unit) != entry.switchedTeam)
                    continue;
                SetTeamOf(unit, entry.originalTeam);
                Log(L"[SAVESIDE] unit 0x%08X saved on its own team %d, not the switched team %d\n",
                    static_cast<unsigned>(entry.target), entry.originalTeam, entry.switchedTeam);
            }
        }

        void AfterNativeSave(const char* path, bool saved)
        {
            if (!saved || !path)
                return;
            try
            {
                WriteRallies(path);
            }
            catch (...)
            {
                Log(L"[SAVESIDE] keeping the rally points failed\n");
            }
            if (!BindPanel())
                return;
            try
            {
                WriteTexts(path);
            }
            catch (...)
            {
                Log(L"[SAVESIDE] keeping the objective texts failed\n");
            }
        }

        bool InstallTeamSwitchTracking()
        {
            static bool done = false;
            if (done)
                return true;
            done = true;
            uint32_t slot = 0, simulate = 0, fromHandle = 0;
            const HookEngine::EngineRow rows[] = {
                { "TeamSwitcherSimulateSlot", &slot },
                { "TeamSwitcherSimulate", &simulate },
                { "GameObjectHandleGetObj", &fromHandle },
            };
            if (!HookEngine::BindEngineRows("Team switches in saves", rows))
                return true;
            if (*reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(slot)) != simulate)
            {
                Log(L"[SAVESIDE] the TeamSwitcher slot does not hold the stock function; left alone\n");
                return true;
            }
            g_ObjectFromHandle = reinterpret_cast<FnObjectFromHandle>(static_cast<uintptr_t>(fromHandle));
            g_SwitcherSimulate = reinterpret_cast<FnSimulate>(static_cast<uintptr_t>(simulate));
            if (!WritePointerValue(slot, reinterpret_cast<void*>(SwitcherSimulateDetour)))
            {
                g_ObjectFromHandle = nullptr;
                Log(L"[SAVESIDE] the TeamSwitcher slot could not be written\n");
                return true;
            }
            Log(L"[SAVESIDE] team switches are tracked for saves\n");
            return true;
        }

        void ResetSaveSideData()
        {
            g_Switches.Clear();
            g_Restored.clear();
            g_Pending.clear();
            g_PendingIndex = 0;
        }

        bool IsSaveSideDataPatchName(const char* name)
        {
            return FindRow(name) != nullptr;
        }

        uint32_t PrepareSaveSideData(const char* name, uint32_t site, void* originalTarget)
        {
            const Row* const row = FindRow(name);
            if (!row || !originalTarget || (row->needsPanel && !BindPanel()))
            {
                Log(L"[SAVESIDE] %hs not installed site=0x%08X original=%p; leaving stock call\n",
                    name, site, originalTarget);
                return 0;
            }
            *row->original = originalTarget;
            return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(row->detour));
        }
    }
}
