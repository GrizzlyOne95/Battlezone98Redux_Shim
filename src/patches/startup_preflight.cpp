// startup_preflight.cpp
// BZR Open Shim - startup diagnostics and Ogre config pre-flight (#1079).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#include "startup_preflight.h"

#include "bzr_hooks_internal.h"
#include "crash_logger.h"
#include "shim_log.h"
#include "startup_preflight_policy.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <TlHelp32.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "preflight";
        constexpr size_t kMaxOgreCfgBytes = 64u * 1024u;

        SRWLOCK g_OverlaySnapshotLock = SRWLOCK_INIT;
        std::vector<StartupPreflight::OverlaySnapshotEntry> g_LastOverlaySnapshot;
        std::atomic<bool> g_LateOverlayScanDone{ false };

        bool SnapshotLoadedModuleNames(std::vector<std::string>& outNames)
        {
            outNames.clear();
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
            if (snap == INVALID_HANDLE_VALUE)
                return false;

            MODULEENTRY32 me{};
            me.dwSize = sizeof(me);
            if (Module32First(snap, &me))
            {
                do
                {
#ifdef UNICODE
                    char nameBuf[MAX_MODULE_NAME32 + 1] = {};
                    WideCharToMultiByte(CP_UTF8, 0, me.szModule, -1, nameBuf, sizeof(nameBuf), nullptr, nullptr);
                    outNames.emplace_back(nameBuf);
#else
                    outNames.emplace_back(me.szModule);
#endif
                } while (Module32Next(snap, &me));
            }
            CloseHandle(snap);
            return true;
        }

        SRWLOCK g_CompatNoticeLock = SRWLOCK_INIT;
        std::string g_CompatFlaggedTokens;
        std::string g_CompatWarningLine;

        std::filesystem::path GetGameDirectory()
        {
            wchar_t exePath[MAX_PATH] = {};
            const DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
            if (len == 0 || len >= MAX_PATH)
                return {};
            return std::filesystem::path(exePath).parent_path();
        }

        void CheckCompatLayer()
        {
            char buf[512] = {};
            const DWORD len = GetEnvironmentVariableA("__COMPAT_LAYER", buf, static_cast<DWORD>(sizeof(buf)));
            if (len == 0 || len >= sizeof(buf))
                return;

            const std::string_view raw(buf, len);
            const auto legacy = StartupPreflight::FindLegacyCompatLayerTokens(raw);
            if (legacy.empty())
                return;

            const std::string joined = StartupPreflight::JoinCompatLayerTokens(legacy);
            const std::string warningLine = StartupPreflight::FormatCompatLayerWarningLine(legacy);
            {
                AcquireSRWLockExclusive(&g_CompatNoticeLock);
                g_CompatFlaggedTokens = joined;
                g_CompatWarningLine = warningLine;
                ReleaseSRWLockExclusive(&g_CompatNoticeLock);
            }
            LogShimA(LogLevel::Warn, kComponent,
                     "[Preflight] Legacy Windows compatibility shim detected (__COMPAT_LAYER=\"%s\"; "
                     "flagged: %s). Compatibility modes such as Win98/WinXP break Redux memory, file I/O, "
                     "and networking; disable Compatibility Mode on battlezone98redux.exe.",
                     buf, joined.c_str());
        }

        void CheckLoadedOverlays()
        {
            std::vector<std::string> moduleNames;
            if (!SnapshotLoadedModuleNames(moduleNames))
                return;

            auto entries = StartupPreflight::CollectOverlayEntries(moduleNames);
            const std::string summary = StartupPreflight::FormatOverlaySummary(entries);
            SetCrashLogOverlaySummary(summary.c_str());

            {
                AcquireSRWLockExclusive(&g_OverlaySnapshotLock);
                g_LastOverlaySnapshot = std::move(entries);
                ReleaseSRWLockExclusive(&g_OverlaySnapshotLock);
            }

            if (!summary.empty())
            {
                AcquireSRWLockShared(&g_OverlaySnapshotLock);
                const uint32_t count = static_cast<uint32_t>(g_LastOverlaySnapshot.size());
                ReleaseSRWLockShared(&g_OverlaySnapshotLock);
                LogShimA(LogLevel::Info, kComponent,
                         "[Preflight] Detected %u graphics overlay injector(s): %s",
                         count, summary.c_str());
            }
        }

        bool FileExistsRegular(const std::filesystem::path& path)
        {
            std::error_code ec;
            return std::filesystem::is_regular_file(path, ec);
        }

        const char* PickAvailableRenderSystem(const std::filesystem::path& gameDir)
        {
            if (FileExistsRegular(gameDir / L"RenderSystem_Direct3D11.dll"))
                return "Direct3D11 Rendering Subsystem";
            if (FileExistsRegular(gameDir / L"RenderSystem_Direct3D9.dll"))
                return "Direct3D9 Rendering Subsystem";
            if (FileExistsRegular(gameDir / L"RenderSystem_GL.dll"))
                return "OpenGL Rendering Subsystem";
            return "Direct3D9 Rendering Subsystem";
        }

        std::vector<StartupPreflight::DisplayModeSize> EnumerateAttachedDisplayModes()
        {
            std::vector<StartupPreflight::DisplayModeSize> modes;
            auto addModesForDevice = [&](const wchar_t* deviceName) {
                DEVMODEW dm = {};
                dm.dmSize = sizeof(dm);
                for (DWORD modeIdx = 0; EnumDisplaySettingsW(deviceName, modeIdx, &dm); ++modeIdx)
                {
                    if (dm.dmPelsWidth == 0 || dm.dmPelsHeight == 0)
                        continue;
                    const uint32_t w = static_cast<uint32_t>(dm.dmPelsWidth);
                    const uint32_t h = static_cast<uint32_t>(dm.dmPelsHeight);
                    const bool exists = std::any_of(
                        modes.begin(), modes.end(),
                        [&](const StartupPreflight::DisplayModeSize& m) { return m.width == w && m.height == h; });
                    if (!exists)
                        modes.push_back({ w, h });
                }
            };

            DISPLAY_DEVICEW dd = {};
            dd.cb = sizeof(dd);
            for (DWORD devIdx = 0; EnumDisplayDevicesW(nullptr, devIdx, &dd, 0); ++devIdx)
            {
                if ((dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0)
                    addModesForDevice(dd.DeviceName);
                dd = {};
                dd.cb = sizeof(dd);
            }
            if (modes.empty())
                addModesForDevice(nullptr);
            return modes;
        }

        void QueryDesktopFallbackSize(uint32_t& outW, uint32_t& outH)
        {
            outW = 1280u;
            outH = 720u;
            const int deskW = GetSystemMetrics(SM_CXSCREEN);
            const int deskH = GetSystemMetrics(SM_CYSCREEN);
            if (deskW >= 640 && deskH >= 480)
            {
                outW = static_cast<uint32_t>(deskW);
                outH = static_cast<uint32_t>(deskH);
            }
        }

        // Copies Ogre.cfg to Ogre.cfg.bak, then replaces it through a temp file
        // and one MoveFileEx, so a failure or crash leaves the player's file
        // whole. Nothing is written when the backup fails.
        bool BackupAndReplaceOgreCfg(const std::filesystem::path& cfgPath, const std::string& image)
        {
            std::filesystem::path bakPath = cfgPath;
            bakPath += L".bak";
            if (!CopyFileW(cfgPath.c_str(), bakPath.c_str(), FALSE))
                return false;

            std::filesystem::path tmpPath = cfgPath;
            tmpPath += L".preflight." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
            bool written = false;
            {
                std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
                out.write(image.data(), static_cast<std::streamsize>(image.size()));
                out.flush();
                written = out.good();
            }
            if (written && MoveFileExW(tmpPath.c_str(), cfgPath.c_str(), MOVEFILE_REPLACE_EXISTING))
                return true;
            DeleteFileW(tmpPath.c_str());
            return false;
        }

        void CheckOgreDependenciesAndConfig()
        {
            const auto gameDir = GetGameDirectory();
            if (gameDir.empty())
                return;

            if (!FileExistsRegular(gameDir / L"OgreMain.dll"))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[Preflight] OgreMain.dll is missing from the game folder; Ogre initialization will fail.");
            }

            const auto cfgPath = gameDir / L"Ogre.cfg";
            if (!FileExistsRegular(cfgPath))
                return; // First run (handled by stock launcher / startup_backend_seam).

            std::error_code ec;
            const auto fileSize = std::filesystem::file_size(cfgPath, ec);
            if (ec)
                return;

            std::string content;
            if (fileSize <= kMaxOgreCfgBytes)
            {
                std::ifstream in(cfgPath, std::ios::binary);
                if (!in)
                    return;
                std::ostringstream ss;
                ss << in.rdbuf();
                content = ss.str();
            }

            const auto check = (fileSize > kMaxOgreCfgBytes)
                ? StartupPreflight::OgreCfgValidation{ false, "file exceeds 64 KiB", {}, {}, {}, 0, 0 }
                : StartupPreflight::ValidateOgreCfg(content);

            if (check.valid)
            {
                const auto pluginPath = gameDir / check.requiredPluginDll;
                if (!FileExistsRegular(pluginPath))
                {
                    LogShimA(LogLevel::Warn, kComponent,
                             "[Preflight] Ogre.cfg selects '%s' but %s is missing from the game folder "
                             "(check antivirus quarantine or verify game files).",
                             check.renderSystem.c_str(), check.requiredPluginDll.c_str());
                }

                // Catch exclusive fullscreen at a size no attached display offers
                // (#1486): stock D3D9 throws "Can't find requested video mode."
                // and exits silently. Valid fullscreen modes stay untouched.
                if (check.fullScreen && check.width > 0 && check.height > 0)
                {
                    const auto supportedModes = EnumerateAttachedDisplayModes();
                    if (!StartupPreflight::IsDisplayModeSupported(supportedModes, check.width, check.height))
                    {
                        // A remote session reports its own modes; rewriting there
                        // would lose the fullscreen setting used at the desk.
                        if (GetSystemMetrics(SM_REMOTESESSION) != 0)
                        {
                            LogShimA(LogLevel::Warn, kComponent,
                                     "[Preflight] Ogre.cfg requests Full Screen=Yes at %ux%u (%s), which this "
                                     "remote session does not offer; Ogre.cfg left unchanged.",
                                     check.width, check.height, check.renderSystem.c_str());
                            return;
                        }

                        uint32_t w = 1280u;
                        uint32_t h = 720u;
                        QueryDesktopFallbackSize(w, h);
                        const std::string patched = StartupPreflight::RewriteActiveSectionToWindowed(
                            content, check.renderSystem, w, h);

                        if (BackupAndReplaceOgreCfg(cfgPath, patched))
                        {
                            LogShimA(LogLevel::Warn, kComponent,
                                     "[Preflight] Ogre.cfg requests Full Screen=Yes at %ux%u (%s), which is "
                                     "not offered by any attached display; backed up to Ogre.cfg.bak and "
                                     "switched to windowed %ux%u.",
                                     check.width, check.height, check.renderSystem.c_str(), w, h);
                        }
                        else
                        {
                            LogShimA(LogLevel::Warn, kComponent,
                                     "[Preflight] Ogre.cfg requests Full Screen=Yes at %ux%u (%s), which is "
                                     "not offered by any attached display, and Ogre.cfg could not be rewritten.",
                                     check.width, check.height, check.renderSystem.c_str());
                        }
                    }
                }
                return;
            }

            // Ogre.cfg exists and is provably malformed/corrupt: back it up and
            // write a clean windowed baseline so Ogre does not abort silently.
            uint32_t w = 1280u;
            uint32_t h = 720u;
            QueryDesktopFallbackSize(w, h);

            const char* fallbackSystem = PickAvailableRenderSystem(gameDir);
            const std::string baseline = StartupPreflight::BuildSafeBaselineOgreCfg(fallbackSystem, w, h);

            if (BackupAndReplaceOgreCfg(cfgPath, baseline))
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[Preflight] Ogre.cfg was malformed (%s); backed up to Ogre.cfg.bak and wrote "
                         "windowed baseline (%s, %ux%u).",
                         check.reason.c_str(), fallbackSystem, w, h);
            }
            else
            {
                LogShimA(LogLevel::Warn, kComponent,
                         "[Preflight] Ogre.cfg was malformed (%s) and could not be rewritten.",
                         check.reason.c_str());
            }
        }
    } // namespace

    void InitializeStartupPreflight()
    {
        if (EnvFlagEnabled("OPENSHIM_DISABLE_STARTUP_PREFLIGHT"))
        {
            LogShimA(LogLevel::Info, kComponent,
                     "[Preflight] disabled by OPENSHIM_DISABLE_STARTUP_PREFLIGHT=1");
            return;
        }

        CheckCompatLayer();
        CheckLoadedOverlays();
        CheckOgreDependenciesAndConfig();
    }

    void RefreshStartupPreflightOverlaysAfterRendererStart()
    {
        if (EnvFlagEnabled("OPENSHIM_DISABLE_STARTUP_PREFLIGHT"))
            return;
        if (g_LateOverlayScanDone.exchange(true, std::memory_order_acq_rel))
            return;

        std::vector<std::string> moduleNames;
        if (!SnapshotLoadedModuleNames(moduleNames))
            return;

        auto current = StartupPreflight::CollectOverlayEntries(moduleNames);
        std::vector<StartupPreflight::OverlaySnapshotEntry> newlyLoaded;
        {
            AcquireSRWLockExclusive(&g_OverlaySnapshotLock);
            newlyLoaded = StartupPreflight::DiffNewOverlayEntries(g_LastOverlaySnapshot, current);
            g_LastOverlaySnapshot = std::move(current);
            const std::string fullSummary = StartupPreflight::FormatOverlaySummary(g_LastOverlaySnapshot);
            ReleaseSRWLockExclusive(&g_OverlaySnapshotLock);
            SetCrashLogOverlaySummary(fullSummary.c_str());
        }

        if (!newlyLoaded.empty())
        {
            const std::string addedSummary = StartupPreflight::FormatOverlaySummary(newlyLoaded);
            LogShimA(LogLevel::Info, kComponent,
                     "[Preflight] overlay loaded after renderer start: %s",
                     addedSummary.c_str());
        }
    }

    bool GetStartupPreflightCompatLayerNotice(std::string& outTokens, std::string& outWarningLine)
    {
        AcquireSRWLockShared(&g_CompatNoticeLock);
        const bool hasNotice = !g_CompatFlaggedTokens.empty();
        if (hasNotice)
        {
            outTokens = g_CompatFlaggedTokens;
            outWarningLine = g_CompatWarningLine;
        }
        ReleaseSRWLockShared(&g_CompatNoticeLock);
        return hasNotice;
    }
} // namespace BZROpenShim
