// autosave.cpp
// BZR Open Shim - engine-level single-player autosave support
//
// Copyright (C) 2025-2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Independent OpenShim implementation of BZR's native save call. The calling
// convention and stable byte signature were established by prior BZR 2.2.301
// reverse-engineering/testing. OpenShim does not link or require EXU/Lua.

#include "autosave.h"
#include "bzr_hooks_internal.h"
#include "diagnostic_switch.h"
#include "hook_engine.h"
#include "openshim_layout.h"
#include "engine_globals.h"
#include "autosave_gate.h"
#include "save_set_aside.h"
#include "autosave_notice.h"
#include "BZROpenShim.h"
#include "game_state.h"
#include "memory_access.h"
#include "native_save_flag.h"
#include "openshim_assets.h"
#include "quicksave.h"
#include "save_label_policy.h"
#include "save_side_data.h"
#include "scene_mutation_drain.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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
        bool VtableTypeNameMatches(uintptr_t vtableAddress, const char* expectedName);
    }

    namespace
    {
        using NativeSaveGameFn = bool(__cdecl*)(char*, int);
        using WorldUpdateRenderQueueFn = void(__thiscall*)(void*, void*);
        using MissionSaveFlag = volatile uint8_t*;

        // engine_addresses rows, bound together in AutoSaveAddressesBound().
        uintptr_t g_IsNetGameAddr = 0;
        uintptr_t g_EditModeAddr = 0;
        uintptr_t g_QueuedLoadNameBufferAddr = 0;
        uintptr_t g_CurrentAiMissionAddr = 0;
        constexpr size_t kQueuedLoadNameBufferLen = 16;

        // Existing patch-catalog slot for LegacyWorld::updateRenderQueue:
        // slot 32 of the DynamicGeometry vtable, checked by RTTI name.
        // Installed after RunPatcher() so this chains either stock BZR or the
        // OpenShim wrapper already present in the slot.
        uintptr_t g_WorldUpdateRenderQueueVtableSlot = 0;
        constexpr size_t kWorldUpdateRenderQueueVtableIndex = 32;

        bool AutoSaveAddressesBound()
        {
            static const bool bound = [] {
                uint32_t vtable = 0;
                const HookEngine::EngineRow rows[] = {
                    { "IsNetGameFlag", &g_IsNetGameAddr },
                    { "TerrainEditMode", &g_EditModeAddr },
                    { "QueuedLoadNameBuffer", &g_QueuedLoadNameBufferAddr },
                    { "CurrentAiMission", &g_CurrentAiMissionAddr },
                    { "DynamicGeometryVtable", &vtable },
                };
                if (!HookEngine::BindEngineRows("AutoSave", rows))
                    return false;
                if (!Hooks::VtableTypeNameMatches(vtable, ".?AVDynamicGeometry@@"))
                {
                    LogShimA(LogLevel::Warn, "autosave",
                             "DynamicGeometry RTTI mismatch at vtable 0x%08X; AutoSave stands down",
                             static_cast<unsigned>(vtable));
                    return false;
                }
                g_WorldUpdateRenderQueueVtableSlot =
                    vtable + kWorldUpdateRenderQueueVtableIndex * sizeof(void*);
                return true;
            }();
            return bound;
        }

        constexpr DWORD kDefaultIntervalSeconds = 120;
        constexpr DWORD kDefaultInitialDelaySeconds = 10;
        constexpr DWORD kDefaultRetrySeconds = 15;

        // A SaveGame fault means the engine walked a half-built mission, so the
        // gate that let the call through was wrong for that state. One fault
        // stands the feature down for the rest of the mission; this many across
        // the process stands it down until restart. Without the second cap a
        // wrong gate writes a fault - and, with WER LocalDumps configured, a
        // full-process dump - on every interval for as long as the game runs.
        constexpr LONG kMaxSaveFaultsPerProcess = 3;

        // Native bool __cdecl SaveGame(char* filename, int saveType).
        // -1 represents a wildcard byte.
        constexpr std::array<int, 54> kNativeSaveGameSignature = {
            0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x94, 0x00, 0x00, 0x00, 0xC6, 0x45, 0xFF, 0x01, 0xE8, -1, -1,
            -1, -1, 0x89, 0x85, 0x78, 0xFF, 0xFF, 0xFF, 0x68, -1, -1, -1, -1, 0xE8, -1, -1, -1, -1,
            0x83, 0xC4, 0x04, 0x0F, 0xB6, 0x05, -1, -1, -1, -1, 0x85, 0xC0, 0x0F, 0x84, -1, -1, -1, -1,
            0x6A, 0x2E
        };

        struct AutoSaveConfig
        {
            bool enabled = true;
            bool backupExisting = true;
            bool respectExternalAutoSave = true;
            ULONGLONG intervalMs = static_cast<ULONGLONG>(kDefaultIntervalSeconds) * 1000ULL;
            ULONGLONG initialDelayMs = static_cast<ULONGLONG>(kDefaultInitialDelaySeconds) * 1000ULL;
            ULONGLONG retryMs = static_cast<ULONGLONG>(kDefaultRetrySeconds) * 1000ULL;
        };

        AutoSaveConfig g_config;
        NativeSaveGameFn g_nativeSaveGame = nullptr;
        MissionSaveFlag g_missionSaveFlag = nullptr;
        WorldUpdateRenderQueueFn g_previousWorldUpdateRenderQueue = nullptr;
        bool g_hookInstalled = false;
        bool g_missionActive = false;
        bool g_missionSaveFaulted = false;
        bool g_saveDisabledForProcess = false;
        LONG g_saveFaultCount = 0;
        ULONGLONG g_nextSaveTick = 0;
        volatile LONG g_saveInProgress = 0;

        std::filesystem::path g_gameDirectory;
        std::filesystem::path g_autoSavePath;
        std::filesystem::path g_autoSaveLabelPath;
        std::filesystem::path g_autoSaveBackupPath;
        std::filesystem::file_time_type g_observedAutoSaveWriteTime{};
        bool g_haveObservedAutoSaveWriteTime = false;

        bool SafeReadByte(uintptr_t address, uint8_t& value) noexcept
        {
            __try
            {
                value = *reinterpret_cast<const volatile uint8_t*>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                value = 0;
                return false;
            }
        }

        // The engine keeps the current mission's short name here; it is the same
        // buffer the shell fills when a mission is queued for load.
        bool SafeReadMissionName(char (&value)[kQueuedLoadNameBufferLen + 1]) noexcept
        {
            value[0] = '\0';
            __try
            {
                const auto* text =
                    reinterpret_cast<const volatile char*>(g_QueuedLoadNameBufferAddr);
                for (size_t index = 0; index < kQueuedLoadNameBufferLen; ++index)
                {
                    const char ch = text[index];
                    if (ch == '\0')
                        break;
                    // Mission names are identifiers; anything else means the
                    // buffer holds something that is not a name right now.
                    if (ch < 0x20 || ch > 0x7E)
                    {
                        value[0] = '\0';
                        return false;
                    }
                    value[index] = ch;
                    value[index + 1] = '\0';
                }
                return value[0] != '\0';
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                value[0] = '\0';
                return false;
            }
        }

        bool SafeReadPointer(uintptr_t address, void*& value) noexcept
        {
            __try
            {
                value = *reinterpret_cast<void* const volatile*>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                value = nullptr;
                return false;
            }
        }

        MissionSaveFlag ResolveMissionSaveFlag(NativeSaveGameFn saveGame) noexcept
        {
            if (saveGame == nullptr)
                return nullptr;

            // Deriving the address from the already-qualified function keeps
            // this build-specific global out of the autosave feature code and
            // fails closed on drift. The decode itself lives in
            // native_save_flag.h so the host tests can cover the drift cases.
            const auto* entry = reinterpret_cast<const uint8_t*>(saveGame);
            __try
            {
                const uint32_t flagAddress = NativeSaveFlag::ReadFlagAddress(entry);
                if (flagAddress == 0)
                    return nullptr;

                auto* flag = reinterpret_cast<MissionSaveFlag>(static_cast<uintptr_t>(flagAddress));
                if (!NativeSaveFlag::IsPlausibleValue(*flag))
                    return nullptr;
                return flag;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        bool InvokeNativeNormalSaveGame(
            NativeSaveGameFn saveGame,
            MissionSaveFlag missionSaveFlag,
            char* filename,
            int saveType,
            DWORD& exceptionCode) noexcept
        {
            exceptionCode = 0;
            if (saveGame == nullptr || missionSaveFlag == nullptr)
                return false;

            // FUN_004fdc80, the stock normal-save wrapper, establishes
            // missionSave=0 before calling SaveGame. Direct callers such as
            // OpenShim must do the same because FUN_004fbe90 (mission save)
            // leaves this global set after it returns.
            //
            // The prior value is restored rather than forced to 0, because
            // FUN_004fbe90 sets the flag and only then opens a modal dialog
            // (FUN_0056ad10 -> FUN_005d48c0 -> FUN_005d4690, which runs its own
            // event loop). An autosave landing inside that window would
            // otherwise clear a flag the engine is still relying on and silently
            // downgrade the user's mission save to a normal one. The gate reads
            // uiWrapperActive at 0x00918324, which that dialog path does not
            // set, so the gate alone cannot be relied on to exclude it.
            uint8_t previous = 0;
            __try
            {
                previous = *missionSaveFlag;
                *missionSaveFlag = 0;
                const bool saved = saveGame(filename, saveType);
                *missionSaveFlag = previous;
                return saved;
            }
            __except (exceptionCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
            {
                __try
                {
                    *missionSaveFlag = previous;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                return false;
            }
        }

        // A non-null global is not proof that the object behind it was ever
        // constructed. SaveGame walks the mission through virtual calls, so the
        // cheapest honest check is that the pointer looks like a live C++
        // object: readable storage, a readable vtable, and code at slot 0.
        bool IsPlausiblePolymorphicObject(void* object) noexcept
        {
            if (!BZROpenShim::MemoryAccess::IsReadable(object, sizeof(void*)))
                return false;

            void* vtable = nullptr;
            if (!SafeReadPointer(reinterpret_cast<uintptr_t>(object), vtable) ||
                !BZROpenShim::MemoryAccess::IsReadable(vtable, sizeof(void*)))
            {
                return false;
            }

            void* firstVirtual = nullptr;
            if (!SafeReadPointer(reinterpret_cast<uintptr_t>(vtable), firstVirtual))
                return false;

            return BZROpenShim::MemoryAccess::IsExecutable(firstVirtual);
        }

        std::filesystem::path GetGameDirectory()
        {
            char modulePath[MAX_PATH]{};
            const DWORD length = GetModuleFileNameA(nullptr, modulePath, MAX_PATH);
            if (length == 0 || length >= MAX_PATH)
                return {};

            return std::filesystem::path(std::string(modulePath, length)).parent_path();
        }

        DWORD ReadIniDword(
            const std::filesystem::path& iniPath,
            const char* key,
            DWORD defaultValue,
            DWORD minimum,
            DWORD maximum)
        {
            const UINT raw = GetPrivateProfileIntA(
                "AutoSave", key, static_cast<INT>(defaultValue), iniPath.string().c_str());
            return (std::clamp)(static_cast<DWORD>(raw), minimum, maximum);
        }

        void LoadConfig()
        {
            g_config = {};
            const std::filesystem::path& iniPath = Layout::OpenShimIniPath();
            const std::string ini = Layout::OpenShimIniPathA();

            g_config.enabled = DiagnosticSwitch::IniBool("AutoSave", "Enabled", false, ini.c_str());
            g_config.backupExisting = DiagnosticSwitch::IniBool("AutoSave", "BackupExisting", true, ini.c_str());
            g_config.respectExternalAutoSave =
                DiagnosticSwitch::IniBool("AutoSave", "RespectExternalAutoSave", true, ini.c_str());

            const DWORD intervalSeconds = ReadIniDword(
                iniPath, "IntervalSeconds", kDefaultIntervalSeconds, 10, 3600);
            const DWORD initialDelaySeconds = ReadIniDword(
                iniPath, "InitialDelaySeconds", kDefaultInitialDelaySeconds, 0, 600);
            const DWORD retrySeconds = ReadIniDword(
                iniPath, "RetrySeconds", kDefaultRetrySeconds, 5, 120);

            g_config.intervalMs = static_cast<ULONGLONG>(intervalSeconds) * 1000ULL;
            g_config.initialDelayMs = static_cast<ULONGLONG>(initialDelaySeconds) * 1000ULL;
            g_config.retryMs = static_cast<ULONGLONG>(retrySeconds) * 1000ULL;

            // QuickSave shares the resolved SaveGame call and this main-thread
            // hook, so its switch is read alongside AutoSave's.
            QuickSave::LoadConfig(ini.c_str());
        }

        // The hook and SaveGame are needed when either feature is on.
        bool AnySaveFeatureEnabled()
        {
            return g_config.enabled || QuickSave::IsEnabled();
        }

        const uint8_t* FindPattern(const uint8_t* start, size_t size) noexcept
        {
            if (!start || size < kNativeSaveGameSignature.size())
                return nullptr;

            const size_t last = size - kNativeSaveGameSignature.size();
            for (size_t offset = 0; offset <= last; ++offset)
            {
                bool matched = true;
                for (size_t index = 0; index < kNativeSaveGameSignature.size(); ++index)
                {
                    const int expected = kNativeSaveGameSignature[index];
                    if (expected >= 0 && start[offset + index] != static_cast<uint8_t>(expected))
                    {
                        matched = false;
                        break;
                    }
                }

                if (matched)
                    return start + offset;
            }
            return nullptr;
        }

        NativeSaveGameFn ResolveNativeSaveGame()
        {
            HMODULE module = GetModuleHandleA(nullptr);
            if (!module)
                return nullptr;

            const auto* base = reinterpret_cast<const uint8_t*>(module);
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE)
                return nullptr;

            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE)
                return nullptr;

            const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
            const uint8_t* resolved = nullptr;
            size_t matchCount = 0;

            for (WORD sectionIndex = 0;
                 sectionIndex < nt->FileHeader.NumberOfSections;
                 ++sectionIndex, ++section)
            {
                if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
                    continue;

                const size_t sectionSize = section->Misc.VirtualSize != 0
                    ? static_cast<size_t>(section->Misc.VirtualSize)
                    : static_cast<size_t>(section->SizeOfRawData);
                const uint8_t* cursor = base + section->VirtualAddress;
                size_t remaining = sectionSize;

                while (remaining >= kNativeSaveGameSignature.size())
                {
                    const uint8_t* match = FindPattern(cursor, remaining);
                    if (!match)
                        break;

                    ++matchCount;
                    if (!resolved)
                        resolved = match;

                    const size_t consumed = static_cast<size_t>(match - cursor) + 1;
                    cursor += consumed;
                    remaining -= consumed;
                }
            }

            if (matchCount != 1 || !resolved)
            {
                LogShimA(
                    LogLevel::Error,
                    "autosave",
                    "Native SaveGame signature resolution failed/ambiguous (matches=%zu)",
                    matchCount);
                return nullptr;
            }

            LogShimA(LogLevel::Info, "autosave", "Resolved native SaveGame at %p", resolved);
            return reinterpret_cast<NativeSaveGameFn>(const_cast<uint8_t*>(resolved));
        }

        bool IsTerrainEditActive() noexcept
        {
            uint8_t editMode = 0;
            if (SafeReadByte(g_EditModeAddr, editMode) && editMode != 0)
                return true;
            return false;
        }

        // Reads everything the gate needs in one pass so a log line describes a
        // single consistent moment rather than a mix of re-probed values.
        //
        // TerrainEdit (0x009454B8) is deliberately absent: unscripted
        // single-player / Instant Action missions carry that flag while a manual
        // SaveGame still succeeds, so it stays diagnostic only. Dump
        // battlezone98redux.exe.38660.dmp was taken with editMode=1,
        // wrapperActive=1, screenType=1, userObject=0 (post-mission) and showed
        // that treating it as a gate would have permanently suppressed the timer
        // armed at 09:38:20.698 with initialDelay=10000ms.
        AutoSaveGate::ObservedState ObserveState() noexcept
        {
            AutoSaveGate::ObservedState state;
            state.missionSaveFaulted = g_missionSaveFaulted;
            state.saveDisabledForProcess = g_saveDisabledForProcess;

            uint8_t isNetGame = 0;
            void* userObject = nullptr;
            const ShellUiState ui = ReadShellUiState();
            if (!SafeReadByte(g_IsNetGameAddr, isNetGame) ||
                !SafeReadPointer(EngineGlobals::UserObjectSlot(), userObject) ||
                !ui.readable)
            {
                return state;
            }

            state.stateReadable = true;
            state.netGame = isNetGame != 0;
            state.userObjectPresent = userObject != nullptr;
            state.userObjectPlausible = IsPlausiblePolymorphicObject(userObject);
            state.pauseMenuOpen = IsPauseMenuOpen();
            state.uiWrapperActive = ui.wrapperActive;
            state.uiScreenPresent = ui.screenPresent;
            state.uiScreenType = ui.screenType;

            CURSORINFO info{};
            info.cbSize = sizeof(info);
            state.cursorVisible = GetCursorInfo(&info) && (info.flags & CURSOR_SHOWING) != 0;
            return state;
        }

        // A mission is "live" when the gate's non-UI preconditions hold: this is
        // what arms and disarms the timer, independently of whether a shell
        // screen is transiently in the way.
        bool IsSinglePlayerMissionActive(const AutoSaveGate::ObservedState& state) noexcept
        {
            return state.stateReadable && !state.netGame &&
                   state.userObjectPresent && state.userObjectPlausible;
        }

        void LogGateSnapshot(LogLevel level, const char* prefix, const AutoSaveGate::ObservedState& state)
        {
            LogShimA(
                level,
                "autosave",
                "%s readable=%u netGame=%u userObject=%u/%u pause=%u wrapper=%u screen=%u "
                "type=0x%02X(%s) cursor=%u terrainEdit=%u",
                prefix,
                state.stateReadable ? 1u : 0u,
                state.netGame ? 1u : 0u,
                state.userObjectPresent ? 1u : 0u,
                state.userObjectPlausible ? 1u : 0u,
                state.pauseMenuOpen ? 1u : 0u,
                state.uiWrapperActive ? 1u : 0u,
                state.uiScreenPresent ? 1u : 0u,
                static_cast<unsigned>(state.uiScreenType),
                DescribeScreenType(state.uiScreenType),
                state.cursorVisible ? 1u : 0u,
                IsTerrainEditActive() ? 1u : 0u);
        }

        void ResetMissionState()
        {
            g_missionActive = false;
            AutoSaveNotice::Hide();
            g_nextSaveTick = 0;
            g_haveObservedAutoSaveWriteTime = false;
            // A new mission gets a fresh attempt; the per-process budget in
            // g_saveFaultCount is what stops an endlessly wrong gate.
            g_missionSaveFaulted = false;
        }

        void CaptureAutoSaveWriteTime()
        {
            std::error_code error;
            if (!std::filesystem::exists(g_autoSavePath, error) || error)
            {
                g_haveObservedAutoSaveWriteTime = false;
                return;
            }

            const auto writeTime = std::filesystem::last_write_time(g_autoSavePath, error);
            if (error)
            {
                g_haveObservedAutoSaveWriteTime = false;
                return;
            }

            g_observedAutoSaveWriteTime = writeTime;
            g_haveObservedAutoSaveWriteTime = true;
        }

        bool ObserveExternalAutoSave(ULONGLONG now)
        {
            if (!g_config.respectExternalAutoSave ||
                InterlockedCompareExchange(&g_saveInProgress, 0, 0) != 0)
            {
                return false;
            }

            std::error_code error;
            if (!std::filesystem::exists(g_autoSavePath, error) || error)
                return false;

            const auto writeTime = std::filesystem::last_write_time(g_autoSavePath, error);
            if (error)
                return false;

            if (!g_haveObservedAutoSaveWriteTime)
            {
                g_observedAutoSaveWriteTime = writeTime;
                g_haveObservedAutoSaveWriteTime = true;
                return false;
            }
            if (writeTime == g_observedAutoSaveWriteTime)
                return false;

            g_observedAutoSaveWriteTime = writeTime;
            g_nextSaveTick = now + g_config.intervalMs;
            LogShimA(
                LogLevel::Info,
                "autosave",
                "Observed external Save\\auto.sav update; deferring OpenShim autosave for %llu ms",
                g_config.intervalMs);
            return true;
        }

        bool PreserveExistingAutoSave()
        {
            if (!g_config.backupExisting)
                return true;

            std::error_code error;
            if (!std::filesystem::exists(g_autoSavePath, error) || error)
                return !error;

            error.clear();
            if (std::filesystem::exists(g_autoSaveBackupPath, error))
                return !error;
            if (error)
                return false;

            std::filesystem::create_directories(g_autoSaveBackupPath.parent_path(), error);
            if (error)
                return false;

            const bool copied = std::filesystem::copy_file(
                g_autoSavePath,
                g_autoSaveBackupPath,
                std::filesystem::copy_options::none,
                error);
            if (!copied || error)
            {
                LogShimA(
                    LogLevel::Warn,
                    "autosave",
                    "Could not preserve existing autosave to %s (error=%d)",
                    g_autoSaveBackupPath.string().c_str(),
                    error.value());
                return false;
            }

            LogShimA(
                LogLevel::Info,
                "autosave",
                "Preserved pre-autosave file at %s",
                g_autoSaveBackupPath.string().c_str());
            return true;
        }

        // "CR NSDF 03: The Relic Discovered" for a mission a campaign INI
        // beside its .bzn lists, else the stem (Docs/AUTOSAVE.md "Slot
        // labels"). The folder scan runs once per mission, not per save.
        std::string LookUpMissionTitle(const std::string& stem)
        {
            static std::string s_stem;
            static std::string s_title;
            if (stem == s_stem)
                return s_title;
            s_stem = stem;
            s_title = stem;
            namespace Policy = SaveLabelPolicy;
            constexpr uintmax_t kMaxCampaignIniBytes = 256 * 1024;
            std::filesystem::path found;
            try
            {
                const auto gameDir = Assets::ResolveAssetRuntimeEnvironment().gameDir;
                std::vector<std::filesystem::path> roots{ gameDir / "addon" };
                for (auto& root : Assets::GetContentRootCandidates(gameDir))
                    roots.push_back(std::move(root));
                std::error_code ec;
                std::filesystem::path folder;
                for (const auto& root : roots)
                    if (!root.empty() && std::filesystem::is_regular_file(root / (stem + ".bzn"), ec))
                    {
                        folder = root;
                        break;
                    }
                if (!folder.empty())
                    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
                    {
                        const auto& path = it->path();
                        if (_wcsicmp(path.extension().c_str(), L".ini") != 0)
                            continue;
                        const uintmax_t size = std::filesystem::file_size(path, ec);
                        if (ec || size == 0 || size > kMaxCampaignIniBytes)
                        {
                            ec.clear();
                            continue;
                        }
                        std::ifstream in(path, std::ios::binary);
                        const std::string ini((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                        LobbyBriefingPolicy::CampaignEntry entry;
                        if (!LobbyBriefingPolicy::FindCampaignEntry(ini, stem, entry))
                            continue;
                        const std::string campaign = Policy::DescriptionName(ini);
                        s_title = Policy::MissionTitle(stem, campaign, entry.missionIndex, entry.missionName);
                        found = path;
                        break;
                    }
            }
            catch (...)
            {
                s_title = stem;
            }
            LogShimA(LogLevel::Info, "autosave", "Save label for %s: '%s' (%s)", stem.c_str(), s_title.c_str(),
                     found.empty() ? "no campaign entry" : found.filename().string().c_str());
            return s_title;
        }

        void WriteSaveLabel(const std::filesystem::path& labelPath, const char* suffix)
        {
            // This file is the text drawn on the injected AutoSave load button,
            // so it is for the player, not for parsing. Naming the mission and
            // the time is the difference between "AutoSave" and knowing which
            // one it is.
            char missionName[kQueuedLoadNameBufferLen + 1] = {};
            const bool haveMission = SafeReadMissionName(missionName);
            const std::string title =
                haveMission ? LookUpMissionTitle(SaveLabelPolicy::MissionStem(missionName)) : std::string();
            SYSTEMTIME now = {};
            GetLocalTime(&now);
            const SaveLabelPolicy::LocalTime when{ now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute };

            std::ofstream label(labelPath, std::ios::binary | std::ios::trunc);
            if (label.is_open())
                label << SaveLabelPolicy::FormatLabel(title, suffix, &when);
            else
                LogShimA(
                    LogLevel::Warn,
                    "autosave",
                    "Could not write %s label %s",
                    suffix,
                    labelPath.string().c_str());
        }

        // One SaveGame call to savePath with the shared fault handling. Only the
        // rolling autosave slot is backed up and has its write time tracked;
        // other slots (QuickSave) are written in place.
        bool PerformSave(
            const AutoSaveGate::ObservedState& gateState,
            const std::filesystem::path& savePath,
            const std::filesystem::path& labelPath,
            const char* labelSuffix,
            const char* noticeText)
        {
            const bool isAutoSaveSlot = savePath == g_autoSavePath;
            if (!g_nativeSaveGame || Hooks::SaveDeletePending(savePath) ||
                InterlockedCompareExchange(&g_saveInProgress, 1, 0) != 0)
                return false;

            bool success = false;
            try
            {
                std::error_code error;
                std::filesystem::create_directories(savePath.parent_path(), error);
                // Sort out what an earlier, unfinished save left behind
                // before anything reads the slot: the autosave backup below
                // copies it, and must copy the last good save, not a
                // truncated one (#1658).
                const SaveSetAside::Recovery earlier =
                    error ? SaveSetAside::Recovery::NothingSetAside
                          : SaveSetAside::RecoverUnfinishedSave(savePath, true);
                if (earlier != SaveSetAside::Recovery::NothingSetAside)
                {
                    const char* what =
                        earlier == SaveSetAside::Recovery::Restored
                            ? "An earlier save of %s did not finish; put the previous one back first"
                            : earlier == SaveSetAside::Recovery::KeptBesideSlot
                                  ? "An older copy of %s was still set aside after a finished save; kept it as "
                                    ".openshim.kept"
                                  : "An earlier save of %s left a set-aside copy that could not be moved; this "
                                    "save is written in place and the copy stays as .openshim.prev";
                    LogShimA(
                        earlier == SaveSetAside::Recovery::RestoreFailed ? LogLevel::Error : LogLevel::Warn,
                        "autosave",
                        what,
                        savePath.filename().string().c_str());
                }
                if (error)
                {
                    LogShimA(
                        LogLevel::Error,
                        "autosave",
                        "Could not create Save directory for %s (error=%d)",
                        savePath.string().c_str(),
                        error.value());
                }
                else if (isAutoSaveSlot && !PreserveExistingAutoSave())
                {
                    LogShimA(LogLevel::Warn, "autosave", "Autosave aborted because backup preservation failed");
                }
                else
                {
                    std::string filename = savePath.string();
                    // SaveGame writes the slot in place. Set the last good
                    // save aside first, so a faulted or refused save does not
                    // leave a truncated file as the only one the load screen
                    // offers. What an earlier cycle left behind was sorted
                    // out above; BeforeSave marks this one as started
                    // (#1658).
                    const SaveSetAside::SetAside setAside = SaveSetAside::BeforeSave(savePath);

                    Hooks::TakeQuietedLuaSaveLogLines();
                    Hooks::BeforeNativeSave();
                    DWORD exceptionCode = 0;
                    const bool saved = InvokeNativeNormalSaveGame(
                        g_nativeSaveGame,
                        g_missionSaveFlag,
                        filename.data(),
                        0,
                        exceptionCode);
                    Hooks::AfterNativeSave(filename.c_str(), exceptionCode == 0 && saved);

                    std::error_code restoreError;
                    const SaveSetAside::Outcome setAsideOutcome = SaveSetAside::AfterSave(
                        savePath, exceptionCode == 0 && saved, setAside.setAside, restoreError);
                    if (setAsideOutcome == SaveSetAside::Outcome::RestoredPrevious ||
                        setAsideOutcome == SaveSetAside::Outcome::RestoreFailed)
                    {
                        const bool failed = setAsideOutcome == SaveSetAside::Outcome::RestoreFailed;
                        LogShimA(
                            failed ? LogLevel::Error : LogLevel::Warn,
                            "autosave",
                            failed ? "Could not restore the previous %s (error=%d); it stays beside the slot as "
                                     ".openshim.prev"
                                   : "Restored the previous %s after a failed save (error=%d)",
                            savePath.filename().string().c_str(),
                            restoreError.value());
                    }

                    if (exceptionCode != 0)
                    {
                        // The call already touched the file, so its timestamp
                        // moved; re-observe it here or ObserveExternalAutoSave
                        // reports our own half-written file as somebody else's
                        // autosave and silently pushes the deadline out.
                        if (isAutoSaveSlot)
                            CaptureAutoSaveWriteTime();

                        g_missionSaveFaulted = true;
                        ++g_saveFaultCount;
                        LogShimA(
                            LogLevel::Error,
                            "autosave",
                            "Native SaveGame raised exception 0x%08lX for %s "
                            "(fault %ld of %ld); %s may be truncated",
                            exceptionCode,
                            filename.c_str(),
                            g_saveFaultCount,
                            kMaxSaveFaultsPerProcess,
                            savePath.filename().string().c_str());
                        // The gate said this state was safe and it was not, so
                        // record what it saw: that snapshot is the only way to
                        // learn which global actually discriminates.
                        LogGateSnapshot(LogLevel::Error, "Gate state at fault:", gateState);

                        if (g_saveFaultCount >= kMaxSaveFaultsPerProcess)
                        {
                            g_saveDisabledForProcess = true;
                            LogShimA(
                                LogLevel::Error,
                                "autosave",
                                "Disabling autosave for this process after %ld SaveGame faults",
                                g_saveFaultCount);
                        }
                        else
                        {
                            LogShimA(
                                LogLevel::Warn,
                                "autosave",
                                "Standing down autosave until the next mission starts");
                        }
                    }
                    else if (!saved)
                    {
                        LogShimA(LogLevel::Warn, "autosave", "Native SaveGame returned false for %s", filename.c_str());
                    }
                    else
                    {
                        WriteSaveLabel(labelPath, labelSuffix);
                        AutoSaveNotice::Show(noticeText);
                        success = true;
                        g_saveFaultCount = 0;
                        LogShimA(LogLevel::Info, "autosave", "Saved %s (%ld Lua save log lines skipped)",
                                 filename.c_str(), Hooks::TakeQuietedLuaSaveLogLines());
                    }
                }
            }
            catch (...)
            {
                LogShimA(LogLevel::Error, "autosave", "Unhandled C++ exception while preparing autosave");
            }

            InterlockedExchange(&g_saveInProgress, 0);
            if (success && isAutoSaveSlot)
                CaptureAutoSaveWriteTime();
            return success;
        }

        bool PerformAutoSave(const AutoSaveGate::ObservedState& gateState)
        {
            return PerformSave(gateState, g_autoSavePath, g_autoSaveLabelPath, "AutoSave", "Game autosaved.");
        }

        // SaveGame serializes the current AiMission without a null check, and
        // the player object can exist while that global is still (or already)
        // null: observed as a 0xC0000005 at 0x005D7593 about 10 s into a mission.
        bool HaveCurrentAiMission() noexcept
        {
            void* aiMission = nullptr;
            return SafeReadPointer(g_CurrentAiMissionAddr, aiMission) && aiMission != nullptr;
        }

        void __fastcall AutoSaveWorldUpdateRenderQueueHook(void* thisPtr, void*, void* renderQueue)
        {
            const Hooks::RenderQueueHookScope renderQueueScope;
            const WorldUpdateRenderQueueFn previous = g_previousWorldUpdateRenderQueue;
            if (previous)
                previous(thisPtr, renderQueue);
            // AutoSaveTick() can call SaveGame and QuickSave::Tick() can call
            // SaveGame or SetShellState(8). SetShellState(8) runs
            // BzrSetRunningHook synchronously, whose mission-exit callbacks
            // destroy Ogre Entities (such as skinned gibs) whose SubEntities
            // are already queued in mRenderQueue for this frame (#1666). Defer
            // both to frameStarted via Hooks::RunDeferredSceneMutations; run
            // inline only when the drain could not install.
            if (!Hooks::BeginRenderQueueSceneAccess())
            {
                AutoSaveTick();
                QuickSave::Tick();
            }
        }

        bool InstallMainThreadHook()
        {
            auto* const slot = reinterpret_cast<PVOID volatile*>(g_WorldUpdateRenderQueueVtableSlot);
            void* current = nullptr;
            __try
            {
                current = *slot;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                current = nullptr;
            }

            void* const hook = reinterpret_cast<void*>(&AutoSaveWorldUpdateRenderQueueHook);
            if (current == hook)
            {
                g_hookInstalled = true;
                return true;
            }
            if (!current || !BZROpenShim::MemoryAccess::IsExecutable(current))
            {
                LogShimA(LogLevel::Error, "autosave", "World-update vtable target is invalid (%p)", current);
                return false;
            }

            DWORD oldProtect = 0;
            if (!VirtualProtect(
                    reinterpret_cast<void*>(g_WorldUpdateRenderQueueVtableSlot),
                    sizeof(void*), PAGE_READWRITE, &oldProtect))
            {
                LogShimA(LogLevel::Error, "autosave", "VirtualProtect failed for update hook (err=%lu)", GetLastError());
                return false;
            }

            g_previousWorldUpdateRenderQueue = reinterpret_cast<WorldUpdateRenderQueueFn>(current);
            void* const observed = InterlockedCompareExchangePointer(slot, hook, current);

            DWORD ignored = 0;
            VirtualProtect(
                reinterpret_cast<void*>(g_WorldUpdateRenderQueueVtableSlot),
                sizeof(void*), oldProtect, &ignored);
            FlushInstructionCache(
                GetCurrentProcess(),
                reinterpret_cast<void*>(g_WorldUpdateRenderQueueVtableSlot),
                sizeof(void*));

            if (observed != current)
            {
                g_previousWorldUpdateRenderQueue = nullptr;
                LogShimA(
                    LogLevel::Warn,
                    "autosave",
                    "World-update vtable changed during install (%p -> %p); hook skipped",
                    current,
                    observed);
                return false;
            }

            g_hookInstalled = true;
            LogShimA(LogLevel::Info, "autosave", "Installed main-thread hook; chained target %p", current);
            return true;
        }

        void RestoreMainThreadHook()
        {
            if (!g_hookInstalled || !g_previousWorldUpdateRenderQueue)
                return;

            auto* const slot = reinterpret_cast<PVOID volatile*>(g_WorldUpdateRenderQueueVtableSlot);
            void* const hook = reinterpret_cast<void*>(&AutoSaveWorldUpdateRenderQueueHook);

            DWORD oldProtect = 0;
            if (!VirtualProtect(
                    reinterpret_cast<void*>(g_WorldUpdateRenderQueueVtableSlot),
                    sizeof(void*), PAGE_READWRITE, &oldProtect))
            {
                return;
            }

            InterlockedCompareExchangePointer(
                slot,
                reinterpret_cast<void*>(g_previousWorldUpdateRenderQueue),
                hook);

            DWORD ignored = 0;
            VirtualProtect(
                reinterpret_cast<void*>(g_WorldUpdateRenderQueueVtableSlot),
                sizeof(void*), oldProtect, &ignored);

            g_hookInstalled = false;
            g_previousWorldUpdateRenderQueue = nullptr;
        }
    }

    bool IsOpenShimSaveInProgress()
    {
        return g_saveInProgress != 0;
    }

    bool InitializeAutoSave()
    {
        if (g_hookInstalled)
            return true;
        if (!AutoSaveAddressesBound())
            return false;

        g_gameDirectory = GetGameDirectory();
        if (g_gameDirectory.empty())
        {
            LogShimA(LogLevel::Error, "autosave", "Could not resolve game directory");
            return false;
        }

        // Existing Campaign Reimagined/OpenShim load-button contract.
        g_autoSavePath = g_gameDirectory / "Save" / "auto.sav";
        g_autoSaveLabelPath = g_gameDirectory / "Save" / "auto.label.txt";
        g_autoSaveBackupPath =
            g_gameDirectory / "Save" / "AutoSaveBackups" / "auto.pre_autosave.sav";

        LoadConfig();
        if (!g_config.enabled)
            LogShimA(LogLevel::Info, "autosave", "Engine-level autosave disabled by openshim.ini");
        if (!AnySaveFeatureEnabled())
            return true;

        g_nativeSaveGame = ResolveNativeSaveGame();
        g_missionSaveFlag = ResolveMissionSaveFlag(g_nativeSaveGame);
        if (!g_nativeSaveGame || !g_missionSaveFlag || !InstallMainThreadHook())
        {
            g_nativeSaveGame = nullptr;
            g_missionSaveFlag = nullptr;
            return false;
        }

        ResetMissionState();
        if (!g_config.enabled)
            return true; // the hook runs for QuickSave only
        if (GetModuleHandleA("exu.dll") != nullptr)
        {
            LogShimA(
                LogLevel::Info,
                "autosave",
                "EXU detected; OpenShim stays self-contained and defers when another component updates Save\\auto.sav");
        }

        LogShimA(
            LogLevel::Info,
            "autosave",
            "Enabled path=%s interval=%llu ms initialDelay=%llu ms backup=%d externalCoexistence=%d",
            g_autoSavePath.string().c_str(),
            g_config.intervalMs,
            g_config.initialDelayMs,
            g_config.backupExisting ? 1 : 0,
            g_config.respectExternalAutoSave ? 1 : 0);
        return true;
    }

    bool ReloadAutoSaveConfig()
    {
        if (g_gameDirectory.empty())
        {
            // Nothing has initialized yet. That is either a first enable on a
            // build where startup skipped setup, or a build the patcher refused.
            // Re-check the gate rather than inheriting the caller's: the settings
            // page is reachable independently of it, and InitializeAutoSave
            // resolves version-specific addresses.
            if (!AutoSaveAddressesBound())
            {
                LogShimA(
                    LogLevel::Warn,
                    "autosave",
                    "Cannot enable AutoSave: its engine addresses do not bind on this build");
                return false;
            }
            return InitializeAutoSave();
        }

        const bool wasEnabled = g_config.enabled;
        const ULONGLONG previousIntervalMs = g_config.intervalMs;
        LoadConfig();

        if (!g_config.enabled)
        {
            // Only on an actual on->off change: QuickSave shares this settings
            // group, and resetting here would clear the per-mission SaveGame
            // fault latch that still guards Ctrl+Home.
            if (wasEnabled)
            {
                ResetMissionState();
                LogShimA(LogLevel::Info, "autosave", "Disabled live from OpenShim settings");
            }
            if (!QuickSave::IsEnabled())
                return true;
        }

        // A game launched with AutoSave and QuickSave disabled never resolved
        // SaveGame or installed the recurring hook, so enabling either must
        // finish setup live.
        if (!g_nativeSaveGame || !g_missionSaveFlag)
        {
            g_nativeSaveGame = ResolveNativeSaveGame();
            g_missionSaveFlag = ResolveMissionSaveFlag(g_nativeSaveGame);
            if (!g_nativeSaveGame || !g_missionSaveFlag)
                return false;
        }
        if (!g_hookInstalled && !InstallMainThreadHook())
        {
            g_nativeSaveGame = nullptr;
            g_missionSaveFlag = nullptr;
            return false;
        }

        if (!g_config.enabled)
            return true; // QuickSave only

        if (!wasEnabled)
        {
            // Turning the feature back on by hand is an explicit request to try
            // again, so it clears a fault stand-down as well as re-entering
            // normal mission detection - the initial grace period still applies
            // when AutoSave is enabled mid-mission.
            if (g_saveDisabledForProcess || g_saveFaultCount != 0)
            {
                LogShimA(
                    LogLevel::Info,
                    "autosave",
                    "Clearing SaveGame fault stand-down (%ld prior faults) on explicit re-enable",
                    g_saveFaultCount);
            }
            g_saveDisabledForProcess = false;
            g_saveFaultCount = 0;
            ResetMissionState();
        }
        else if (g_missionActive && previousIntervalMs != g_config.intervalMs)
        {
            // A changed interval starts fresh from the moment it is selected.
            g_nextSaveTick = GetTickCount64() + g_config.intervalMs;
        }

        LogShimA(
            LogLevel::Info,
            "autosave",
            "Reloaded live config enabled=1 interval=%llu ms initialDelay=%llu ms",
            g_config.intervalMs,
            g_config.initialDelayMs);
        return true;
    }

    void ShutdownAutoSave()
    {
        RestoreMainThreadHook();
        g_nativeSaveGame = nullptr;
        g_missionSaveFlag = nullptr;
        ResetMissionState();
        InterlockedExchange(&g_saveInProgress, 0);
    }

    void RunDeferredAutoSaveTicks()
    {
        if (!g_hookInstalled)
            return;
        AutoSaveTick();
        QuickSave::Tick();
    }

    void AutoSaveTick()
    {
        // Mission tracking also runs for QuickSave alone: it is what clears a
        // per-mission SaveGame fault latch when the next mission starts.
        if (!AnySaveFeatureEnabled() || !g_nativeSaveGame || g_saveDisabledForProcess)
            return;

        // Outside a single-player mission (the shell, any network game) the
        // only question is whether one has started, and a quarter second is
        // soon enough to notice. The observation reads a dozen globals through
        // guarded queries, and this hook runs for every camera every frame.
        static ULONGLONG s_nextIdleObserve = 0;
        if (!g_missionActive)
        {
            const ULONGLONG idleNow = GetTickCount64();
            if (idleNow < s_nextIdleObserve)
                return;
            s_nextIdleObserve = idleNow + 250;
        }

        const AutoSaveGate::ObservedState gateState = ObserveState();
        if (!IsSinglePlayerMissionActive(gateState))
        {
            if (g_missionActive)
                LogShimA(LogLevel::Debug, "autosave", "Single-player mission ended; timer reset");
            ResetMissionState();
            return;
        }

        const ULONGLONG now = GetTickCount64();
        if (!g_missionActive)
        {
            g_missionActive = true;
            g_nextSaveTick = now + g_config.initialDelayMs;
            CaptureAutoSaveWriteTime();
            if (g_config.enabled)
                LogShimA(
                    LogLevel::Info,
                    "autosave",
                    "Single-player mission detected; first autosave eligible in %llu ms",
                    g_config.initialDelayMs);
            // Pair every "mission detected" with what convinced it, so a log
            // from a repro says which globals the gate believed.
            LogGateSnapshot(LogLevel::Debug, "Gate state at mission detect:", gateState);
            return;
        }

        if (!g_config.enabled)
            return;

        // Deadline first: ObserveExternalAutoSave stats Save\auto.sav, and
        // evaluating it before the cheap tick compare made every frame of a
        // mission pay for a filesystem call.
        if (now < g_nextSaveTick || ObserveExternalAutoSave(now))
            return;

        // Keep the deadline expired while paused/in shell UI or after a fault.
        // The first normal gameplay update once the gate clears saves.
        const AutoSaveGate::GateResult gate = AutoSaveGate::Evaluate(gateState);
        if (!gate.MaySave())
        {
            static ULONGLONG s_lastDeferLogTick = 0;
            static const char* s_lastDeferReason = nullptr;
            const bool reasonChanged = s_lastDeferReason != gate.reason;
            const bool intervalElapsed = now - s_lastDeferLogTick >= 5000ULL;
            if (reasonChanged || intervalElapsed)
            {
                LogShimA(
                    LogLevel::Debug,
                    "autosave",
                    "Deferring autosave (%s): %s (terrainEdit=%u)",
                    AutoSaveGate::DescribeDecision(gate.decision),
                    gate.reason,
                    IsTerrainEditActive() ? 1u : 0u);
                s_lastDeferLogTick = now;
                s_lastDeferReason = gate.reason;
            }
            return;
        }

        if (!HaveCurrentAiMission())
        {
            static ULONGLONG s_lastNoMissionLogTick = 0;
            if (now - s_lastNoMissionLogTick >= 5000ULL)
            {
                LogShimA(LogLevel::Debug, "autosave", "Deferring autosave: no current AiMission yet");
                s_lastNoMissionLogTick = now;
            }
            return;
        }

        const ULONGLONG base = GetTickCount64();
        g_nextSaveTick = base + (PerformAutoSave(gateState) ? g_config.intervalMs : g_config.retryMs);
    }

    MissionSaveResult SaveMissionNow(
        const char* stem, const char* labelSuffix, const char* noticeText, const char*& reason)
    {
        reason = "saved";
        if (!g_nativeSaveGame || !g_missionSaveFlag || g_gameDirectory.empty() || !stem || !*stem)
        {
            reason = "native SaveGame not resolved";
            return MissionSaveResult::Refused;
        }

        const AutoSaveGate::ObservedState gateState = ObserveState();
        const AutoSaveGate::GateResult gate = AutoSaveGate::Evaluate(gateState);
        if (!gate.MaySave())
        {
            reason = gate.reason;
            return gate.decision == AutoSaveGate::Decision::FaultLatched ? MissionSaveResult::Failed
                                                                         : MissionSaveResult::Refused;
        }
        if (!HaveCurrentAiMission())
        {
            reason = "no current AiMission yet";
            return MissionSaveResult::Refused;
        }

        const std::filesystem::path saveDir = g_gameDirectory / "Save";
        const std::string name(stem);
        if (!PerformSave(gateState, saveDir / (name + ".sav"), saveDir / (name + ".label.txt"),
                         labelSuffix, noticeText))
        {
            reason = "SaveGame failed (see log)";
            return MissionSaveResult::Failed;
        }
        return MissionSaveResult::Saved;
    }

    bool IsMissionLiveForLoad(const char*& reason)
    {
        // The save gate without its fault latch: a load is the way out of a
        // mission whose save faulted, so that latch must not block it.
        AutoSaveGate::ObservedState state = ObserveState();
        state.missionSaveFaulted = false;
        state.saveDisabledForProcess = false;
        const AutoSaveGate::GateResult gate = AutoSaveGate::Evaluate(state);
        reason = gate.reason;
        return gate.MaySave();
    }
}
