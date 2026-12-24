// global_cr_assets.cpp
// BZR Open Shim - opt-in: expose Campaign Reimagined's fixed visual, model,
// rig, collision, and audio assets (Option B) across all single-player content
// (and multiplayer only when MpGateLiftActive() is true), without leaking CR
// ODFs, missions, scripts, or text.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// How it works (verified against GOG Redux 2.2.301):
//   1. Ogre "Modable" overlay (Ogre76Archive):
//      Every cWorkshop::build*Resource clears non-stock overlays via
//      Ogre76ArchiveClearOverlays (0x00667E40, __thiscall void(this)) and then
//      adds enabled mods (priority 100+n..101) and the active mission folder
//      (priority 10) via Ogre76ArchiveAddOverlay (0x006679C0, __thiscall
//      void(this, int priority, const Msvc120StdString* path)).
//      Lookup (FUN_00669800) picks the strictly highest priority (stock
//      BZ_ASSETS is -1). Detouring Ogre76ArchiveClearOverlays and injecting CR
//      at priority 1 beats stock while yielding to every active mission or
//      enabled Global Mod.
//   2. Engine VFS (0x00820E00 -> 0x00820F10 -> 0x008279C0):
//      Lowest source index wins: addon\ (0), enabled mods, active mission
//      folder, then stock ZIX archives. Detouring VfsRebuildIndex (0x00820F10)
//      appends CR via ModSourceRegister (0x00820E00, which deduplicates
//      case-insensitively — if CR is already registered for a CR mission, it
//      returns false and CR runs unfiltered). When newly appended, its exact
//      source index is *VfsExtraSourceCount (DAT_00946730).
//      Detouring VfsScanSources (0x008279C0, __cdecl void*(size_t* outCount))
//      compacts the returned 32-byte record array in-place, keeping only
//      Option B extensions (.vdf, .sdf, .geo, .wav, .act) for the injected CR
//      source index. ODFs, missions, scripts, text, and INIs are dropped.
//   3. Multiplayer gate:
//      The return address into Ogre76ArchiveClearOverlays identifies whether
//      the current build is an MP mount builder (buildMPResources 0x0076A240
//      or buildSingleMPResource 0x0076B350). On MP builds both channels stand
//      down completely unless OsVersionHandshake::MpGateLiftActive() is true.
//
// Off unless [Mods] GlobalCrAssets = 1. OPENSHIM_DISABLE_GLOBAL_CR_ASSETS=1
// forces it off as a diagnostic kill switch.

#include "global_cr_assets.h"
#include "global_cr_assets_policy.h"

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "openshim_assets.h"
#include "os_version_handshake.h"
#include "patcher.h"
#include "shim_log.h"
#include "skirmish.h"
#include "skirmish_aip_resources.h"

#include <Windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <vector>
#include <string>
#include <string_view>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace fs = std::filesystem;

            constexpr char kComponent[] = "global-cr-assets";
            constexpr char kDisableSwitch[] = "OPENSHIM_DISABLE_GLOBAL_CR_ASSETS";
            constexpr wchar_t kCrWorkshopIdW[] = L"3686673790";
            constexpr size_t kEnginePathLimit = 0xFF;

            // The MP mount builders (same rows as mod_subfolders.cpp), as [start, next function) ranges bound from
            // patches.json (MpBuildResources/-End, MpBuildSingleResource/-End).
            uint32_t g_MpBuilderRanges[2][2] = {};

            bool BindMpBuilderRanges(const char* feature)
            {
                const HookEngine::EngineRow rows[] = {
                    { "MpBuildResources", &g_MpBuilderRanges[0][0] },
                    { "MpBuildResourcesEnd", &g_MpBuilderRanges[0][1] },
                    { "MpBuildSingleResource", &g_MpBuilderRanges[1][0] },
                    { "MpBuildSingleResourceEnd", &g_MpBuilderRanges[1][1] },
                };
                return HookEngine::BindEngineRows(feature, rows);
            }

            // MSVC120 (VS2013) std::string ABI: 16-byte SSO buffer or const char*
            // pointer at +0x00, size at +0x10, capacity at +0x14 (24 bytes total).
            struct Msvc120StdString
            {
                union
                {
                    char buf[16];
                    const char* ptr;
                } bx;
                uint32_t size;
                uint32_t cap;
            };
            static_assert(sizeof(Msvc120StdString) == 24, "Msvc120StdString must be 24 bytes");

            Msvc120StdString MakeMsvc120StringView(const std::string& s) noexcept
            {
                Msvc120StdString out = {};
                const uint32_t len = static_cast<uint32_t>(s.size());
                if (len < 16u)
                {
                    if (len > 0)
                        std::memcpy(out.bx.buf, s.data(), len);
                    out.bx.buf[len] = '\0';
                    out.size = len;
                    out.cap = 15u;
                }
                else
                {
                    out.bx.ptr = s.c_str();
                    out.size = len;
                    out.cap = len;
                }
                return out;
            }

            // Record returned by VfsScanSources (FUN_008279C0): 32 bytes each.
            // +0x00..+0x0F: 16-char lower-cased filename key (FUN_00827640)
            // +0x10..+0x11: uint16_t source index
            // +0x12..+0x1F: zeroed/padding
            struct VfsScanRecord
            {
                char name[16];
                uint16_t sourceIndex;
                uint8_t reserved[14];
            };
            static_assert(sizeof(VfsScanRecord) == 32, "VfsScanRecord must be 32 bytes");

            // Stock prologues verified against GOG Redux 2.2.301.
            // Ogre76ArchiveClearOverlays (0x00667E40):
            //   push ebp / mov ebp,esp / sub esp,1Ch / mov [ebp-8],ecx (9 bytes)
            constexpr size_t kClearOverlaysPatchLen = 9;
            constexpr uint8_t kClearOverlaysStock[kClearOverlaysPatchLen] = {
                0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x1C, 0x89, 0x4D, 0xF8
            };

            // VfsRebuildIndex (0x00820F10):
            //   push ebp / mov ebp,esp / sub esp,0Ch / mov dword [ebp-0Ch],1 (13 bytes)
            constexpr size_t kVfsRebuildPatchLen = 13;
            constexpr uint8_t kVfsRebuildStock[kVfsRebuildPatchLen] = {
                0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0xC7, 0x45, 0xF4, 0x01, 0x00, 0x00, 0x00
            };

            // VfsScanSources (0x008279C0):
            //   push ebp / mov ebp,esp / push -1 / push <SEH handler> (10 bytes;
            //   the handler address, bytes 6-9, is not compared)
            constexpr size_t kVfsScanPatchLen = 10;
            constexpr uint8_t kVfsScanStock[kVfsScanPatchLen] = {
                0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0xCC, 0xCC, 0xCC, 0xCC
            };
            constexpr GuardSkip kVfsScanSkip = { 6, 4 };

            using FnClearOverlays = void(__thiscall*)(void* archiveThis);
            using FnAddOverlay = void(__thiscall*)(void* archiveThis, int priority, const Msvc120StdString* path);
            using FnVfsRebuildIndex = int(__cdecl*)();
            using FnVfsScanSources = void*(__cdecl*)(size_t* outCount);
            using FnModSourceRegister = unsigned char(__cdecl*)(const char* path);

            InlineDetour32 g_ClearOverlaysDetour = {};
            InlineDetour32 g_VfsRebuildDetour = {};
            InlineDetour32 g_VfsScanDetour = {};

            FnClearOverlays g_OrigClearOverlays = nullptr;
            FnAddOverlay g_AddOverlay = nullptr;
            FnVfsRebuildIndex g_OrigVfsRebuild = nullptr;
            FnVfsScanSources g_OrigVfsScan = nullptr;
            FnModSourceRegister g_RegisterSource = nullptr;
            const int* g_ExtraSourceCountPtr = nullptr;
            // The registered source paths, 256 bytes each (#1611). Null when the
            // name did not resolve; CR then keeps the old unfiltered fallback.
            const char* g_ExtraSourcePaths = nullptr;

            bool g_HooksInstalled = false;
            bool g_ConfigInitialized = false;
            volatile bool g_Enabled = false;
            // Native skirmish (#1227): CR's skirmish entry scripts in
            // single-player builds, with or without GlobalCrAssets.
            volatile bool g_SkirmishScripts = false;
            std::string g_CrRootNarrow;

            // Per-build state shared between Ogre76ArchiveClearOverlays ->
            // VfsRebuildIndex -> VfsScanSources on the main/mount thread.
            bool g_LastBuildWasMp = false;
            int g_InjectedCrSourceIndex = -1;
            // #1611: fingerprint of the source list right after OpenShim added CR,
            // so a repeat rebuild (no stock clear) can recognise its own injection.
            GlobalCrAssetsPolicy::SourceListFingerprint g_InjectedListFp;
            int g_LastOwnInjectionLogged = -1;
            // Skirmish on a workshop map: "<stem>.lua" while its stub is
            // served this build, and the source index of the stub folder.
            std::string g_MapLua;
            int g_StubSourceIndex = -1;
            // What the injected source may expose in this build.
            bool g_FilterAssets = false;
            bool g_FilterSkirmish = false;
            thread_local bool g_InClearHook = false;

            bool IsEnvSet(const char* name)
            {
                char buf[16] = {};
                const DWORD n = GetEnvironmentVariableA(name, buf, static_cast<DWORD>(sizeof(buf)));
                return n > 0 && buf[0] != '0';
            }

            bool IsKillSwitchActive() { return IsEnvSet(kDisableSwitch); }

            bool CallerIsMpBuilder(uintptr_t retAddr) noexcept
            {
                for (const auto& range : g_MpBuilderRanges)
                {
                    if (retAddr >= range[0] && retAddr < range[1])
                        return true;
                }
                return false;
            }

            fs::path GetGameDirectory()
            {
                wchar_t exePath[MAX_PATH] = {};
                const DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
                if (len == 0 || len >= MAX_PATH)
                    return {};
                return fs::path(exePath).parent_path();
            }

            bool LooksLikeCrDirectory(const fs::path& dir)
            {
                std::error_code ec;
                if (!fs::is_directory(dir, ec) || ec)
                    return false;
                if (fs::is_regular_file(dir / L"crcampgn.ini", ec) && !ec)
                    return true;
                ec.clear();
                if (fs::is_regular_file(dir / L"abbarr.mesh", ec) && !ec)
                    return true;
                return false;
            }

            fs::file_time_type GetCrStampTime(const fs::path& dir, bool& ok)
            {
                ok = false;
                std::error_code ec;
                auto t = fs::last_write_time(dir / L"OpenShimManifest.lua", ec);
                if (!ec)
                {
                    ok = true;
                    return t;
                }
                ec.clear();
                t = fs::last_write_time(dir / L"crcampgn.ini", ec);
                if (!ec)
                {
                    ok = true;
                    return t;
                }
                return {};
            }

            std::string DiscoverCrRootNarrow()
            {
                const fs::path gameDir = GetGameDirectory();
                if (gameDir.empty())
                    return {};

                fs::path bestDir;
                fs::file_time_type bestTime = {};
                bool haveBestTime = false;

                for (const auto& candidate : Assets::GetContentRootCandidates(gameDir))
                {
                    if (_wcsicmp(candidate.filename().c_str(), kCrWorkshopIdW) != 0)
                        continue;
                    if (!LooksLikeCrDirectory(candidate))
                        continue;

                    bool hasTime = false;
                    const auto stamp = GetCrStampTime(candidate, hasTime);
                    if (bestDir.empty() || (hasTime && (!haveBestTime || stamp > bestTime)))
                    {
                        bestDir = candidate;
                        bestTime = stamp;
                        haveBestTime = hasTime;
                    }
                }

                if (bestDir.empty())
                    return {};

                try
                {
                    std::string narrow = bestDir.make_preferred().string();
                    if (narrow.size() >= kEnginePathLimit)
                    {
                        LogShimA(LogLevel::Warn, kComponent,
                                 "CR path exceeds engine 255-byte limit (%u chars): %s",
                                 static_cast<unsigned>(narrow.size()), narrow.c_str());
                        return {};
                    }
                    return narrow;
                }
                catch (...)
                {
                    return {};
                }
            }

            bool ShouldInjectNow(bool isMpBuild)
            {
                const bool mpGateLift = isMpBuild ? OsVersionHandshake::MpGateLiftActive() : false;
                return GlobalCrAssetsPolicy::ShouldInjectForBuild(
                    g_Enabled, !g_CrRootNarrow.empty(), isMpBuild, mpGateLift);
            }

            bool ShouldInjectSkirmishNow(bool isMpBuild)
            {
                return GlobalCrAssetsPolicy::ShouldInjectSkirmishScripts(
                    g_SkirmishScripts, !g_CrRootNarrow.empty(), isMpBuild);
            }

            void __fastcall Detour_Ogre76ArchiveClearOverlays(void* archiveThis, void* /*edx*/)
            {
                const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
                const bool isMp = CallerIsMpBuilder(retAddr);
                g_LastBuildWasMp = isMp;

                g_OrigClearOverlays(archiveThis);

                if (g_InClearHook || !g_AddOverlay)
                    return;

                if (!ShouldInjectNow(isMp))
                    return;

                g_InClearHook = true;
                const Msvc120StdString pathView = MakeMsvc120StringView(g_CrRootNarrow);
                g_AddOverlay(archiveThis, GlobalCrAssetsPolicy::kOverlayPriority, &pathView);
                g_InClearHook = false;

                LogShimA(LogLevel::Info, kComponent,
                         "Mounted CR Ogre overlay (priority=%d, mp=%d): %s",
                         GlobalCrAssetsPolicy::kOverlayPriority, isMp ? 1 : 0, g_CrRootNarrow.c_str());
            }

            // A VFS record holds only a name and a source index, and the file
            // opens as <source folder>\<name>, so CR's multst01.lua cannot be
            // served under another name. This copies it to
            // openshim\_generated\skirmish\<mapLua> and returns that folder
            // (empty on failure).
            std::string WriteSkirmishStub(const std::string& mapLua)
            {
                try
                {
                    const fs::path dir = GetGameDirectory() / L"openshim" / L"_generated" / L"skirmish";
                    std::error_code ec;
                    fs::create_directories(dir, ec);
                    fs::copy_file(fs::path(g_CrRootNarrow) / L"multst01.lua", dir / mapLua,
                                  fs::copy_options::overwrite_existing, ec);
                    if (ec)
                    {
                        LogShimA(LogLevel::Warn, kComponent, "skirmish stub %s not written: %s", mapLua.c_str(),
                                 ec.message().c_str());
                        return {};
                    }
                    std::string narrow = dir.string();
                    return narrow.size() < kEnginePathLimit ? narrow : std::string();
                }
                catch (...)
                {
                    return {};
                }
            }

            // The skirmish build plans ship inside this DLL (skirmish_aip.rc).
            // Written once per process to openshim\_generated\skirmish_aip,
            // a folder of their own so nothing else there is ever served.
            // Set only inside the call_once below, so readers that passed it see it complete.
            std::string g_AipDirNarrow;
            std::once_flag g_AipsOnce;

            // A second client on the same install may be reading these: leave
            // a file that already holds the same bytes untouched.
            bool AipFileMatches(const fs::path& file, const void* data, DWORD size)
            {
                std::ifstream in(file, std::ios::binary);
                if (!in)
                    return false;
                std::string existing((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                return existing.size() == size && std::memcmp(existing.data(), data, size) == 0;
            }

            bool WriteSkirmishAipsOnce()
            {
                HMODULE module = nullptr;
                if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                        reinterpret_cast<LPCSTR>(&g_AipDirNarrow), &module))
                    return false;
                try
                {
                    const fs::path dir = GetGameDirectory() / L"openshim" / L"_generated" / L"skirmish_aip";
                    std::error_code ec;
                    fs::create_directories(dir, ec);
                    for (const SkirmishAipResource& aip : kSkirmishAipResources)
                    {
                        HRSRC res = FindResourceA(module, MAKEINTRESOURCEA(aip.id), RT_RCDATA);
                        HGLOBAL loaded = res ? LoadResource(module, res) : nullptr;
                        const void* data = loaded ? LockResource(loaded) : nullptr;
                        const DWORD size = res ? SizeofResource(module, res) : 0;
                        if (data && size && AipFileMatches(dir / aip.name, data, size))
                            continue;
                        std::ofstream out(dir / aip.name, std::ios::binary | std::ios::trunc);
                        if (!data || size == 0 || !out.write(static_cast<const char*>(data), size))
                        {
                            LogShimA(LogLevel::Warn, kComponent, "skirmish plan %s not written", aip.name);
                            return false;
                        }
                    }
                    // Placeholder debriefs, rewritten by Skirmish at the end of
                    // a game. Only created when missing: the VFS index needs the
                    // names, and another client may be mid-read.
                    for (const char* des : { "skirmw.des", "skirml.des" })
                    {
                        if (fs::exists(dir / des, ec))
                            continue;
                        std::ofstream out(dir / des, std::ios::binary | std::ios::trunc);
                        out << (des[6] == 'w' ? "Skirmish won.\r\n" : "Skirmish lost.\r\n");
                    }
                    const std::string narrow = dir.string();
                    if (narrow.size() >= kEnginePathLimit)
                        return false;
                    g_AipDirNarrow = narrow;
                    LogShimA(LogLevel::Info, kComponent, "skirmish plans written to %s", narrow.c_str());
                    return true;
                }
                catch (...)
                {
                    return false;
                }
            }

            bool WriteSkirmishAips()
            {
                std::call_once(g_AipsOnce, [] { WriteSkirmishAipsOnce(); });
                return !g_AipDirNarrow.empty();
            }

            // Snapshot of the registered source list (slot i = source i + 1).
            // Bounded: count capped at 0x800, each slot at 256 bytes.
            std::vector<std::string> SnapshotSources()
            {
                std::vector<std::string> out;
                if (!g_ExtraSourcePaths || !g_ExtraSourceCountPtr)
                    return out;
                const int count = *g_ExtraSourceCountPtr;
                if (count <= 0 || count > 0x800)
                    return out;
                out.reserve(static_cast<size_t>(count));
                for (int i = 0; i < count; ++i)
                {
                    const char* slot = g_ExtraSourcePaths + static_cast<size_t>(i) * 0x100;
                    out.emplace_back(slot, strnlen(slot, 0x100));
                }
                return out;
            }

            int __cdecl Detour_VfsRebuildIndex()
            {
                // Skirmish build plans: single-player loads only, CR or not.
                if (g_SkirmishScripts && !g_LastBuildWasMp && g_RegisterSource && WriteSkirmishAips())
                {
                    SetSuppressModSubfolderExpansion(true);
                    g_RegisterSource(g_AipDirNarrow.c_str());
                    SetSuppressModSubfolderExpansion(false);
                }

                g_InjectedCrSourceIndex = -1;
                g_StubSourceIndex = -1;
                g_MapLua.clear();
                g_FilterAssets = ShouldInjectNow(g_LastBuildWasMp);
                g_FilterSkirmish = ShouldInjectSkirmishNow(g_LastBuildWasMp);

                if (g_RegisterSource && g_ExtraSourceCountPtr && (g_FilterAssets || g_FilterSkirmish))
                {
                    SetSuppressModSubfolderExpansion(true);
                    const unsigned char added = g_RegisterSource(g_CrRootNarrow.c_str());
                    SetSuppressModSubfolderExpansion(false);

                    if (added != 0)
                    {
                        // Source 0 is addon\; registered mod sources occupy 1..*g_ExtraSourceCountPtr.
                        const int count = *g_ExtraSourceCountPtr;
                        if (count > 0 && count <= 0x800)
                        {
                            g_InjectedCrSourceIndex = count;
                            g_InjectedListFp = GlobalCrAssetsPolicy::FingerprintSources(SnapshotSources());
                        }
                    }
                    else
                    {
                        // Deferred rebuilds re-run this detour without the stock
                        // clear: CR may be our own earlier injection (#1611).
                        const int own = GlobalCrAssetsPolicy::ResolveOwnInjectedCrIndex(
                            SnapshotSources(), g_CrRootNarrow, g_InjectedListFp);
                        if (own > 0)
                        {
                            g_InjectedCrSourceIndex = own;
                            if (own != g_LastOwnInjectionLogged)
                            {
                                g_LastOwnInjectionLogged = own;
                                LogShimA(LogLevel::Info, kComponent,
                                         "CR source %d is OpenShim's earlier injection (list unchanged): filtering", own);
                            }
                        }
                        else
                        {
                            LogShimA(LogLevel::Info, kComponent,
                                     "CR already registered in VFS (running unfiltered for CR content)");
                        }
                    }
                }

                // A workshop/addon strategy map launched from the Skirmish
                // screen: its own <stem>.lua never runs (every copy is dropped
                // in the scan); CR's skirmish stub is served under that name
                // from the stub folder when it can be written and registered.
                if (g_FilterSkirmish && Skirmish::LaunchedMap()[0])
                {
                    g_MapLua = std::string(Skirmish::LaunchedMap()) + ".lua";
                    if (g_MapLua.size() >= sizeof(VfsScanRecord::name))
                        g_MapLua.clear();
                    const std::string stubDir = g_MapLua.empty() ? std::string() : WriteSkirmishStub(g_MapLua);
                    if (!stubDir.empty() && g_RegisterSource && g_ExtraSourceCountPtr)
                    {
                        SetSuppressModSubfolderExpansion(true);
                        const unsigned char added = g_RegisterSource(stubDir.c_str());
                        SetSuppressModSubfolderExpansion(false);
                        const int count = *g_ExtraSourceCountPtr;
                        if (added != 0 && count > 0 && count <= 0x800)
                            g_StubSourceIndex = count;
                    }
                }

                const int result = g_OrigVfsRebuild();
                g_InjectedCrSourceIndex = -1;
                g_StubSourceIndex = -1;
                g_MapLua.clear();
                return result;
            }

            void* __cdecl Detour_VfsScanSources(size_t* outCount)
            {
                void* raw = g_OrigVfsScan(outCount);
                const int crSrc = g_InjectedCrSourceIndex;
                const int stubSrc = g_StubSourceIndex;
                const std::string& mapLua = g_MapLua;
                if (!raw || !outCount || *outCount == 0 || (crSrc <= 0 && mapLua.empty()))
                    return raw;

                auto* records = static_cast<VfsScanRecord*>(raw);
                const size_t total = *outCount;
                size_t kept = 0;
                size_t crKept = 0;
                size_t crDropped = 0;

                const auto nameIs = [](const VfsScanRecord& r, const std::string& want) {
                    const size_t len = strnlen(r.name, sizeof(r.name));
                    return len == want.size() && _strnicmp(r.name, want.c_str(), len) == 0;
                };
                unsigned mapLuaDropped = 0;
                bool mapLuaServed = false;

                for (size_t i = 0; i < total; ++i)
                {
                    const int src = records[i].sourceIndex;
                    if (stubSrc > 0 && src == stubSrc)
                    {
                        // The stub folder serves only this map's stub.
                        if (!nameIs(records[i], mapLua))
                            continue;
                        mapLuaServed = true;
                    }
                    else if (!mapLua.empty() && nameIs(records[i], mapLua))
                    {
                        // Never the map's own script, from any source.
                        ++mapLuaDropped;
                        continue;
                    }
                    else if (crSrc > 0 && src == crSrc)
                    {
                        const std::string_view key(records[i].name, sizeof(records[i].name));
                        const bool allowed =
                            (g_FilterAssets && GlobalCrAssetsPolicy::IsAllowedVfsFilename(key)) ||
                            (g_FilterSkirmish && GlobalCrAssetsPolicy::IsSkirmishScriptVfsFilename(key));
                        if (!allowed)
                        {
                            ++crDropped;
                            continue;
                        }
                        ++crKept;
                    }
                    if (kept != i)
                        records[kept] = records[i];
                    ++kept;
                }

                *outCount = kept;
                if (!mapLua.empty())
                    LogShimA(LogLevel::Info, kComponent,
                             "skirmish map %s: dropped %u own copy(ies), CR stub %s",
                             mapLua.c_str(), mapLuaDropped, mapLuaServed ? "served" : "MISSING (no script runs)");
                if (crSrc > 0)
                    LogShimA(LogLevel::Info, kComponent,
                             "VFS filter (source=%d, assets=%d, skirmish=%d): kept %u CR file(s), dropped %u",
                             crSrc, g_FilterAssets ? 1 : 0, g_FilterSkirmish ? 1 : 0, static_cast<unsigned>(crKept), static_cast<unsigned>(crDropped));
                return raw;
            }

            bool InstallHooks()
            {
                if (g_HooksInstalled)
                    return true;
                // The MP-builder ranges keep CR assets out of MP; without them, stand down.
                if (!BindMpBuilderRanges("Global CR assets"))
                    return false;

                const uintptr_t clearAddr = HookEngine::ResolveNamedAddress("Ogre76ArchiveClearOverlays");
                const uintptr_t addAddr = HookEngine::ResolveNamedAddress("Ogre76ArchiveAddOverlay");
                const uintptr_t rebuildAddr = HookEngine::ResolveNamedAddress("VfsRebuildIndex");
                const uintptr_t scanAddr = HookEngine::ResolveNamedAddress("VfsScanSources");
                const uintptr_t countAddr = HookEngine::ResolveNamedAddress("VfsExtraSourceCount");
                const uintptr_t registerAddr = HookEngine::EngineAddress("ModSourceRegister");

                if (!clearAddr || !addAddr || !rebuildAddr || !scanAddr || !countAddr || !registerAddr)
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "One or more addresses failed to resolve (clear=0x%08X add=0x%08X rebuild=0x%08X scan=0x%08X count=0x%08X reg=0x%08X); standing down",
                             static_cast<uint32_t>(clearAddr),
                             static_cast<uint32_t>(addAddr),
                             static_cast<uint32_t>(rebuildAddr),
                             static_cast<uint32_t>(scanAddr),
                             static_cast<uint32_t>(countAddr),
                             static_cast<uint32_t>(registerAddr));
                    return false;
                }

                if (!ExpectedBytesMatchAt(clearAddr, kClearOverlaysStock, sizeof(kClearOverlaysStock)) ||
                    !ExpectedBytesMatchAt(rebuildAddr, kVfsRebuildStock, sizeof(kVfsRebuildStock)) ||
                    !ExpectedBytesMatchAt(scanAddr, kVfsScanStock, sizeof(kVfsScanStock), kVfsScanSkip))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "Prologue byte verification failed; standing down");
                    return false;
                }

                g_AddOverlay = reinterpret_cast<FnAddOverlay>(addAddr);
                g_RegisterSource = reinterpret_cast<FnModSourceRegister>(registerAddr);
                g_ExtraSourceCountPtr = reinterpret_cast<const int*>(countAddr);
                g_ExtraSourcePaths = reinterpret_cast<const char*>(
                    static_cast<uintptr_t>(HookEngine::ResolveNamedAddress("VfsExtraSourcePaths")));

                if (!InstallInlineDetour32(
                        g_ClearOverlaysDetour, clearAddr,
                        reinterpret_cast<void*>(&Detour_Ogre76ArchiveClearOverlays),
                        kClearOverlaysPatchLen, kClearOverlaysStock, sizeof(kClearOverlaysStock),
                        PublishTrampolineSlot(g_OrigClearOverlays)))
                {
                    LogShimA(LogLevel::Warn, kComponent, "Failed to detour Ogre76ArchiveClearOverlays");
                    return false;
                }

                if (!InstallInlineDetour32(
                        g_VfsRebuildDetour, rebuildAddr,
                        reinterpret_cast<void*>(&Detour_VfsRebuildIndex),
                        kVfsRebuildPatchLen, kVfsRebuildStock, sizeof(kVfsRebuildStock),
                        PublishTrampolineSlot(g_OrigVfsRebuild)))
                {
                    LogShimA(LogLevel::Warn, kComponent, "Failed to detour VfsRebuildIndex");
                    return false;
                }

                if (!InstallInlineDetour32(
                        g_VfsScanDetour, scanAddr,
                        reinterpret_cast<void*>(&Detour_VfsScanSources),
                        kVfsScanPatchLen, kVfsScanStock, sizeof(kVfsScanStock),
                        PublishTrampolineSlot(g_OrigVfsScan), kVfsScanSkip))
                {
                    LogShimA(LogLevel::Warn, kComponent, "Failed to detour VfsScanSources");
                    return false;
                }

                g_HooksInstalled = true;
                LogShimA(LogLevel::Info, kComponent,
                         "Hooks installed (clear=0x%08X add=0x%08X rebuild=0x%08X scan=0x%08X)",
                         static_cast<uint32_t>(clearAddr),
                         static_cast<uint32_t>(addAddr),
                         static_cast<uint32_t>(rebuildAddr),
                         static_cast<uint32_t>(scanAddr));
                return true;
            }
        }

        void InitializeGlobalCrAssetsConfig()
        {
            if (g_ConfigInitialized)
                return;
            g_ConfigInitialized = true;

            // The kill switch turns off the asset channel only; skirmish
            // scripts have their own (OPENSHIM_DISABLE_SKIRMISH).
            const bool killed = IsKillSwitchActive();
            if (killed)
                LogShimA(LogLevel::Info, kComponent, "Assets disabled by %s", kDisableSwitch);

            bool cfg = false;
            const bool on = !killed && TryGetUserConfigBool("Mods", "GlobalCrAssets", cfg) && cfg;
            g_Enabled = on;

            // Skirmish defaults on (it acts only on offline multst loads);
            // [Skirmish] Enabled = 0 or its kill switch turns the scripts off.
            bool skirmishCfg = true;
            const bool skirmish = (!TryGetUserConfigBool("Skirmish", "Enabled", skirmishCfg) || skirmishCfg) &&
                                  !IsEnvSet("OPENSHIM_DISABLE_SKIRMISH");
            g_SkirmishScripts = skirmish;

            if (on || skirmish)
            {
                if (g_CrRootNarrow.empty())
                    g_CrRootNarrow = DiscoverCrRootNarrow();

                if (g_CrRootNarrow.empty())
                {
                    if (on)
                        LogShimA(LogLevel::Warn, kComponent,
                                 "GlobalCrAssets=on, but Campaign Reimagined (3686673790) was not found");
                    else
                        LogShimA(LogLevel::Info, kComponent,
                                 "Skirmish: Campaign Reimagined not found; native AI only (no aiCore)");
                    // Skirmish still needs the VFS hook for its build plans;
                    // every CR channel stands down without a CR root.
                    if (!skirmish)
                        return;
                }

                InstallHooks();
            }

            LogShimA(LogLevel::Info, kComponent,
                     "GlobalCrAssets=%s, skirmish scripts=%s (root=%s, hooked=%s)",
                     on ? "on" : "off", skirmish ? "on" : "off",
                     g_CrRootNarrow.empty() ? "<none>" : g_CrRootNarrow.c_str(),
                     g_HooksInstalled ? "yes" : "no");
        }

        void ReloadGlobalCrAssetsConfig()
        {
            g_ConfigInitialized = false;
            InitializeGlobalCrAssetsConfig();
        }

        bool IsGlobalCrAssetsEnabled()
        {
            return g_Enabled && g_HooksInstalled && !g_CrRootNarrow.empty();
        }

        bool AreSkirmishScriptsServed()
        {
            return g_SkirmishScripts && g_HooksInstalled && !g_CrRootNarrow.empty();
        }

        bool IsSkirmishStrategyServed()
        {
            if (!AreSkirmishScriptsServed())
                return false;
            // CR does not change under a running game: read the file once.
            static const bool s_Known = [] {
                std::ifstream in(std::filesystem::path(g_CrRootNarrow) / "CRSkirmish.lua", std::ios::binary);
                const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                return text.find("strategy = true") != std::string::npos;
            }();
            return s_Known;
        }

        bool AreSkirmishAipsServed()
        {
            return g_SkirmishScripts && g_HooksInstalled && WriteSkirmishAips();
        }

        std::string SkirmishServedDirNarrow()
        {
            return AreSkirmishAipsServed() ? g_AipDirNarrow : std::string();
        }
    }
}
