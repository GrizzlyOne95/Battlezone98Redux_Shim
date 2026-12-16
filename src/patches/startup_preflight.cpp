// startup_preflight.cpp
// BZR Open Shim - startup diagnostics and Ogre config pre-flight (#1079).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#include "startup_preflight.h"

#include "bzr_hooks_internal.h"
#include "shim_log.h"
#include "startup_preflight_policy.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <TlHelp32.h>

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
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
            if (snap == INVALID_HANDLE_VALUE)
                return;

            MODULEENTRY32 me{};
            me.dwSize = sizeof(me);
            std::string detected;
            uint32_t count = 0;

            if (Module32First(snap, &me))
            {
                do
                {
                    // MODULEENTRY32::szModule is TCHAR; convert safely if UNICODE.
#ifdef UNICODE
                    char nameBuf[MAX_MODULE_NAME32 + 1] = {};
                    WideCharToMultiByte(CP_UTF8, 0, me.szModule, -1, nameBuf, sizeof(nameBuf), nullptr, nullptr);
                    const char* fileName = nameBuf;
#else
                    const char* fileName = me.szModule;
#endif
                    if (const char* label = StartupPreflight::ClassifyOverlayModule(fileName))
                    {
                        if (count > 0)
                            detected += ", ";
                        detected += fileName;
                        detected += " (";
                        detected += label;
                        detected += ")";
                        ++count;
                    }
                } while (Module32Next(snap, &me));
            }
            CloseHandle(snap);

            if (count > 0)
            {
                LogShimA(LogLevel::Info, kComponent,
                         "[Preflight] Detected %u graphics overlay injector(s): %s",
                         count, detected.c_str());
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
                return;
            }

            // Ogre.cfg exists and is provably malformed/corrupt: back it up and
            // write a clean windowed baseline so Ogre does not abort silently.
            const auto bakPath = gameDir / L"Ogre.cfg.bak";
            CopyFileW(cfgPath.c_str(), bakPath.c_str(), FALSE);

            uint32_t w = 1280u;
            uint32_t h = 720u;
            const int deskW = GetSystemMetrics(SM_CXSCREEN);
            const int deskH = GetSystemMetrics(SM_CYSCREEN);
            if (deskW >= 640 && deskH >= 480)
            {
                w = static_cast<uint32_t>(deskW);
                h = static_cast<uint32_t>(deskH);
            }

            const char* fallbackSystem = PickAvailableRenderSystem(gameDir);
            const std::string baseline = StartupPreflight::BuildSafeBaselineOgreCfg(fallbackSystem, w, h);

            std::ofstream out(cfgPath, std::ios::binary | std::ios::trunc);
            if (out)
            {
                out.write(baseline.data(), static_cast<std::streamsize>(baseline.size()));
                out.flush();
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
