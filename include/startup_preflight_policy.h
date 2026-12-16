// startup_preflight_policy.h
// BZR Open Shim - pure policy helpers for startup pre-flight checks (#1079):
//   1. Legacy __COMPAT_LAYER detection
//   2. Known graphics overlay injector classification
//   3. Ogre.cfg syntax/subsystem validation and safe baseline generation
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Kept free of Windows headers so CTest can exercise every path on any host.

#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace BZROpenShim::StartupPreflight
{
    inline std::string ToLowerAscii(std::string_view s)
    {
        std::string out;
        out.reserve(s.size());
        for (unsigned char c : s)
            out.push_back(static_cast<char>(std::tolower(c)));
        return out;
    }

    inline std::string_view TrimAscii(std::string_view s)
    {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
            s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
            s.remove_suffix(1);
        return s;
    }

    // Returns any legacy Windows compatibility tokens present in __COMPAT_LAYER
    // (e.g. WIN98, WIN95, WINXPSP3) that are known to break heap, file, or
    // networking behavior in Redux. Harmless tokens such as RUNASADMIN or
    // HIGHDPIAWARE are ignored.
    inline std::vector<std::string> FindLegacyCompatLayerTokens(std::string_view rawValue)
    {
        static constexpr std::string_view kLegacyExact[] = {
            "win95",
            "win98",
            "nt4sp5",
            "win2000",
            "winxp",
            "winxpsp2",
            "winxpsp3",
            "vistartm",
            "vistasp1",
            "vistasp2",
            "win7rtm",
            "win8rtm",
            "256color",
            "640x480",
        };

        std::vector<std::string> flagged;
        size_t pos = 0;
        while (pos < rawValue.size())
        {
            while (pos < rawValue.size() && std::isspace(static_cast<unsigned char>(rawValue[pos])))
                ++pos;
            if (pos >= rawValue.size())
                break;
            size_t end = pos;
            while (end < rawValue.size() && !std::isspace(static_cast<unsigned char>(rawValue[end])))
                ++end;
            const std::string_view token = rawValue.substr(pos, end - pos);
            const std::string lower = ToLowerAscii(token);
            for (const std::string_view legacy : kLegacyExact)
            {
                if (lower == legacy)
                {
                    flagged.emplace_back(token);
                    break;
                }
            }
            pos = end;
        }
        return flagged;
    }

    inline std::string JoinCompatLayerTokens(const std::vector<std::string>& flaggedTokens)
    {
        std::string joined;
        for (size_t i = 0; i < flaggedTokens.size(); ++i)
        {
            if (i > 0)
                joined += ", ";
            joined += flaggedTokens[i];
        }
        return joined;
    }

    // Formats the single-line warning used in the Troubleshooting Bundle
    // summary and player-facing diagnostics (#1488). Empty when no legacy
    // tokens were flagged.
    inline std::string FormatCompatLayerWarningLine(const std::vector<std::string>& flaggedTokens)
    {
        const std::string joined = JoinCompatLayerTokens(flaggedTokens);
        if (joined.empty())
            return {};
        return "Windows compatibility mode (" + joined +
               ") is enabled; turn it off in Properties > Compatibility on battlezone98redux.exe.";
    }

    // Identifies known graphics / swap-chain overlay hook DLLs by filename.
    // Returns a human-readable overlay name, or nullptr if unrecognized.
    inline const char* ClassifyOverlayModule(std::string_view fileName)
    {
        // Strip any directory prefix if a full path was passed.
        const size_t slash = fileName.find_last_of("\\/");
        if (slash != std::string_view::npos)
            fileName.remove_prefix(slash + 1);

        const std::string lower = ToLowerAscii(fileName);
        if (lower == "gameoverlayrenderer.dll" || lower == "gameoverlayrenderer64.dll")
            return "Steam Overlay";
        if (lower == "rtsshooks.dll" || lower == "rtsshooks64.dll")
            return "RivaTuner / MSI Afterburner";
        if (lower == "discordhook.dll" || lower == "discordhook64.dll")
            return "Discord Overlay";
        if (lower == "ow-graphics-hook32.dll" || lower == "ow-graphics-hook64.dll")
            return "Overwolf";
        if (lower == "graphics-hook32.dll" || lower == "graphics-hook64.dll")
            return "OBS Game Capture";
        if (lower == "nvspcap.dll" || lower == "nvspcap64.dll" || lower == "nvcamera32.dll")
            return "NVIDIA Overlay";
        if (lower == "specialk32.dll" || lower == "specialk64.dll")
            return "Special K";
        if (lower == "fraps32.dll" || lower == "fraps64.dll")
            return "Fraps";
        return nullptr;
    }

    struct OverlaySnapshotEntry
    {
        std::string lowerFileName;
        std::string formatted; // e.g. "GameOverlayRenderer.dll (Steam Overlay)"
    };

    // Classifies a snapshot of module filenames/paths into unique known overlay
    // entries (case-insensitive deduplication by basename, preserving first-seen
    // order).
    inline std::vector<OverlaySnapshotEntry> CollectOverlayEntries(
        const std::vector<std::string>& moduleNames)
    {
        std::vector<OverlaySnapshotEntry> entries;
        for (const std::string& rawName : moduleNames)
        {
            std::string_view base = rawName;
            const size_t slash = base.find_last_of("\\/");
            if (slash != std::string_view::npos)
                base.remove_prefix(slash + 1);

            const char* label = ClassifyOverlayModule(base);
            if (!label)
                continue;

            const std::string lower = ToLowerAscii(base);
            const bool duplicate = std::any_of(
                entries.begin(), entries.end(),
                [&](const OverlaySnapshotEntry& e) { return e.lowerFileName == lower; });
            if (duplicate)
                continue;

            OverlaySnapshotEntry entry;
            entry.lowerFileName = lower;
            entry.formatted.reserve(base.size() + 3 + std::char_traits<char>::length(label));
            entry.formatted.append(base.data(), base.size());
            entry.formatted += " (";
            entry.formatted += label;
            entry.formatted += ")";
            entries.push_back(std::move(entry));
        }
        return entries;
    }

    // Returns entries present in `current` whose lowercase basename did not
    // appear in `previous`.
    inline std::vector<OverlaySnapshotEntry> DiffNewOverlayEntries(
        const std::vector<OverlaySnapshotEntry>& previous,
        const std::vector<OverlaySnapshotEntry>& current)
    {
        std::vector<OverlaySnapshotEntry> added;
        for (const OverlaySnapshotEntry& cur : current)
        {
            const bool seen = std::any_of(
                previous.begin(), previous.end(),
                [&](const OverlaySnapshotEntry& prev) { return prev.lowerFileName == cur.lowerFileName; });
            if (!seen)
                added.push_back(cur);
        }
        return added;
    }

    // Formats overlay entries as a comma-separated single-line summary.
    // Returns an empty string when `entries` is empty.
    inline std::string FormatOverlaySummary(const std::vector<OverlaySnapshotEntry>& entries)
    {
        std::string out;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            if (i > 0)
                out += ", ";
            out += entries[i].formatted;
        }
        return out;
    }

    inline const char* RenderSystemToPluginDll(std::string_view renderSystem)
    {
        if (renderSystem == "Direct3D9 Rendering Subsystem")
            return "RenderSystem_Direct3D9.dll";
        if (renderSystem == "Direct3D11 Rendering Subsystem")
            return "RenderSystem_Direct3D11.dll";
        if (renderSystem == "OpenGL Rendering Subsystem")
            return "RenderSystem_GL.dll";
        return nullptr;
    }

    // Parses an Ogre Video Mode value such as "1920 x 1080 @ 32-bit colour" or
    // "1600 x  900 @ 32-bit colour" and validates reasonable dimensions.
    inline bool ParseVideoModeDimensions(std::string_view value, uint32_t& outW, uint32_t& outH)
    {
        value = TrimAscii(value);
        auto parseUint = [&](size_t& idx, uint32_t& out) -> bool {
            while (idx < value.size() && std::isspace(static_cast<unsigned char>(value[idx])))
                ++idx;
            if (idx >= value.size() || !std::isdigit(static_cast<unsigned char>(value[idx])))
                return false;
            uint64_t acc = 0;
            while (idx < value.size() && std::isdigit(static_cast<unsigned char>(value[idx])))
            {
                acc = acc * 10u + static_cast<uint64_t>(value[idx] - '0');
                if (acc > 65535u)
                    return false;
                ++idx;
            }
            out = static_cast<uint32_t>(acc);
            return true;
        };

        size_t idx = 0;
        uint32_t w = 0;
        uint32_t h = 0;
        if (!parseUint(idx, w))
            return false;
        while (idx < value.size() && std::isspace(static_cast<unsigned char>(value[idx])))
            ++idx;
        if (idx >= value.size() || (value[idx] != 'x' && value[idx] != 'X'))
            return false;
        ++idx;
        if (!parseUint(idx, h))
            return false;
        if (w < 320u || w > 16384u || h < 200u || h > 16384u)
            return false;

        outW = w;
        outH = h;
        return true;
    }

    struct DisplayModeSize
    {
        uint32_t width = 0;
        uint32_t height = 0;
    };

    // Returns true when (width, height) is offered by the display, or when
    // `supportedModes` is empty (fail-safe: never rewrite if mode enumeration
    // failed, e.g. headless or restricted display driver).
    inline bool IsDisplayModeSupported(
        const std::vector<DisplayModeSize>& supportedModes,
        uint32_t width,
        uint32_t height)
    {
        if (supportedModes.empty())
            return true;
        return std::any_of(
            supportedModes.begin(), supportedModes.end(),
            [&](const DisplayModeSize& m) { return m.width == width && m.height == height; });
    }

    struct OgreCfgValidation
    {
        bool valid = false;
        std::string reason;
        std::string renderSystem;
        std::string requiredPluginDll;
        std::string videoMode;
        uint32_t width = 0;
        uint32_t height = 0;
        bool fullScreen = false;
    };

    inline OgreCfgValidation ValidateOgreCfg(std::string_view content)
    {
        OgreCfgValidation result;
        if (TrimAscii(content).empty())
        {
            result.reason = "file is empty";
            return result;
        }

        // First pass: find top-level "Render System=" line.
        bool foundRenderSystem = false;
        std::string currentSection;
        size_t pos = 0;
        while (pos < content.size())
        {
            size_t eol = content.find('\n', pos);
            if (eol == std::string_view::npos)
                eol = content.size();
            std::string_view line = TrimAscii(content.substr(pos, eol - pos));
            pos = (eol < content.size()) ? eol + 1 : content.size();

            if (line.empty() || line.front() == '#' || line.front() == ';')
                continue;
            if (line.front() == '[' && line.back() == ']')
            {
                currentSection = std::string(TrimAscii(line.substr(1, line.size() - 2)));
                continue;
            }
            const size_t eq = line.find('=');
            if (eq == std::string_view::npos)
                continue;
            const std::string_view key = TrimAscii(line.substr(0, eq));
            const std::string_view val = TrimAscii(line.substr(eq + 1));

            if (currentSection.empty() && key == "Render System")
            {
                foundRenderSystem = true;
                result.renderSystem = std::string(val);
            }
        }

        if (!foundRenderSystem || result.renderSystem.empty())
        {
            result.reason = "missing or empty 'Render System=' line";
            return result;
        }

        const char* pluginDll = RenderSystemToPluginDll(result.renderSystem);
        if (!pluginDll)
        {
            result.reason = "unrecognized Render System '" + result.renderSystem + "'";
            return result;
        }
        result.requiredPluginDll = pluginDll;

        // Second pass: if the active subsystem section defines "Video Mode=",
        // verify it parses cleanly. A minimal Ogre.cfg without a section (such
        // as startup_backend_seam's bootstrap image) is valid.
        currentSection.clear();
        pos = 0;
        while (pos < content.size())
        {
            size_t eol = content.find('\n', pos);
            if (eol == std::string_view::npos)
                eol = content.size();
            std::string_view line = TrimAscii(content.substr(pos, eol - pos));
            pos = (eol < content.size()) ? eol + 1 : content.size();

            if (line.empty() || line.front() == '#' || line.front() == ';')
                continue;
            if (line.front() == '[' && line.back() == ']')
            {
                currentSection = std::string(TrimAscii(line.substr(1, line.size() - 2)));
                continue;
            }
            if (currentSection != result.renderSystem)
                continue;
            const size_t eq = line.find('=');
            if (eq == std::string_view::npos)
                continue;
            const std::string_view key = TrimAscii(line.substr(0, eq));
            const std::string_view val = TrimAscii(line.substr(eq + 1));
            if (key == "Video Mode")
            {
                result.videoMode = std::string(val);
                uint32_t w = 0, h = 0;
                if (!ParseVideoModeDimensions(val, w, h))
                {
                    result.reason = "malformed 'Video Mode=' value '" + result.videoMode + "'";
                    return result;
                }
                result.width = w;
                result.height = h;
            }
            else if (key == "Full Screen")
            {
                result.fullScreen = (ToLowerAscii(val) == "yes");
            }
        }

        result.valid = true;
        return result;
    }

    inline std::string BuildSafeBaselineOgreCfg(
        std::string_view renderSystem,
        uint32_t width,
        uint32_t height)
    {
        if (width < 320u || width > 16384u || height < 200u || height > 16384u)
        {
            width = 1280u;
            height = 720u;
        }
        std::string out;
        out += "Render System=";
        out += renderSystem;
        out += "\r\n\r\n[";
        out += renderSystem;
        out += "]\r\nFull Screen=No\r\nVSync=Yes\r\nVideo Mode=";
        out += std::to_string(width);
        out += " x ";
        out += std::to_string(height);
        out += " @ 32-bit colour\r\n";
        return out;
    }

    // Rewrites only the active render system section in `content` so that
    // `Full Screen=` becomes `No` and `Video Mode=` becomes `<width> x <height>
    // @ 32-bit colour`, preserving all other sections, keys, and line endings
    // (#1486).
    inline std::string RewriteActiveSectionToWindowed(
        std::string_view content,
        std::string_view renderSystem,
        uint32_t width,
        uint32_t height)
    {
        if (width < 320u || width > 16384u || height < 200u || height > 16384u)
        {
            width = 1280u;
            height = 720u;
        }
        const std::string windowedMode =
            std::to_string(width) + " x " + std::to_string(height) + " @ 32-bit colour";

        std::string out;
        out.reserve(content.size() + 64);

        std::string currentSection;
        size_t pos = 0;
        while (pos < content.size())
        {
            const size_t nl = content.find('\n', pos);
            const size_t lineEnd = (nl == std::string_view::npos) ? content.size() : nl;
            const bool hasNl = (nl != std::string_view::npos);
            const bool hasCr = (lineEnd > pos && content[lineEnd - 1] == '\r');
            const std::string_view rawLine =
                content.substr(pos, (hasCr ? lineEnd - 1 : lineEnd) - pos);
            const std::string_view lineEnding = hasNl ? (hasCr ? "\r\n" : "\n") : "";
            pos = hasNl ? nl + 1 : content.size();

            const std::string_view trimmed = TrimAscii(rawLine);
            if (!trimmed.empty() && trimmed.front() == '[' && trimmed.back() == ']')
            {
                currentSection = std::string(TrimAscii(trimmed.substr(1, trimmed.size() - 2)));
                out.append(rawLine.data(), rawLine.size());
                out.append(lineEnding.data(), lineEnding.size());
                continue;
            }

            if (currentSection == renderSystem && !trimmed.empty() &&
                trimmed.front() != '#' && trimmed.front() != ';')
            {
                const size_t eq = trimmed.find('=');
                if (eq != std::string_view::npos)
                {
                    const std::string_view key = TrimAscii(trimmed.substr(0, eq));
                    if (key == "Full Screen")
                    {
                        out += "Full Screen=No";
                        out.append(lineEnding.data(), lineEnding.size());
                        continue;
                    }
                    if (key == "Video Mode")
                    {
                        out += "Video Mode=";
                        out += windowedMode;
                        out.append(lineEnding.data(), lineEnding.size());
                        continue;
                    }
                }
            }

            out.append(rawLine.data(), rawLine.size());
            out.append(lineEnding.data(), lineEnding.size());
        }
        return out;
    }
} // namespace BZROpenShim::StartupPreflight
