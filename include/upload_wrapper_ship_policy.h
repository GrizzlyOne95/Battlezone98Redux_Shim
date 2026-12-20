#pragma once

// Decides whether this build hands its copy of the Linux log-upload wrapper
// (upload/openshim_wrap.sh) to the wrapper that launched the game. Portable
// and Windows-free so tests/upload_wrapper_ship_policy_tests.cpp can run it.
//
// The wrapper is opt-in test-crew tooling that lives outside the game folder,
// and until #1647 only the installer ever replaced it. A wrapper from
// 2026-12-20 on launches the game with OPENSHIM_UPLOAD_WRAPPER_VERSION set to
// its own version. When the copy embedded in this build is newer (a later
// date, or the same date under another name), the plugin writes it to
// openshim\tools\upload\ and the wrapper replaces itself from there once the
// game exits. No variable means no wrapper, or one too old to
// refresh itself: nothing is written for either.

#include <cstdint>
#include <string>
#include <string_view>

namespace BZROpenShim::UploadWrapperShip
{
    constexpr char kLaunchedVersionEnv[] = "OPENSHIM_UPLOAD_WRAPPER_VERSION";
    // Relative to the game folder. Keep in step with refresh_self_from_game
    // in upload/openshim_wrap.sh.
    constexpr wchar_t kShippedRelativePath[] = L"openshim\\tools\\upload\\openshim_wrap.sh";

    // The YYYYMMDD of "OpenShim-upload-YYYYMMDD" or "OpenShim-upload-YYYYMMDD-tag"
    // as a number; 0 for anything else. The same rule as wrapper_version_date
    // in the wrapper.
    inline uint32_t VersionDate(std::string_view version)
    {
        constexpr std::string_view prefix = "OpenShim-upload-";
        if (version.size() < prefix.size() + 8 || version.substr(0, prefix.size()) != prefix)
            return 0;
        uint32_t date = 0;
        for (size_t index = 0; index < 8; ++index)
        {
            const char ch = version[prefix.size() + index];
            if (ch < '0' || ch > '9')
                return 0;
            date = date * 10 + static_cast<uint32_t>(ch - '0');
        }
        const std::string_view rest = version.substr(prefix.size() + 8);
        if (rest.empty())
            return date;
        if (rest[0] != '-')
            return 0;
        for (const char ch : rest.substr(1))
        {
            const bool allowed = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-';
            if (!allowed)
                return 0;
        }
        return date;
    }

    // The value of the script's own WRAPPER_VERSION="..." line (the whole
    // line, as the wrapper's sed reads it); empty when there is none.
    inline std::string VersionOfScript(std::string_view script)
    {
        constexpr std::string_view key = "WRAPPER_VERSION=\"";
        size_t lineStart = 0;
        while (lineStart < script.size())
        {
            size_t lineEnd = script.find('\n', lineStart);
            if (lineEnd == std::string_view::npos)
                lineEnd = script.size();
            const std::string_view line = script.substr(lineStart, lineEnd - lineStart);
            if (line.size() > key.size() && line.substr(0, key.size()) == key && line.back() == '"')
                return std::string(line.substr(key.size(), line.size() - key.size() - 1));
            lineStart = lineEnd + 1;
        }
        return std::string();
    }

    // A script that would break the launch if it replaced the installed
    // wrapper: not the bash wrapper at all, or carrying CR line endings (a
    // checkout that ignored .gitattributes).
    inline bool LooksLikeWrapper(std::string_view script)
    {
        constexpr std::string_view shebang = "#!/usr/bin/env bash\n";
        return script.size() > shebang.size() && script.substr(0, shebang.size()) == shebang &&
            script.find('\r') == std::string_view::npos && script.find('\0') == std::string_view::npos;
    }

    enum class Decision
    {
        NotWrapped,  // no usable version from the launcher: nothing to do
        BadEmbedded, // this build's copy is unusable: say so, write nothing
        Current,     // the launching wrapper is as new as this build's copy
        Ship,        // this build's copy is newer: write it for the wrapper
    };

    // Ship on a later date, or on the same date under another version name
    // (two versions cut on one day; this build's is taken as the later). A
    // wrapper with a later date than this build's copy is never replaced.
    // The same rule as refresh_self_from_game in the wrapper; the two must
    // agree or the plugin writes a copy the wrapper then ignores.

    inline Decision Decide(std::string_view launchedVersion, std::string_view embeddedScript)
    {
        const uint32_t launched = VersionDate(launchedVersion);
        if (launched == 0)
            return Decision::NotWrapped;
        const std::string embeddedVersion = VersionOfScript(embeddedScript);
        const uint32_t embedded = VersionDate(embeddedVersion);
        if (embedded == 0 || !LooksLikeWrapper(embeddedScript))
            return Decision::BadEmbedded;
        if (embedded > launched)
            return Decision::Ship;
        return embedded == launched && launchedVersion != embeddedVersion ? Decision::Ship : Decision::Current;
    }
}
