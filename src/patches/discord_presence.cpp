// discord_presence.cpp
// BZR Open Shim - Discord Rich Presence sampler. See discord_presence.h and
// Docs/DISCORD_RICH_PRESENCE_SCOPE.md.
//
// Reads only: nothing here writes engine memory or installs a detour. The
// sampler rides the existing SetRunning mission seam (transitions) and the
// render-frame tick list (1 Hz sampling while active), publishing a
// snapshot to the IPC worker only when it changed. Every engine read is
// through an existing patches.json resolve and SEH-guarded where the engine
// is called, so a missing row or a stale object degrades one field of the
// status instead of faulting the game.

#include "discord_presence.h"

#include "bool_token.h"
#include "bzr_hooks_internal.h"
#include "database_policy.h"
#include "des_reader.h"
#include "diagnostic_switch.h"
#include "discord_ipc.h"
#include "game_state.h"
#include "hook_engine.h"
#include "lobby_briefing_policy.h"
#include "openshim_assets.h"
#include "planet_environment.h"
#include "shim_log.h"

#include <Windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <system_error>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        namespace Policy = DiscordPresencePolicy;
        namespace Db = DatabasePolicy;

        constexpr const char* kIniSection = "Discord";
        constexpr const char* kIniEnabledKey = "Enabled";
        constexpr const char* kIniApplicationIdKey = "ApplicationId";
        constexpr const char* kIniShowVehicleKey = "ShowVehicle";
        constexpr const char* kIniShowMissionKey = "ShowMission";
        constexpr const char* kIniShowTimeKey = "ShowTime";
        constexpr const char* kIniShowPartyKey = "ShowParty";

        // Render-tick sampling cadence. Discord itself allows one update per
        // 4 s; the worker enforces that, so a 1 Hz sample only ever queues
        // the latest change.
        constexpr uint64_t kSampleIntervalMs = 1000;
        constexpr int kMaxPlayerWalk = 64;
        // Stock multiplayer lobbies seat 8; the party is omitted whenever
        // the live walk disagrees with this ceiling.
        constexpr int kStockMaxPlayers = 8;
        constexpr uintmax_t kMaxCampaignIniBytes = 256 * 1024;
        constexpr size_t kFileReadMax = 64 * 1024;

        using FnGetPlayerHandle = int(__cdecl*)();
        using FnNextPlayer = uintptr_t(__cdecl*)(uintptr_t player);
        using FnReadFile = int(__cdecl*)(const char* name, int* size, void* buffer, int capacity);

        struct State
        {
            bool initialized = false;
            std::atomic<bool> active{false}; // config on, id valid, worker started; set last
            Policy::Config config;
            std::string applicationId;

            // Engine binds (0 = unresolved, the field stays empty).
            uintptr_t queuedNameBuffer = 0;
            uintptr_t queuedPathBuffer = 0;
            FnGetPlayerHandle getPlayerHandle = nullptr;
            FnNextPlayer nextPlayer = nullptr;

            // Mission-scoped, resolved at entry.
            bool inMission = false;
            int64_t missionStartEpoch = 0;
            std::string mapStem;
            std::string missionName;
            bool campaignEntry = false;
            std::string modDisplay;

            // Render-tick sampler bookkeeping.
            uint64_t lastSampleMs = 0;
            bool hasPublished = false;
            Policy::Snapshot lastPublished;

            // Vehicle-name cache (render tick only) plus its lazy binds.
            bool fileReadTried = false;
            bool fileReadReady = false;
            FnReadFile readFile = nullptr;
            std::map<std::string, std::string> vehicleNames;
        };

        State g_State;

        void LogInfo(const char* fmt, ...)
        {
            va_list args;
            va_start(args, fmt);
            LogShimVA(LogLevel::Info, "discord", fmt, args);
            va_end(args);
        }

        void LogWarn(const char* fmt, ...)
        {
            va_list args;
            va_start(args, fmt);
            LogShimVA(LogLevel::Warn, "discord", fmt, args);
            va_end(args);
        }

        std::string ReadIniString(const char* key, const char* fallback)
        {
            char value[128] = {};
            const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
            GetPrivateProfileStringA(kIniSection, key, fallback, value,
                                     static_cast<DWORD>(sizeof(value)), iniPath.c_str());
            return value;
        }

        bool ReadIniBool(const char* key, bool fallback)
        {
            char value[32] = {};
            const std::string iniPath = DiagnosticSwitch::OpenShimIniPath();
            GetPrivateProfileStringA(kIniSection, key, fallback ? "1" : "0", value,
                                     static_cast<DWORD>(sizeof(value)), iniPath.c_str());
            bool enabled = false;
            return BoolToken::TryParse(value, enabled) ? enabled : fallback;
        }

        // SEH-guarded inline engine buffer copy (the career_stats pattern):
        // POD locals only inside __try.
        size_t ReadInlineAsciiRaw(uintptr_t address, char* outBuffer, size_t capacity)
        {
            if (!outBuffer || capacity == 0 || address == 0)
                return 0;
            size_t length = 0;
            outBuffer[0] = '\0';
            __try
            {
                const char* buffer = reinterpret_cast<const char*>(address);
                for (size_t i = 0; i + 1 < capacity; ++i)
                {
                    const char ch = buffer[i];
                    if (ch == '\0')
                        break;
                    outBuffer[length++] = ch;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                length = 0;
            }
            outBuffer[length] = '\0';
            return length;
        }

        std::string ReadInlineAscii(uintptr_t address, size_t capacity)
        {
            if (capacity == 0)
                return {};
            std::string value(capacity + 1, '\0');
            const size_t length = ReadInlineAsciiRaw(address, value.data(), capacity + 1);
            value.resize(length);
            return value;
        }

        // "C:\...\misn01.bzn" / "misn01" -> "misn01"; "auto" (autosave load)
        // and empty stay empty for the caller to refuse.
        std::string StemFromCandidate(const std::string& candidate)
        {
            const size_t slash = candidate.find_last_of("/\\");
            std::string leaf = slash == std::string::npos ? candidate : candidate.substr(slash + 1);
            const size_t dot = leaf.find('.');
            if (dot != std::string::npos)
                leaf = leaf.substr(0, dot);
            for (char& ch : leaf)
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            if (leaf == "auto")
                return {};
            return leaf;
        }

        int SafeGetPlayerHandle(FnGetPlayerHandle fn)
        {
            if (!fn)
                return 0;
            __try
            {
                return fn();
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        int SafeCountPlayers(FnNextPlayer nextPlayer)
        {
            if (!nextPlayer)
                return 0;
            int count = 0;
            __try
            {
                for (uintptr_t p = nextPlayer(0); p && count < kMaxPlayerWalk;
                     p = nextPlayer(p), ++count)
                {
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
            return count;
        }

        bool SafeReadFile(FnReadFile fn, const char* name, int& size, void* buffer, int capacity)
        {
            __try
            {
                return fn(name, &size, buffer, capacity) != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Lazy game-FS read (database_screen's ReadGameText shape): the
        // stock reader resolves packed/mod files as the game loads them.
        bool ReadGameText(const std::string& file, std::string& out)
        {
            out.clear();
            if (!g_State.fileReadReady || file.empty())
                return false;
            const size_t known = DesReader::ResourceSize(file);
            if (known == 0)
                return false;
            const size_t capacity = known <= kFileReadMax ? known + 1 : kFileReadMax;
            std::vector<char> buffer(capacity);
            for (int attempt = 0; attempt < 2; ++attempt)
            {
                int size = 0;
                if (SafeReadFile(g_State.readFile, file.c_str(), size, buffer.data(),
                                 static_cast<int>(buffer.size())) &&
                    size > 0 && static_cast<size_t>(size) <= buffer.size())
                {
                    out.assign(buffer.data(), static_cast<size_t>(size));
                    return true;
                }
                const int retry = size > static_cast<int>(buffer.size()) ? size : 0;
                if (attempt > 0 || retry <= 0 || retry > static_cast<int>(kFileReadMax))
                    break;
                buffer.resize(static_cast<size_t>(retry));
            }
            return false;
        }

        void EnsureFileReadBound()
        {
            if (g_State.fileReadTried)
                return;
            g_State.fileReadTried = true;
            const uint32_t address = HookEngine::ResolveNamedAddress("PathBlock::ReadFile");
            g_State.readFile = address
                ? reinterpret_cast<FnReadFile>(static_cast<uintptr_t>(address))
                : nullptr;
            g_State.fileReadReady = g_State.readFile != nullptr && DesReader::Bind();
            if (!g_State.fileReadReady)
                LogInfo("vehicle display names unavailable (game file read unresolved); "
                        "status falls back to ODF names");
        }

        // .inf caption (model, else role), else the ODF unitName, else the
        // ODF stem: DatabasePolicy::UnitCaption's order, cached per ODF.
        std::string VehicleDisplayName(const std::string& odf)
        {
            if (odf.empty())
                return {};
            auto found = g_State.vehicleNames.find(odf);
            if (found != g_State.vehicleNames.end())
                return found->second;

            EnsureFileReadBound();
            std::string model;
            std::string role;
            std::string unitName;
            std::string text;
            if (ReadGameText(odf + ".inf", text))
            {
                const Db::InfHeader header = Db::ParseInfHeader(text);
                model = header.model;
                role = header.role;
            }
            if (ReadGameText(odf + ".odf", text))
                unitName = Db::ParseOdf(text).Get("GameObjectClass", "unitName");

            std::string caption = Db::UnitCaption(model, role, unitName, odf);
            g_State.vehicleNames.emplace(odf, caption);
            return caption;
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

        // The folder holding <stem>.bzn: beside the queued path when it has
        // one, else the lobby briefing's roots (addon, then content roots).
        std::filesystem::path FolderHoldingBzn(const std::string& stem,
                                               const std::string& queuedPath)
        {
            std::error_code ec;
            if (!queuedPath.empty())
            {
                const std::filesystem::path candidate =
                    std::filesystem::path(queuedPath).parent_path();
                if (!candidate.empty() &&
                    std::filesystem::is_regular_file(candidate / (stem + ".bzn"), ec))
                    return candidate;
                ec.clear();
            }
            const auto gameDir = Assets::ResolveAssetRuntimeEnvironment().gameDir;
            std::vector<std::filesystem::path> roots{ gameDir / "addon" };
            for (auto& root : Assets::GetContentRootCandidates(gameDir))
                roots.push_back(std::move(root));
            for (const auto& root : roots)
                if (!root.empty() &&
                    std::filesystem::is_regular_file(root / (stem + ".bzn"), ec))
                    return root;
            return {};
        }

        void ClearMissionInfo()
        {
            g_State.mapStem.clear();
            g_State.missionName.clear();
            g_State.campaignEntry = false;
            g_State.modDisplay.clear();
        }

        // One-shot at mission entry: stem, mod and campaign entry for the
        // map being loaded. Runs on the seam (game thread) before the first
        // sample; the ini scan is the same small-file walk the lobby
        // briefing does.
        void ResolveMissionInfo()
        {
            ClearMissionInfo();
            const std::string queuedName =
                StemFromCandidate(ReadInlineAscii(g_State.queuedNameBuffer, Hooks::QueuedLoadNameBufferCapacity()));
            const std::string queuedPath =
                ReadInlineAscii(g_State.queuedPathBuffer, MAX_PATH);

            g_State.mapStem = queuedName.empty() ? StemFromCandidate(queuedPath) : queuedName;
            if (!queuedPath.empty())
            {
                const Policy::ModRef mod = Policy::ModFromPath(queuedPath);
                if (mod.found)
                    g_State.modDisplay = mod.display;
            }
            if (g_State.mapStem.empty())
                return;

            LobbyBriefingPolicy::CampaignEntry entry;
            bool foundEntry = false;
            try
            {
                const std::filesystem::path folder =
                    FolderHoldingBzn(g_State.mapStem, queuedPath);
                std::error_code ec;
                if (!folder.empty())
                {
                    for (std::filesystem::directory_iterator it(folder, ec), end;
                         !ec && it != end; it.increment(ec))
                    {
                        const auto& path = it->path();
                        std::string ini;
                        if (!Policy::EqualNoCase(path.extension().string(), ".ini") ||
                            !ReadSmallFile(path, ini))
                            continue;
                        if (LobbyBriefingPolicy::FindCampaignEntry(ini, g_State.mapStem, entry))
                        {
                            foundEntry = true;
                            break;
                        }
                    }
                }
            }
            catch (...)
            {
                foundEntry = false;
            }
            if (foundEntry && !entry.missionName.empty())
            {
                g_State.campaignEntry = true;
                g_State.missionName = entry.missionName;
            }
        }

        void PublishIfChanged(const Policy::Snapshot& snapshot)
        {
            if (!g_State.active)
                return;
            if (g_State.hasPublished && snapshot == g_State.lastPublished)
                return;
            g_State.lastPublished = snapshot;
            g_State.hasPublished = true;
            DiscordIpc::Publish(snapshot, g_State.config);
        }

        void AnchorMission()
        {
            g_State.inMission = true;
            g_State.missionStartEpoch = static_cast<int64_t>(std::time(nullptr));
            ResolveMissionInfo();
        }

        // Player craft -> (odf, display, onFoot). Everything nullable: any
        // unresolved link leaves the fields empty and the status stays
        // generic instead of faulting.
        void SampleVehicle(Policy::Snapshot& snap)
        {
            const int handle = SafeGetPlayerHandle(g_State.getPlayerHandle);
            if (handle == 0)
                return;
            void* craft = GameObjectFromHandleGog(handle);
            if (!craft)
                return;
            char odf[16] = {};
            if (!Hooks::TryGetCraftOdfName(craft, odf, sizeof(odf)) || odf[0] == '\0')
                return;
            snap.vehicleOdf = odf;
            char label[32] = {};
            snap.onFoot = Hooks::TryGetCraftClassLabel(craft, label, sizeof(label)) &&
                          std::string(label) == "person";
            if (!snap.onFoot)
                snap.vehicleDisplay = VehicleDisplayName(snap.vehicleOdf);
        }
    }

    void InitializeDiscordPresence()
    {
        State& state = g_State;
        if (state.initialized)
            return;
        state.initialized = true;

        if (!ReadIniBool(kIniEnabledKey, false))
        {
            LogInfo("[Discord] rich presence off ([Discord] Enabled = 0)");
            return;
        }

        state.config.showVehicle = ReadIniBool(kIniShowVehicleKey, true);
        state.config.showMission = ReadIniBool(kIniShowMissionKey, true);
        state.config.showTime = ReadIniBool(kIniShowTimeKey, true);
        state.config.showParty = ReadIniBool(kIniShowPartyKey, true);
        state.applicationId = ReadIniString(kIniApplicationIdKey, "");
        if (!Policy::IsValidApplicationId(state.applicationId))
        {
            LogWarn("[Discord] Enabled = 1 but ApplicationId is missing or not a Discord "
                    "application id; rich presence dormant");
            return;
        }

        // Per-row binds (not the all-or-nothing set): a row that does not
        // resolve for this build only costs its own field.
        state.queuedNameBuffer = Hooks::QueuedLoadNameBufferAddr();
        state.queuedPathBuffer = HookEngine::EngineAddress("QueuedLoadPathBuffer");
        const uint32_t playerHandle =
            HookEngine::EngineAddress("GetPlayerHandle");
        state.getPlayerHandle = playerHandle
            ? reinterpret_cast<FnGetPlayerHandle>(static_cast<uintptr_t>(playerHandle))
            : nullptr;
        const uint32_t nextPlayer = HookEngine::ResolveNamedAddress("Net::NextPlayer");
        state.nextPlayer = nextPlayer
            ? reinterpret_cast<FnNextPlayer>(static_cast<uintptr_t>(nextPlayer))
            : nullptr;
        if (state.getPlayerHandle == nullptr)
            LogInfo("[Discord] GetPlayerHandle unresolved; status will not name the craft");
        if (state.nextPlayer == nullptr)
            LogInfo("[Discord] Net::NextPlayer unresolved; multiplayer party size unavailable");

        if (!DiscordIpc::Start(state.applicationId))
        {
            LogWarn("[Discord] IPC worker did not start; rich presence dormant");
            return;
        }
        LogInfo("[Discord] rich presence on (vehicle=%d mission=%d time=%d party=%d)",
                state.config.showVehicle ? 1 : 0, state.config.showMission ? 1 : 0,
                state.config.showTime ? 1 : 0, state.config.showParty ? 1 : 0);

        // Show the menu status immediately; the render tick may not run in
        // the shell, and the first real sample replaces this. Written while
        // active is still false, so the render thread cannot be touching
        // lastPublished yet; active is released last (review of #1369).
        state.lastPublished = Policy::Snapshot();
        state.hasPublished = true;
        DiscordIpc::Publish(state.lastPublished, state.config);
        state.active.store(true, std::memory_order_release);
    }

    void DiscordPresenceNotifyMissionRunStateChanged(bool entered)
    {
        if (!g_State.active)
            return;
        if (entered)
        {
            AnchorMission();
        }
        else
        {
            g_State.inMission = false;
            g_State.missionStartEpoch = 0;
            ClearMissionInfo();
            // Immediate menu status: the tick may not run again until the
            // next mission's scene, and a stale mission line would linger.
            PublishIfChanged(Policy::Snapshot());
        }
        g_State.lastSampleMs = 0;
    }

    void DiscordPresenceRenderFrameTick()
    {
        if (!g_State.active)
            return;
        const uint64_t now = GetTickCount64();
        if (g_State.lastSampleMs != 0 && now - g_State.lastSampleMs < kSampleIntervalMs)
            return;
        g_State.lastSampleMs = now;

        int runState = Hooks::kBzrRunStateUnknown;
        const bool started = Hooks::TryReadBzrRunState(runState) &&
                             runState == Hooks::kBzrRunStateStarted;
        if (started && !g_State.inMission)
            AnchorMission();
        else if (!started && g_State.inMission)
        {
            g_State.inMission = false;
            g_State.missionStartEpoch = 0;
            ClearMissionInfo();
        }

        Policy::Snapshot snap;
        const ShellUiState shell = ReadShellUiState();
        const bool loadingScreen = shell.readable && shell.wrapperActive &&
                                   shell.screenType == kScreenTypeLoading;

        if (started)
        {
            if (loadingScreen)
            {
                snap.phase = Policy::Phase::Loading;
                snap.mapStem = g_State.mapStem;
            }
            else
            {
                snap.phase = Policy::Phase::Mission;
                snap.paused = IsPauseMenuOpen();
                snap.multiplayer = !Hooks::IsSinglePlayerSession();
                snap.campaignEntry = g_State.campaignEntry;
                snap.mapStem = g_State.mapStem;
                snap.missionName = g_State.missionName;
                snap.modDisplay = g_State.modDisplay;
                snap.planetCode = LastTerrainWorldCode();
                snap.startEpochSec = g_State.missionStartEpoch;
                SampleVehicle(snap);
                if (snap.multiplayer)
                {
                    snap.players = SafeCountPlayers(g_State.nextPlayer);
                    snap.maxPlayers = kStockMaxPlayers;
                }
            }
        }
        else
        {
            snap.phase = loadingScreen ? Policy::Phase::Loading : Policy::Phase::Menu;
            snap.mapStem = g_State.mapStem;
        }

        PublishIfChanged(snap);
    }

    void ShutdownDiscordPresence()
    {
        if (!g_State.active)
            return;
        g_State.active = false;
        DiscordIpc::Shutdown();
        LogInfo("[Discord] rich presence stopped");
    }
}
