// global_cr_assets_policy.h
// BZR Open Shim - pure policy for Global CR Assets (Option B: fixed Ogre +
// VFS model/rig/collision/sound assets everywhere, excluding ODFs, missions,
// scripts, and text).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Engine- and OS-independent so host CTest unit tests exercise the exact same
// rules as the Win32 runtime hooks.

#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <string_view>

namespace BZROpenShim
{
    namespace GlobalCrAssetsPolicy
    {
        // Ogre76Archive overlay priority (FUN_00669800: higher priority wins).
        // Stock BZ_ASSETS is -1; the active mission/campaign folder is 10;
        // enabled Global Mods count down from 100 + n. Priority 1 beats stock
        // while yielding to every active mission or enabled mod.
        constexpr int kOverlayPriority = 1;

        inline bool EndsWithAsciiNoCase(std::string_view text, std::string_view suffix) noexcept
        {
            if (text.size() < suffix.size())
                return false;
            const size_t offset = text.size() - suffix.size();
            for (size_t i = 0; i < suffix.size(); ++i)
            {
                const unsigned char a = static_cast<unsigned char>(text[offset + i]);
                const unsigned char b = static_cast<unsigned char>(suffix[i]);
                if (std::tolower(a) != std::tolower(b))
                    return false;
            }
            return true;
        }

        // Option B VFS allowlist for the injected CR source index.
        // The engine VFS keys every file by its lower-cased filename cut to 16
        // characters (FUN_00827640). Only model/rig/collision geometry and
        // sound/ACT assets are exposed; ODFs, missions (BZN/TRN/HG2/MAT/LGT),
        // Lua scripts, briefing text, and INIs stay isolated to CR.
        inline bool IsAllowedVfsFilename(std::string_view key) noexcept
        {
            // Trim any embedded NULs if a fixed-size 16-byte buffer was passed.
            const size_t nul = key.find('\0');
            if (nul != std::string_view::npos)
                key = key.substr(0, nul);
            if (key.size() < 5)
                return false;

            // Require at least one stem character before the dot.
            const auto matchesExt = [&](std::string_view ext) noexcept
            {
                return key.size() > ext.size() && EndsWithAsciiNoCase(key, ext);
            };

            return matchesExt(".vdf")
                || matchesExt(".sdf")
                || matchesExt(".geo")
                || matchesExt(".wav")
                || matchesExt(".act");
        }

        // Whether to inject CR assets for the current cWorkshop resource build.
        // Single-player / shell / custom-campaign / IA builds follow the user
        // toggle when CR is installed. Multiplayer builds stand down completely
        // unless MpGateLiftActive() is true (host LiftGatesWhenAllOpenShim = 1
        // and all peers on the same OpenShim build).
        inline bool ShouldInjectForBuild(
            bool settingEnabled,
            bool haveCrRoot,
            bool isMpBuild,
            bool mpGateLiftActive) noexcept
        {
            if (!settingEnabled || !haveCrRoot)
                return false;
            if (isMpBuild)
                return mpGateLiftActive;
            return true;
        }

        // Native skirmish (#1227): the Lua that runs aiCore on an offline
        // stock strategy map. Only CR's entry stubs multstNN.lua (the
        // LuaMission script name of each multst map) and crreqfix.lua, which
        // then points require at CR's folder on disk for everything else
        // (aiCore, exu.dll, ...). Any other CR script stays filtered.
        inline bool IsSkirmishScriptVfsFilename(std::string_view key) noexcept
        {
            const size_t nul = key.find('\0');
            if (nul != std::string_view::npos)
                key = key.substr(0, nul);
            const auto eqNoCase = [](std::string_view a, std::string_view b) noexcept
            {
                if (a.size() != b.size())
                    return false;
                for (size_t i = 0; i < a.size(); ++i)
                    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                        return false;
                return true;
            };
            if (eqNoCase(key, "crreqfix.lua"))
                return true;
            // multst + two digits + .lua
            if (key.size() != 12 || !EndsWithAsciiNoCase(key, ".lua") || !eqNoCase(key.substr(0, 6), "multst"))
                return false;
            return std::isdigit(static_cast<unsigned char>(key[6])) && std::isdigit(static_cast<unsigned char>(key[7]));
        }

        // Skirmish scripts are added to single-player builds only: never to a
        // multiplayer build, whatever the MP gate says (a stock MP strategy
        // game must keep its stock mission).
        inline bool ShouldInjectSkirmishScripts(bool skirmishEnabled, bool haveCrRoot, bool isMpBuild) noexcept
        {
            return skirmishEnabled && haveCrRoot && !isMpBuild;
        }

        inline bool EqualsNoCase(std::string_view a, std::string_view b) noexcept
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                    return false;
            return true;
        }

        // Fingerprint of the registered VFS source list: count + case-insensitive
        // FNV-1a over every path (with a separator so boundaries matter).
        struct SourceListFingerprint
        {
            size_t count = 0;
            std::uint64_t hash = 0;
            bool valid = false;
            bool operator==(const SourceListFingerprint& o) const noexcept
            {
                return valid == o.valid && count == o.count && hash == o.hash;
            }
        };

        inline SourceListFingerprint FingerprintSources(const std::vector<std::string>& list)
        {
            SourceListFingerprint fp;
            fp.valid = true;
            fp.count = list.size();
            std::uint64_t h = 1469598103934665603ull;
            for (const std::string& path : list)
            {
                for (char c : path)
                {
                    h ^= static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(c)));
                    h *= 1099511628211ull;
                }
                h ^= 0xFFu;
                h *= 1099511628211ull;
            }
            fp.hash = h;
            return fp;
        }

        // Source index (slot + 1) of `root` in the list, or -1 when absent.
        inline int FindSourceIndex(const std::vector<std::string>& list, std::string_view root)
        {
            for (size_t i = 0; i < list.size(); ++i)
                if (EqualsNoCase(list[i], root))
                    return static_cast<int>(i) + 1;
            return -1;
        }

        // ModSourceRegister(CR) returned false (CR already registered). If the
        // list is exactly the one OpenShim injected CR into, the registration
        // is OpenShim's own earlier injection (a repeat rebuild without the
        // stock clear): return CR's source index so the scan filters it.
        // Otherwise stock registered CR (CR mission / enabled mod): -1.
        inline int ResolveOwnInjectedCrIndex(const std::vector<std::string>& list, std::string_view crRoot,
                                             const SourceListFingerprint& remembered)
        {
            if (!remembered.valid)
                return -1;
            const int idx = FindSourceIndex(list, crRoot);
            if (idx < 0)
                return -1;
            return FingerprintSources(list) == remembered ? idx : -1;
        }
    }
}
