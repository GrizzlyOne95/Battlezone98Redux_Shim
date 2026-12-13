// lobby_workshop_download.cpp
// BZR Open Shim - multiplayer lobby: Workshop map download decision log ([WSDL]).
//
// A joiner who lacks the lobby's Workshop map stays "wrong version" until they
// press Refresh after the download. This logs each decision on that path, change-only,
// so one join explains itself:
//
//   * PopulateMap (CNetGameLobby, thiscall(record, flag), ret 8, 0x00742EE0): looks the
//     map up in the local list, sets record+0x4C (local map CRC) and record+0x48 (map OK:
//     1 for stock maps, else the Workshop ensureItem result). record+0xDC = map file,
//     +0xF8 = the host's CRC, +0xFC = Workshop id (std::string).
//   * ensureItem (cWorkshopSteam vtable +4, thiscall(const std::string* id, bool download),
//     ret 8, 0x00773D80): returns (ISteamUGC::GetItemState & 0x28) == 0 and, when asked
//     to download and the item is not downloading, calls DownloadItem(id, true) at most
//     once per 300 s. PopulateMap asks to download only for the local player when its CRC
//     differs from the host's.
//   * ItemInstalled_t (0x00773C10) sets workshop+0x7C = 2; DownloadItemResult_t
//     (0x00773BD0) sets +0x7C = 2 when m_eResult == 0 and 1 otherwise.
//   * The per-frame tick (0x0076EE40) consumes +0x7C while the shell UI runs: > 1 rescans
//     the map list (0x007682A0), then always rechecks the lobby (0x00743CB0).
//   * The tracked item's ISteamUGC::GetItemState and GetItemDownloadInfo (25% steps).
//
// Fix (stock bug, local only): DownloadItemResult_t reports success as k_EResultOK (1),
// so a finished download set +0x7C = 1 and the tick rechecked the lobby without
// rescanning the map list; the new map stayed unknown until the player pressed Refresh.
// A successful result now leaves +0x7C = 2 (rescan + recheck), the value ItemInstalled_t
// uses. Nothing is sent: the recheck is the engine's own and runs on this machine only.
//
// Display aid: the guest's lobby net-info panel gets a "Map:" line (Ready,
// Downloading N%, Missing) refreshed when it changes.
//
// Required items (local only): the engine downloads only the map's own item, never the
// items its Workshop page lists as required (Steam pulls those only on a subscribe). A map
// whose script requires another item's files (BZP-T maps need BZP) then fails its Lua load,
// and a network game exits with no error. For a lobby map item that is installed or
// downloading here, its required items are queried once (ISteamUGC details query with
// children, steam_api.dll flat exports) and each one that is absent or needs an update gets
// DownloadItem, at most once per 300 s per item. The Map line reads Downloading until they
// are in. Nothing is sent to peers.
#include "bzr_hooks.h"
#include "gog_workshop_download.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "patcher.h"
#include "shim_log.h"
#include "openshim_l10n_text.h"

#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using BZROpenShim::L10n::ShimFormat;
using BZROpenShim::L10n::ShimText;

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr const char* kComponent = "lobby";
            constexpr uint32_t kSteamAppId = 301650;
            constexpr int kEResultOK = 1;
            constexpr int kPendingRescanAndRecheck = 2;
            constexpr uintptr_t kWorkshopPendingFlag = 0x7C;
            constexpr uintptr_t kRecordMapOk = 0x48;
            constexpr uintptr_t kRecordLocalCrc = 0x4C;
            constexpr uintptr_t kRecordMapFile = 0xDC;
            constexpr uintptr_t kRecordHostCrc = 0xF8;
            constexpr uintptr_t kRecordWorkshopId = 0xFC;
            // ISteamUGC vtable byte offsets. GetItemState (+0xE8) and DownloadItem (+0xF4)
            // are the two the engine calls in 0x00773D80; GetItemDownloadInfo sits between
            // them after GetItemInstallInfo (+0xEC) in the SDK's declaration order.
            constexpr uintptr_t kUgcGetItemState = 0xE8;
            constexpr uintptr_t kUgcGetItemDownloadInfo = 0xF0;
            constexpr uint32_t kItemStateInstalled = 0x04;
            constexpr uint32_t kItemStateNeedsUpdate = 0x08;
            constexpr uint32_t kItemStateDownloading = 0x10;
            constexpr uint32_t kItemStateDownloadPending = 0x20;
            constexpr ULONGLONG kPollIntervalMs = 250;
            constexpr unsigned kMaxLogLines = 400;

            const uint8_t kPopulateMapPrologue[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
            const uint8_t kEnsureItemPrologue[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
            const uint8_t kCallbackPrologue[7] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC };
            const uint8_t kTickPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };

            using FnPopulateMap = void(__fastcall*)(void* lobby, void* edx, uint8_t* record, uint32_t flag);
            using FnEnsureItem = bool(__fastcall*)(void* workshop, void* edx, const void* idString, uint32_t download);
            using FnCallback = void(__fastcall*)(uint8_t* workshop, void* edx, const uint8_t* payload);
            using FnTick = void(__fastcall*)(uint8_t* workshop, void* edx);
            using FnGetUgc = void*(__cdecl*)();
            using FnGetItemState = uint32_t(__fastcall*)(void* ugc, void* edx, uint64_t item);
            using FnGetItemDownloadInfo = bool(__fastcall*)(void* ugc, void* edx, uint64_t item,
                                                            uint64_t* downloaded, uint64_t* total);

            bool g_InstallAttempted = false;
            bool g_Installed = false;
            uint32_t g_GetUgcAddr = 0;

            InlineDetour32 g_PopulateMapDetour;
            InlineDetour32 g_EnsureItemDetour;
            InlineDetour32 g_ItemInstalledDetour;
            InlineDetour32 g_DownloadResultDetour;
            InlineDetour32 g_TickDetour;
            FnPopulateMap g_OrigPopulateMap = nullptr;
            FnEnsureItem g_OrigEnsureItem = nullptr;
            FnCallback g_OrigItemInstalled = nullptr;
            FnCallback g_OrigDownloadResult = nullptr;
            FnTick g_OrigTick = nullptr;

            unsigned g_LinesLogged = 0;

            // Lines already logged. The lobby browser re-checks every listed
            // game each tick, so remembering only the last line re-logged the
            // whole list each pass (~114 lines/min in a player log).
            std::unordered_set<std::string> g_SeenLines;
            // Last Steam state per item, kept while the tracked item rotates.
            std::unordered_map<uint64_t, uint32_t> g_ItemLastState;
            int g_LastTickDeferred = -1;

            // The Workshop item the current lobby names (0 = stock map / none).
            uint64_t g_TrackedItem = 0;
            char g_TrackedMap[96] = {};
            uint32_t g_LastState = 0xFFFFFFFFu;
            int g_LastProgressStep = -1;
            ULONGLONG g_LastPollMs = 0;

            // What the guest's "Map:" line is built from.
            bool g_HaveMapCheck = false;
            bool g_MapReady = false;      // map OK flag set and local CRC == host CRC
            bool g_ItemBusy = false;      // Steam reports downloading or download pending
            bool g_DepsBusy = false;      // a required item of the tracked map is not in yet
            int g_DownloadPercent = -1;   // -1 = unknown
            std::string g_MapLineShown;

            // ---- Required items (steam_api.dll flat API, cdecl, self first) ----
            constexpr uint64_t kInvalidHandle = 0xFFFFFFFFFFFFFFFFull;
            constexpr uint32_t kMaxRequiredItems = 32;
            constexpr ULONGLONG kDepDownloadRetryMs = 300000;
            constexpr ULONGLONG kDepQueryTimeoutMs = 30000;
            constexpr ULONGLONG kDepQueryRetryMs = 60000;

            using FnSteamAccessor = void*(__cdecl*)();
            using FnCreateDetailsQuery = uint64_t(__cdecl*)(void* self, uint64_t* ids, uint32_t count);
            using FnSetReturnChildren = bool(__cdecl*)(void* self, uint64_t handle, bool value);
            using FnSendQuery = uint64_t(__cdecl*)(void* self, uint64_t handle);
            using FnGetChildren = bool(__cdecl*)(void* self, uint64_t handle, uint32_t index, uint64_t* out, uint32_t max);
            using FnReleaseQuery = bool(__cdecl*)(void* self, uint64_t handle);
            using FnDownloadItem = bool(__cdecl*)(void* self, uint64_t item, bool highPriority);
            using FnIsCallCompleted = bool(__cdecl*)(void* self, uint64_t call, bool* failed);
            using FnGetCallResult = bool(__cdecl*)(void* self, uint64_t call, void* result, int resultSize,
                                                   int expectedCallback, bool* failed);
            using FnGetInstallInfo = bool(__cdecl*)(void* self, uint64_t item, uint64_t* sizeOnDisk, char* folder,
                                                    uint32_t folderSize, uint32_t* timeStamp);

            struct SteamFlatApi
            {
                bool resolved = false;
                bool usable = false;
                FnSteamAccessor steamUtils = nullptr;
                FnCreateDetailsQuery createDetailsQuery = nullptr;
                FnSetReturnChildren setReturnChildren = nullptr;
                FnSendQuery sendQuery = nullptr;
                FnGetChildren getChildren = nullptr;
                FnReleaseQuery releaseQuery = nullptr;
                FnDownloadItem downloadItem = nullptr;
                FnIsCallCompleted isCallCompleted = nullptr;
                FnGetInstallInfo getInstallInfo = nullptr;   // optional: map-script scan only
                FnGetCallResult getCallResult = nullptr;     // optional: query EResult
            };
            SteamFlatApi g_Flat;

            struct DepRecord
            {
                bool known = false;            // Steam children query finished (list may be empty)
                ULONGLONG nextQueryMs = 0;     // retry time after a failed query
                std::vector<uint64_t> children;        // Steam Required Items
                // A map pack holds many maps under one item, so the script scan is per map:
                // mapFile is the last lobby map scanned (e.g. xthilwar.bzn), scriptChildren its ids.
                std::string mapFile;
                std::vector<uint64_t> scriptChildren;
                std::vector<uint64_t> scriptLogged;    // ids already logged for this item (one line each)

                std::vector<uint64_t> All() const
                {
                    std::vector<uint64_t> all = children;
                    for (const uint64_t id : scriptChildren)
                        if (std::find(all.begin(), all.end(), id) == all.end())
                            all.push_back(id);
                    return all;
                }
            };
            std::unordered_map<uint64_t, DepRecord> g_Deps;   // parent item -> required items
            std::unordered_map<uint64_t, ULONGLONG> g_DepDownloadAskedMs;
            // DownloadItem requests per required item. After kDepMaxAttempts that did not
            // bring it in (deleted, private, or a script id that is no Workshop item) it
            // stops holding the Map line at Downloading.
            std::unordered_map<uint64_t, unsigned> g_DepDownloadAttempts;
            constexpr unsigned kDepMaxAttempts = 2;
            DWORD g_LobbyThreadId = 0;
            using FnGameStateGet = int(__cdecl*)();
            constexpr int kGameStateMissionRunning = 5;   // the state Lua mission load runs in
            std::string g_LastDepsMission;
            ULONGLONG g_LastDepsMs = 0;

            // One query in flight at a time.
            uint64_t g_DepQueryParent = 0;
            uint64_t g_DepQueryHandle = kInvalidHandle;
            uint64_t g_DepQueryCall = 0;
            ULONGLONG g_DepQueryStartMs = 0;

            // True the first time a line is seen (bounded memory).
            bool FirstSeen(const char* line)
            {
                if (g_SeenLines.size() >= 256)
                    g_SeenLines.clear();
                return g_SeenLines.insert(line).second;
            }

            bool LineBudget()
            {
                if (g_LinesLogged < kMaxLogLines)
                {
                    ++g_LinesLogged;
                    return true;
                }
                if (g_LinesLogged == kMaxLogLines)
                {
                    ++g_LinesLogged;
                    LogShimA(LogLevel::Info, kComponent, "[WSDL] line cap (%u) reached; further output suppressed",
                             kMaxLogLines);
                }
                return false;
            }

            // MSVC std::string: 16-byte inline buffer, size at +0x10, capacity at +0x14.
            bool ReadStdString(const void* str, char* out, size_t outSize)
            {
                if (!out || outSize == 0)
                    return false;
                out[0] = '\0';
                __try
                {
                    if (!str)
                        return false;
                    const uint8_t* bytes = static_cast<const uint8_t*>(str);
                    const size_t length = *reinterpret_cast<const size_t*>(bytes + 0x10);
                    const size_t capacity = *reinterpret_cast<const size_t*>(bytes + 0x14);
                    if (length > capacity || capacity > 0x10000)
                        return false;
                    const char* chars = capacity < 16 ? reinterpret_cast<const char*>(bytes)
                                                      : *reinterpret_cast<const char* const*>(bytes);
                    if (!chars)
                        return false;
                    const size_t copy = length < outSize - 1 ? length : outSize - 1;
                    std::memcpy(out, chars, copy);
                    out[copy] = '\0';
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    out[0] = '\0';
                    return false;
                }
            }

            uint64_t ParseItemId(const char* text)
            {
                if (!text || !text[0])
                    return 0;
                char* end = nullptr;
                const unsigned long long value = std::strtoull(text, &end, 10);
                return (end && *end == '\0') ? static_cast<uint64_t>(value) : 0;
            }

            bool ReadInt(const uint8_t* base, uintptr_t offset, int& out)
            {
                __try
                {
                    out = *reinterpret_cast<const volatile int*>(base + offset);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool ReadByte(const uint8_t* base, uintptr_t offset, int& out)
            {
                __try
                {
                    out = *reinterpret_cast<const volatile uint8_t*>(base + offset);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void* GetUgc()
            {
                if (!g_GetUgcAddr)
                    return nullptr;
                __try
                {
                    return reinterpret_cast<FnGetUgc>(static_cast<uintptr_t>(g_GetUgcAddr))();
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return nullptr;
                }
            }

            bool QueryItemState(uint64_t item, uint32_t& state)
            {
                void* ugc = GetUgc();
                if (!ugc || !item)
                    return false;
                __try
                {
                    const uintptr_t vtable = *static_cast<const uintptr_t*>(ugc);
                    const auto fn = *reinterpret_cast<const FnGetItemState*>(vtable + kUgcGetItemState);
                    state = fn(ugc, nullptr, item);
                    return true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool QueryDownloadInfo(uint64_t item, uint64_t& downloaded, uint64_t& total)
            {
                void* ugc = GetUgc();
                downloaded = total = 0;
                if (!ugc || !item)
                    return false;
                __try
                {
                    const uintptr_t vtable = *static_cast<const uintptr_t*>(ugc);
                    const auto fn = *reinterpret_cast<const FnGetItemDownloadInfo*>(vtable + kUgcGetItemDownloadInfo);
                    return fn(ugc, nullptr, item, &downloaded, &total);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            void FormatState(uint32_t state, char* out, size_t outSize)
            {
                std::snprintf(out, outSize, "0x%X(%s%s%s%s%s)", state,
                              (state & kItemStateInstalled) ? "installed " : "",
                              (state & kItemStateNeedsUpdate) ? "needs-update " : "",
                              (state & kItemStateDownloading) ? "downloading " : "",
                              (state & kItemStateDownloadPending) ? "pending " : "",
                              (state & 0x3C) ? "" : "absent");
            }

            bool ResolveFlatApi()
            {
                if (g_Flat.resolved)
                    return g_Flat.usable;
                g_Flat.resolved = true;
                HMODULE steam = GetModuleHandleA("steam_api.dll");
                if (!steam)
                {
                    LogShimA(LogLevel::Info, kComponent, "[WSDL] required items: steam_api.dll not loaded; not checked");
                    return false;
                }
                g_Flat.steamUtils = reinterpret_cast<FnSteamAccessor>(GetProcAddress(steam, "SteamUtils"));
                g_Flat.createDetailsQuery = reinterpret_cast<FnCreateDetailsQuery>(
                    GetProcAddress(steam, "SteamAPI_ISteamUGC_CreateQueryUGCDetailsRequest"));
                g_Flat.setReturnChildren = reinterpret_cast<FnSetReturnChildren>(
                    GetProcAddress(steam, "SteamAPI_ISteamUGC_SetReturnChildren"));
                g_Flat.sendQuery = reinterpret_cast<FnSendQuery>(GetProcAddress(steam, "SteamAPI_ISteamUGC_SendQueryUGCRequest"));
                g_Flat.getChildren = reinterpret_cast<FnGetChildren>(GetProcAddress(steam, "SteamAPI_ISteamUGC_GetQueryUGCChildren"));
                g_Flat.releaseQuery = reinterpret_cast<FnReleaseQuery>(
                    GetProcAddress(steam, "SteamAPI_ISteamUGC_ReleaseQueryUGCRequest"));
                g_Flat.downloadItem = reinterpret_cast<FnDownloadItem>(GetProcAddress(steam, "SteamAPI_ISteamUGC_DownloadItem"));
                g_Flat.isCallCompleted = reinterpret_cast<FnIsCallCompleted>(
                    GetProcAddress(steam, "SteamAPI_ISteamUtils_IsAPICallCompleted"));
                g_Flat.getCallResult = reinterpret_cast<FnGetCallResult>(
                    GetProcAddress(steam, "SteamAPI_ISteamUtils_GetAPICallResult"));
                g_Flat.getInstallInfo = reinterpret_cast<FnGetInstallInfo>(
                    GetProcAddress(steam, "SteamAPI_ISteamUGC_GetItemInstallInfo"));
                g_Flat.usable = g_Flat.steamUtils && g_Flat.createDetailsQuery && g_Flat.setReturnChildren &&
                                g_Flat.sendQuery && g_Flat.getChildren && g_Flat.releaseQuery &&
                                g_Flat.downloadItem && g_Flat.isCallCompleted;
                LogShimA(LogLevel::Info, kComponent, "[WSDL] required items: steam_api flat exports %s",
                         g_Flat.usable ? "bound" : "missing; not checked");
                return g_Flat.usable;
            }

            // SEH-guarded single calls (no C++ objects in these frames).
            bool StartChildrenQuery(void* ugc, uint64_t parent, uint64_t& handle, uint64_t& call)
            {
                handle = kInvalidHandle;
                call = 0;
                __try
                {
                    uint64_t id = parent;
                    handle = g_Flat.createDetailsQuery(ugc, &id, 1);
                    if (handle == kInvalidHandle)
                        return false;
                    g_Flat.setReturnChildren(ugc, handle, true);
                    call = g_Flat.sendQuery(ugc, handle);
                    return call != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            // 1 = done, 0 = still running, -1 = failed.
            int PollCallCompleted(uint64_t call)
            {
                __try
                {
                    void* utils = g_Flat.steamUtils();
                    if (!utils)
                        return -1;
                    bool failed = false;
                    if (!g_Flat.isCallCompleted(utils, call, &failed))
                        return 0;
                    if (failed)
                        return -1;
                    // SteamUGCQueryCompleted_t (k_iCallback 3401): handle, EResult, two counts
                    // (and a bool in later SDKs); 24 bytes with Steam's 8-byte callback packing.
                    if (g_Flat.getCallResult)
                    {
                        uint8_t result[24] = {};
                        bool resultFailed = false;
                        if (!g_Flat.getCallResult(utils, call, result, sizeof(result), 3401, &resultFailed) || resultFailed)
                            return -1;
                        if (*reinterpret_cast<const int*>(result + 8) != kEResultOK)
                            return -1;
                    }
                    return 1;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return -1;
                }
            }

            uint32_t ReadChildren(void* ugc, uint64_t handle, uint64_t* out, uint32_t max)
            {
                for (uint32_t i = 0; i < max; ++i)
                    out[i] = 0;
                __try
                {
                    if (!g_Flat.getChildren(ugc, handle, 0, out, max))
                        return 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 0;
                }
                uint32_t count = 0;
                while (count < max && out[count] != 0)
                    ++count;
                return count;
            }

            void ReleaseQuery(void* ugc, uint64_t handle)
            {
                if (handle == kInvalidHandle)
                    return;
                __try
                {
                    g_Flat.releaseQuery(ugc, handle);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            bool RequestDownload(void* ugc, uint64_t item)
            {
                __try
                {
                    return g_Flat.downloadItem(ugc, item, true);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            bool ReadInstallFolder(void* ugc, uint64_t item, char* folder, uint32_t folderSize)
            {
                folder[0] = '\0';
                if (!g_Flat.getInstallInfo)
                    return false;
                __try
                {
                    uint64_t size = 0;
                    uint32_t stamp = 0;
                    if (!g_Flat.getInstallInfo(ugc, item, &size, folder, folderSize, &stamp))
                        return false;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    folder[0] = '\0';
                    return false;
                }
                folder[folderSize - 1] = '\0';
                return folder[0] != '\0';
            }

            // Workshop ids a map script names with RequireFix.Initialize("<id>") (the
            // BZP/BZP-T pattern): the items whose folders its require() calls read.
            // Authors often do not list them as required items on the Workshop page.
            std::vector<uint64_t> ScanMapScriptForItems(const char* folder, const std::string& mapFile)
            {
                std::vector<uint64_t> ids;
                const size_t dot = mapFile.find_last_of('.');
                const std::string base = dot == std::string::npos ? mapFile : mapFile.substr(0, dot);
                if (base.empty() || base.find_first_of("\\/:") != std::string::npos)
                    return ids;
                const std::string path = std::string(folder) + "\\" + base + ".lua";
                FILE* file = nullptr;
                if (fopen_s(&file, path.c_str(), "rb") != 0 || !file)
                    return ids;
                std::string text(512 * 1024, '\0');
                text.resize(std::fread(&text[0], 1, text.size(), file));
                std::fclose(file);

                const std::string key = "RequireFix.Initialize";
                for (size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + key.size()))
                {
                    size_t i = at + key.size();
                    while (i < text.size() && (text[i] == ' ' || text[i] == '\t'))
                        ++i;
                    if (i >= text.size() || text[i] != '(')
                        continue;
                    ++i;
                    while (i < text.size() && (text[i] == ' ' || text[i] == '\t'))
                        ++i;
                    if (i >= text.size() || (text[i] != '"' && text[i] != '\''))
                        continue;
                    const char quote = text[i++];
                    const size_t start = i;
                    while (i < text.size() && text[i] >= '0' && text[i] <= '9')
                        ++i;
                    if (i >= text.size() || text[i] != quote || i - start < 6 || i - start > 20)
                        continue;
                    const uint64_t id = ParseItemId(text.substr(start, i - start).c_str());
                    if (id && std::find(ids.begin(), ids.end(), id) == ids.end())
                        ids.push_back(id);
                }
                return ids;
            }

            void FinishChildrenQuery(void* ugc, int outcome)
            {
                DepRecord& record = g_Deps[g_DepQueryParent];
                if (outcome > 0)
                {
                    uint64_t children[kMaxRequiredItems];
                    const uint32_t count = ReadChildren(ugc, g_DepQueryHandle, children, kMaxRequiredItems);
                    record.known = true;
                    record.children.assign(children, children + count);
                    std::string list;
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        if (!list.empty())
                            list += ",";
                        list += std::to_string(static_cast<unsigned long long>(children[i]));
                    }
                    if (LineBudget())
                        LogShimA(LogLevel::Info, kComponent, "[WSDL] item %llu requires %u item(s)%s%s",
                                 static_cast<unsigned long long>(g_DepQueryParent), count,
                                 count ? ": " : "", list.c_str());
                }
                else
                {
                    record.nextQueryMs = GetTickCount64() + kDepQueryRetryMs;
                    if (LineBudget())
                        LogShimA(LogLevel::Info, kComponent, "[WSDL] item %llu required-items query %s; retry in %llu s",
                                 static_cast<unsigned long long>(g_DepQueryParent),
                                 outcome < 0 ? "failed" : "timed out",
                                 static_cast<unsigned long long>(kDepQueryRetryMs / 1000));
                }
                ReleaseQuery(ugc, g_DepQueryHandle);
                g_DepQueryParent = 0;
                g_DepQueryHandle = kInvalidHandle;
                g_DepQueryCall = 0;
            }

            // Required items of a map item that is installed or downloading here: query them
            // once, then download any that are absent or out of date. Returns true while one
            // is not in yet.
            bool PollRequiredItems(uint64_t parent, uint32_t parentState)
            {
                if (!parent || !ResolveFlatApi())
                    return false;
                void* ugc = GetUgc();
                if (!ugc)
                    return false;
                const ULONGLONG now = GetTickCount64();

                // The query in flight may be for a map the lobby browser has rotated away from.
                if (g_DepQueryCall)
                {
                    const int outcome = PollCallCompleted(g_DepQueryCall);
                    if (outcome != 0)
                        FinishChildrenQuery(ugc, outcome);
                    else if (now - g_DepQueryStartMs > kDepQueryTimeoutMs)
                        FinishChildrenQuery(ugc, 0);
                }

                // Only maps this machine has or is fetching; browser rows for other maps never
                // start a download (the engine's own rule for the map item).
                if (!(parentState & (kItemStateInstalled | kItemStateDownloading | kItemStateDownloadPending)))
                    return false;

                DepRecord& record = g_Deps[parent];

                // The map's own script, independent of the Steam query (which can fail or list nothing).
                const bool parentReady = (parentState & kItemStateInstalled) &&
                    !(parentState & (kItemStateNeedsUpdate | kItemStateDownloading | kItemStateDownloadPending));
                if (parentReady && g_TrackedMap[0] && std::strcmp(g_TrackedMap, "-") != 0 &&
                    _stricmp(record.mapFile.c_str(), g_TrackedMap) != 0)
                {
                    record.mapFile = g_TrackedMap;
                    record.scriptChildren.clear();
                    char folder[MAX_PATH] = {};
                    if (ReadInstallFolder(ugc, parent, folder, sizeof(folder)))
                    {
                        for (const uint64_t id : ScanMapScriptForItems(folder, record.mapFile))
                        {
                            if (id == parent ||
                                std::find(record.scriptChildren.begin(), record.scriptChildren.end(), id) != record.scriptChildren.end())
                                continue;
                            record.scriptChildren.push_back(id);
                            if (std::find(record.scriptLogged.begin(), record.scriptLogged.end(), id) != record.scriptLogged.end())
                                continue;
                            record.scriptLogged.push_back(id);
                            if (LineBudget())
                                LogShimA(LogLevel::Info, kComponent,
                                         "[WSDL] %s (item %llu) script names item %llu (RequireFix); treated as required",
                                         record.mapFile.c_str(), static_cast<unsigned long long>(parent),
                                         static_cast<unsigned long long>(id));
                        }
                    }
                }

                if (!record.known)
                {
                    if (!g_DepQueryCall && now >= record.nextQueryMs)
                    {
                        uint64_t handle = kInvalidHandle, call = 0;
                        if (StartChildrenQuery(ugc, parent, handle, call))
                        {
                            g_DepQueryParent = parent;
                            g_DepQueryHandle = handle;
                            g_DepQueryCall = call;
                            g_DepQueryStartMs = now;
                        }
                        else
                        {
                            ReleaseQuery(ugc, handle);
                            record.nextQueryMs = now + kDepQueryRetryMs;
                            if (LineBudget())
                                LogShimA(LogLevel::Info, kComponent, "[WSDL] item %llu required-items query not started",
                                         static_cast<unsigned long long>(parent));
                        }
                    }
                }

                bool busy = false;
                for (const uint64_t child : record.All())
                {
                    uint32_t state = 0;
                    if (!QueryItemState(child, state))
                        continue;
                    const auto last = g_ItemLastState.find(child);
                    if (last == g_ItemLastState.end() || last->second != state)
                    {
                        char before[64] = "none";
                        char after[64] = {};
                        if (last != g_ItemLastState.end())
                            FormatState(last->second, before, sizeof(before));
                        FormatState(state, after, sizeof(after));
                        g_ItemLastState[child] = state;
                        if (LineBudget())
                            LogShimA(LogLevel::Info, kComponent, "[WSDL] required item %llu (of %llu) Steam state %s -> %s",
                                     static_cast<unsigned long long>(child), static_cast<unsigned long long>(parent),
                                     before, after);
                    }
                    if (state & (kItemStateDownloading | kItemStateDownloadPending))
                    {
                        busy = true;
                        continue;
                    }
                    const bool present = (state & kItemStateInstalled) && !(state & kItemStateNeedsUpdate);
                    if (present)
                        continue;
                    unsigned& attempts = g_DepDownloadAttempts[child];
                    const auto asked = g_DepDownloadAskedMs.find(child);
                    const bool waiting = asked != g_DepDownloadAskedMs.end() && now - asked->second < kDepDownloadRetryMs;
                    if (waiting)
                    {
                        busy = true;
                        continue;
                    }
                    if (attempts >= kDepMaxAttempts)
                    {
                        if (attempts == kDepMaxAttempts)
                        {
                            ++attempts;   // log once
                            if (LineBudget())
                                LogShimA(LogLevel::Warn, kComponent,
                                         "[WSDL] required item %llu (of %llu) still %s after %u download requests; giving up",
                                         static_cast<unsigned long long>(child), static_cast<unsigned long long>(parent),
                                         (state & kItemStateInstalled) ? "out of date" : "absent", kDepMaxAttempts);
                        }
                        continue;
                    }
                    ++attempts;
                    g_DepDownloadAskedMs[child] = now;
                    const bool ok = RequestDownload(ugc, child);
                    if (ok)
                        busy = true;
                    else
                        attempts = kDepMaxAttempts;   // refused: no point holding the Map line
                    if (LineBudget())
                        LogShimA(LogLevel::Info, kComponent, "[WSDL] required item %llu (of %llu) %s: DownloadItem %s",
                                 static_cast<unsigned long long>(child), static_cast<unsigned long long>(parent),
                                 (state & kItemStateInstalled) ? "needs update" : "absent",
                                 ok ? "requested" : "refused");
                }
                return busy;
            }

            // Item state transitions and 25% download steps for the lobby's item.
            void PollTrackedItem()
            {
                const uint64_t item = g_TrackedItem;
                if (!item)
                    return;
                const ULONGLONG now = GetTickCount64();
                if (now - g_LastPollMs < kPollIntervalMs)
                    return;
                g_LastPollMs = now;

                uint32_t state = 0;
                if (!QueryItemState(item, state))
                {
                    g_ItemBusy = IsGogWorkshopItemBusy(item);
                    g_DepsBusy = false;
                    g_DownloadPercent = -1;
                    return;
                }
                if (state != g_LastState)
                {
                    char before[64] = "none";
                    char after[64] = {};
                    if (g_LastState != 0xFFFFFFFFu)
                        FormatState(g_LastState, before, sizeof(before));
                    FormatState(state, after, sizeof(after));
                    g_LastState = state;
                    g_ItemLastState[item] = state;
                    if (LineBudget())
                        LogShimA(LogLevel::Info, kComponent, "[WSDL] item %llu (%s) Steam state %s -> %s",
                                 static_cast<unsigned long long>(item), g_TrackedMap, before, after);
                }
                g_DepsBusy = PollRequiredItems(item, state);
                g_ItemBusy = (state & (kItemStateDownloading | kItemStateDownloadPending)) != 0;
                if (!g_ItemBusy)
                    g_DownloadPercent = -1;
                if (g_ItemBusy)
                {
                    uint64_t done = 0, total = 0;
                    if (QueryDownloadInfo(item, done, total) && total > 0)
                    {
                        g_DownloadPercent = static_cast<int>((done * 100) / total);
                        const int step = static_cast<int>((done * 4) / total); // 0..4
                        if (step != g_LastProgressStep)
                        {
                            g_LastProgressStep = step;
                            if (LineBudget())
                                LogShimA(LogLevel::Info, kComponent, "[WSDL] item %llu download %llu/%llu bytes (%d%%)",
                                         static_cast<unsigned long long>(item),
                                         static_cast<unsigned long long>(done),
                                         static_cast<unsigned long long>(total),
                                         static_cast<int>((done * 100) / total));
                        }
                    }
                }
            }

            std::string BuildMapLine()
            {
                if (!g_HaveMapCheck)
                    return ShimText("openshim_ui:net_map_unknown", "Map: -");
                if (g_ItemBusy && g_DownloadPercent >= 0)
                    return ShimFormat("openshim_ui:net_map_downloading", "Map: Downloading %s", std::to_string(g_DownloadPercent) + "%");
                if (g_ItemBusy || (g_MapReady && g_DepsBusy))
                    return ShimFormat("openshim_ui:net_map_downloading", "Map: Downloading %s", "...");
                if (g_MapReady)
                    return ShimText("openshim_ui:net_map_ready", "Map: Ready");
                return ShimText("openshim_ui:net_map_missing", "Map: Missing");
            }

            // Repaints the guest's net-info panel when its Map line would change.
            // The panel's own refresh records what it drew (FormatLobbyWorkshopMapLine).
            void RefreshMapLineIfChanged()
            {
                if (BuildMapLine() == g_MapLineShown)
                    return;
                NetRouteRefreshClient();
            }

            void __fastcall PopulateMapHook(void* lobby, void* edx, uint8_t* record, uint32_t flag)
            {
                g_OrigPopulateMap(lobby, edx, record, flag);

                char mapFile[96] = {};
                char workshopId[32] = {};
                int ok = -1, localCrc = 0, hostCrc = 0;
                ReadStdString(record ? record + kRecordMapFile : nullptr, mapFile, sizeof(mapFile));
                ReadStdString(record ? record + kRecordWorkshopId : nullptr, workshopId, sizeof(workshopId));
                if (record)
                {
                    ReadByte(record, kRecordMapOk, ok);
                    ReadInt(record, kRecordLocalCrc, localCrc);
                    ReadInt(record, kRecordHostCrc, hostCrc);
                }

                const uint64_t item = ParseItemId(workshopId);
                if (item != g_TrackedItem)
                {
                    g_TrackedItem = item;
                    const auto known = g_ItemLastState.find(item);
                    g_LastState = known != g_ItemLastState.end() ? known->second : 0xFFFFFFFFu;
                    g_LastProgressStep = -1;
                    g_LastPollMs = 0;
                    g_ItemBusy = false;
                    g_DepsBusy = false;
                    g_DownloadPercent = -1;
                }
                g_HaveMapCheck = record != nullptr;
                g_MapReady = ok == 1 && localCrc == hostCrc;
                std::snprintf(g_TrackedMap, sizeof(g_TrackedMap), "%s", mapFile[0] ? mapFile : "-");

                char line[256] = {};
                std::snprintf(line, sizeof(line),
                              "map=%s workshop=%s mapOk=%d localCrc=0x%08X hostCrc=0x%08X crcMatch=%d",
                              mapFile[0] ? mapFile : "-", workshopId[0] ? workshopId : "-", ok,
                              static_cast<uint32_t>(localCrc), static_cast<uint32_t>(hostCrc),
                              localCrc == hostCrc ? 1 : 0);
                if (FirstSeen(line))
                {
                    if (LineBudget())
                        LogShimA(LogLevel::Info, kComponent, "[WSDL] lobby map check: %s", line);
                }
                PollTrackedItem();
                RefreshMapLineIfChanged();
            }

            bool __fastcall EnsureItemHook(void* workshop, void* edx, const void* idString, uint32_t download)
            {
                const bool result = g_OrigEnsureItem(workshop, edx, idString, download);

                char id[32] = {};
                ReadStdString(idString, id, sizeof(id));
                uint32_t state = 0;
                char stateText[64] = "?";
                if (QueryItemState(ParseItemId(id), state))
                    FormatState(state, stateText, sizeof(stateText));
                char line[160] = {};
                std::snprintf(line, sizeof(line), "item=%s download=%u -> ready=%d state=%s",
                              id[0] ? id : "-", download & 0xFF, result ? 1 : 0, stateText);
                if (FirstSeen(line))
                {
                    if (LineBudget())
                        LogShimA(LogLevel::Info, kComponent, "[WSDL] ensureItem %s%s", line,
                                 (download & 0xFF) && !(state & kItemStateDownloading)
                                     ? " (DownloadItem requested unless asked within 300 s)" : "");
                }
                return result;
            }

            int ReadPendingFlag(const uint8_t* workshop)
            {
                int value = -1;
                if (workshop)
                    ReadInt(workshop, kWorkshopPendingFlag, value);
                return value;
            }

            void LogCallback(const char* name, const uint8_t* workshop, const uint8_t* payload,
                             int before, bool hasResult)
            {
                uint32_t app = 0;
                uint64_t item = 0;
                int result = 0;
                __try
                {
                    if (payload)
                    {
                        app = *reinterpret_cast<const uint32_t*>(payload);
                        item = *reinterpret_cast<const uint64_t*>(payload + 8);
                        if (hasResult)
                            result = *reinterpret_cast<const int*>(payload + 0x10);
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                const int after = ReadPendingFlag(workshop);
                if (!LineBudget())
                    return;
                if (hasResult)
                    LogShimA(LogLevel::Info, kComponent,
                             "[WSDL] %s app=%u item=%llu eResult=%d (1=OK) pending %d -> %d (%s)",
                             name, app, static_cast<unsigned long long>(item), result, before, after,
                             after > 1 ? "next tick rescans maps + rechecks" : after == 1 ? "next tick rechecks only, no map rescan" : "no action");
                else
                    LogShimA(LogLevel::Info, kComponent,
                             "[WSDL] %s app=%u item=%llu pending %d -> %d (%s)",
                             name, app, static_cast<unsigned long long>(item), before, after,
                             app == kSteamAppId ? "next tick rescans maps + rechecks" : "other app, ignored");
            }

            void __fastcall ItemInstalledHook(uint8_t* workshop, void* edx, const uint8_t* payload)
            {
                const int before = ReadPendingFlag(workshop);
                g_OrigItemInstalled(workshop, edx, payload);
                LogCallback("ItemInstalled", workshop, payload, before, false);
            }

            // The stock handler sets +0x7C = 2 only for m_eResult == 0 (no such result), so a
            // successful download asked for a recheck without the map rescan it needs.
            void ForceRescanAfterSuccess(uint8_t* workshop, const uint8_t* payload)
            {
                __try
                {
                    if (!workshop || !payload ||
                        *reinterpret_cast<const uint32_t*>(payload) != kSteamAppId ||
                        *reinterpret_cast<const int*>(payload + 0x10) != kEResultOK)
                        return;
                    volatile int* pending = reinterpret_cast<volatile int*>(workshop + kWorkshopPendingFlag);
                    if (*pending >= kPendingRescanAndRecheck)
                        return;
                    *pending = kPendingRescanAndRecheck;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return;
                }
                if (LineBudget())
                    LogShimA(LogLevel::Info, kComponent,
                             "[WSDL] download OK: pending set to 2 so the next tick rescans the map list before the lobby recheck");
            }

            void __fastcall DownloadResultHook(uint8_t* workshop, void* edx, const uint8_t* payload)
            {
                const int before = ReadPendingFlag(workshop);
                g_OrigDownloadResult(workshop, edx, payload);
                LogCallback("DownloadItemResult", workshop, payload, before, true);
                ForceRescanAfterSuccess(workshop, payload);
            }

            void __fastcall TickHook(uint8_t* workshop, void* edx)
            {
                g_LobbyThreadId = GetCurrentThreadId();
                const int pending = ReadPendingFlag(workshop);
                g_OrigTick(workshop, edx);
                if (pending > 0)
                {
                    const int after = ReadPendingFlag(workshop);
                    if (after == pending)
                    {
                        // The shell UI is not running (in a mission): the flag waits.
                        if (g_LastTickDeferred != pending && LineBudget())
                            LogShimA(LogLevel::Info, kComponent,
                                     "[WSDL] tick: pending=%d deferred (shell UI not running)", pending);
                        g_LastTickDeferred = pending;
                    }
                    else
                    {
                        g_LastTickDeferred = -1;
                        if (LineBudget())
                            LogShimA(LogLevel::Info, kComponent, "[WSDL] tick: pending=%d -> %s", pending,
                                     pending > 1 ? "map rescan + lobby recheck ran" : "lobby recheck ran (no map rescan)");
                    }
                }
                PollTrackedItem();
                RefreshMapLineIfChanged();
            }

            bool InstallHooks()
            {
                uint32_t populate = 0, ensure = 0, installed = 0, result = 0, tick = 0;
                const HookEngine::EngineRow rows[] = {
                    { "LobbyPopulateMapCheck", &populate },
                    { "WorkshopSteamEnsureItem", &ensure },
                    { "WorkshopSteamOnItemInstalled", &installed },
                    { "WorkshopSteamOnDownloadItemResult", &result },
                    { "WorkshopPendingTick", &tick },
                    { "WorkshopSteamUgc", &g_GetUgcAddr },
                };
                if (!HookEngine::BindEngineRows("Workshop download log", rows))
                    return false;

                bool ok = InstallInlineDetour32(g_PopulateMapDetour, populate, reinterpret_cast<void*>(PopulateMapHook),
                                                sizeof(kPopulateMapPrologue), kPopulateMapPrologue, sizeof(kPopulateMapPrologue),
                                                reinterpret_cast<void* volatile*>(&g_OrigPopulateMap));
                ok = ok && InstallInlineDetour32(g_EnsureItemDetour, ensure, reinterpret_cast<void*>(EnsureItemHook),
                                                 sizeof(kEnsureItemPrologue), kEnsureItemPrologue, sizeof(kEnsureItemPrologue),
                                                 reinterpret_cast<void* volatile*>(&g_OrigEnsureItem));
                ok = ok && InstallInlineDetour32(g_ItemInstalledDetour, installed, reinterpret_cast<void*>(ItemInstalledHook),
                                                 sizeof(kCallbackPrologue), kCallbackPrologue, sizeof(kCallbackPrologue),
                                                 reinterpret_cast<void* volatile*>(&g_OrigItemInstalled));
                ok = ok && InstallInlineDetour32(g_DownloadResultDetour, result, reinterpret_cast<void*>(DownloadResultHook),
                                                 sizeof(kCallbackPrologue), kCallbackPrologue, sizeof(kCallbackPrologue),
                                                 reinterpret_cast<void* volatile*>(&g_OrigDownloadResult));
                ok = ok && InstallInlineDetour32(g_TickDetour, tick, reinterpret_cast<void*>(TickHook),
                                                 sizeof(kTickPrologue), kTickPrologue, sizeof(kTickPrologue),
                                                 reinterpret_cast<void* volatile*>(&g_OrigTick));
                if (!ok)
                {
                    // Detours that did install keep forwarding to their trampolines.
                    LogShimA(LogLevel::Warn, kComponent, "[WSDL] a detour was refused; Workshop download log incomplete");
                    return false;
                }
                return true;
            }
        }

        void LogMissingWorkshopRequirementsForMission(const char* missionFile)
        {
            if (!missionFile || !missionFile[0])
                return;
            // g_Deps belongs to the shell thread that runs the lobby tick.
            if (g_LobbyThreadId == 0 || GetCurrentThreadId() != g_LobbyThreadId)
                return;
            // Lobby, preview and CRC reads open the BZN too; only a mission that is
            // loading counts, and each mission start is reported once.
            static FnGameStateGet gameState = reinterpret_cast<FnGameStateGet>(
                static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("GameState::Get")));
            if (!gameState || gameState() != kGameStateMissionRunning)
                return;
            if (_stricmp(g_LastDepsMission.c_str(), missionFile) == 0 && GetTickCount64() - g_LastDepsMs < 60000)
                return;
            g_LastDepsMission = missionFile;
            g_LastDepsMs = GetTickCount64();
            for (const auto& entry : g_Deps)
            {
                const DepRecord& record = entry.second;
                if (record.mapFile.empty() || _stricmp(record.mapFile.c_str(), missionFile) != 0)
                    continue;
                const std::vector<uint64_t> required = record.All();
                unsigned missing = 0;
                for (const uint64_t child : required)
                {
                    uint32_t state = 0;
                    if (!QueryItemState(child, state))
                        continue;
                    if ((state & kItemStateInstalled) && !(state & kItemStateNeedsUpdate))
                        continue;
                    ++missing;
                    char stateText[64] = {};
                    FormatState(state, stateText, sizeof(stateText));
                    LogShimA(LogLevel::Warn, kComponent,
                             "[DEPS] mission %s (item %llu) starts without required Workshop item %llu, state %s; "
                             "a script that needs it will fail to load",
                             missionFile, static_cast<unsigned long long>(entry.first),
                             static_cast<unsigned long long>(child), stateText);
                }
                if (missing == 0 && !required.empty())
                    LogShimA(LogLevel::Info, kComponent, "[DEPS] mission %s: all %u required Workshop item(s) installed",
                             missionFile, static_cast<unsigned>(required.size()));
                return;
            }
        }

        std::string FormatLobbyWorkshopMapLine()
        {
            g_MapLineShown = BuildMapLine();
            return g_MapLineShown;
        }

        void InstallLobbyWorkshopDownloadIfPossible()
        {
            if (g_InstallAttempted)
                return;
            g_InstallAttempted = true;
            g_Installed = InstallHooks();
            LogShimA(LogLevel::Info, kComponent, "[WSDL] Workshop map download log %s",
                     g_Installed ? "installed (lobby map check, ensureItem, Steam callbacks, tick)" : "not installed");
        }
    }
}
