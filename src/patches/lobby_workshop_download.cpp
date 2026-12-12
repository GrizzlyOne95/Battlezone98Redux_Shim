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
#include "bzr_hooks.h"
#include "gog_workshop_download.h"
#include "hook_engine.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "patcher.h"
#include "shim_log.h"
#include "openshim_l10n_text.h"

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>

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
            int g_DownloadPercent = -1;   // -1 = unknown
            std::string g_MapLineShown;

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
                if (g_ItemBusy)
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
