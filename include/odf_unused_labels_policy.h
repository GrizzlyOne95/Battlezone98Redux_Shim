// odf_unused_labels_policy.h
// BZR Open Shim - pure policy helpers for the opt-in ODF unused-label
// modder diagnostic (#1522).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Header-only, free of Windows headers so host CTest can exercise every path.

#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace BZROpenShim::OdfUnusedLabels
{
    // Exact Battlezone 98 Redux ParameterDB hash: lowercase ASCII FNV-1a/32.
    constexpr uint32_t HashParameterName(std::string_view name) noexcept
    {
        uint32_t h = 0x811c9dc5u;
        for (unsigned char c : name)
        {
            if (c >= 'A' && c <= 'Z')
                c = static_cast<unsigned char>(c + ('a' - 'A'));
            h = (h ^ c) * 0x01000193u;
        }
        return h;
    }

    static_assert(HashParameterName("WeaponClass") == 0xacda90abu);
    static_assert(HashParameterName("GameObjectClass") == 0xd3dd9cecu);
    static_assert(HashParameterName("BuildingClass") == 0x91e9360fu);

    constexpr uint64_t PackSectionKey(uint32_t sectionHash, uint32_t keyHash) noexcept
    {
        return (static_cast<uint64_t>(sectionHash) << 32) | static_cast<uint64_t>(keyHash);
    }

    inline std::string ToLowerAscii(std::string_view s)
    {
        std::string out;
        out.reserve(s.size());
        for (unsigned char c : s)
            out.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c));
        return out;
    }

    inline std::string_view TrimAscii(std::string_view s) noexcept
    {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
            s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
            s.remove_suffix(1);
        return s;
    }

    // Strips trailing // comment outside double-quoted strings.
    inline std::string_view StripLineComment(std::string_view line) noexcept
    {
        bool inQuotes = false;
        for (size_t i = 0; i < line.size(); ++i)
        {
            if (line[i] == '"')
                inQuotes = !inQuotes;
            else if (!inQuotes && line[i] == '/' && i + 1 < line.size() && line[i + 1] == '/')
                return line.substr(0, i);
        }
        return line;
    }

    inline std::string_view UnquoteValue(std::string_view value) noexcept
    {
        value = TrimAscii(value);
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            return TrimAscii(value.substr(1, value.size() - 2));
        return value;
    }

    struct OdfParsedEntry
    {
        std::string section;
        std::string label;
        uint32_t sectionHash = 0;
        uint32_t labelHash = 0;
        uint32_t lineNumber = 0;
    };

    struct OdfParsedDocument
    {
        std::vector<OdfParsedEntry> entries;
        // Lowercase parent ODF filenames (e.g. "avtank.odf") inferred from
        // classLabel / baseName / renderBase values for inheritance filtering.
        std::vector<std::string> parentOdfNames;
    };

    inline OdfParsedDocument ParseOdfDocument(std::string_view text)
    {
        OdfParsedDocument doc;
        std::unordered_set<uint64_t> seenPairs;
        std::unordered_set<std::string> seenParents;

        std::string currentSection;
        uint32_t currentSectionHash = 0;
        uint32_t lineNumber = 0;
        size_t pos = 0;

        auto maybeAddParent = [&](std::string_view rawVal) {
            std::string_view v = UnquoteValue(rawVal);
            if (v.empty())
                return;
            // For "xpl.flame" style renderBase/renderName references, take the stem before '.'.
            const size_t dot = v.find('.');
            if (dot != std::string_view::npos)
                v = v.substr(0, dot);
            if (v.empty() || v.size() > 64)
                return;
            for (unsigned char c : v)
            {
                if (!(std::isalnum(c) || c == '_' || c == '-'))
                    return;
            }
            std::string odfName = ToLowerAscii(v) + ".odf";
            if (seenParents.insert(odfName).second)
                doc.parentOdfNames.push_back(std::move(odfName));
        };

        while (pos < text.size())
        {
            size_t eol = text.find('\n', pos);
            if (eol == std::string_view::npos)
                eol = text.size();
            std::string_view rawLine = text.substr(pos, eol - pos);
            pos = (eol < text.size()) ? eol + 1 : text.size();
            ++lineNumber;

            std::string_view line = TrimAscii(StripLineComment(rawLine));
            if (line.empty())
                continue;

            if (line.front() == '[')
            {
                const size_t close = line.find(']');
                if (close != std::string_view::npos)
                {
                    const std::string_view sec = TrimAscii(line.substr(1, close - 1));
                    if (!sec.empty())
                    {
                        currentSection = std::string(sec);
                        currentSectionHash = HashParameterName(sec);
                    }
                }
                continue;
            }

            if (currentSection.empty())
                continue;

            const size_t eq = line.find('=');
            if (eq == std::string_view::npos)
                continue;

            const std::string_view label = TrimAscii(line.substr(0, eq));
            if (label.empty())
                continue;

            const std::string_view val = line.substr(eq + 1);
            const uint32_t labelHash = HashParameterName(label);
            const uint64_t pairKey = PackSectionKey(currentSectionHash, labelHash);

            if (seenPairs.insert(pairKey).second)
            {
                OdfParsedEntry entry;
                entry.section = currentSection;
                entry.label = std::string(label);
                entry.sectionHash = currentSectionHash;
                entry.labelHash = labelHash;
                entry.lineNumber = lineNumber;
                doc.entries.push_back(std::move(entry));
            }

            const std::string lowerLabel = ToLowerAscii(label);
            if (lowerLabel == "classlabel" || lowerLabel == "basename" || lowerLabel == "renderbase")
                maybeAddParent(val);
        }

        return doc;
    }

    // Known Redux ODF section names indexed by FNV-1a/32 hash so cross-section
    // diagnostics can name the section the engine actually queried.
    inline std::unordered_map<uint32_t, std::string> BuildKnownSectionNameMap()
    {
        static constexpr const char* kSections[] = {
            "AmmoPowerupClass", "AnchorRocketClass", "APCClass", "AnimBuildingClass",
            "ArmoryClass", "ArtifactClass", "BarracksClass", "Beam", "BeamClass",
            "BeamGunClass", "BoltClass", "BounceBombClass", "Builder", "BuildingClass",
            "BulletClass", "CameraPodClass", "CannonClass", "ChargeGunClass", "Chunk",
            "ChunkEffect", "Cloud", "CloudEmit", "CloudL", "CloudR", "CommTowerClass",
            "ConstructionBlob", "ConstructionRigClass", "Core", "CraftClass",
            "DayWreckerClass", "DispenserClass", "Dust", "DustEffect", "EngineFlame",
            "EngineSplash", "Explosion", "ExplosionClass", "ExplosionCore", "FactoryClass",
            "FireballEffect", "Flame", "FlameCenter", "FlameEmitter", "FlamePuffClass",
            "Flare", "FlareMineClass", "GameObjectClass", "Gas", "GeyserClass",
            "GrenadeClass", "GroundBlastClass", "HealthPowerupClass", "HoverCraftClass",
            "HowitzerClass", "ImageLauncherClass", "ImageMissileClass", "ImageRefractClass",
            "LauncherClass", "LeaderRoundClass", "Light", "LightEmitter", "MachineGunClass",
            "MagnetMineClass", "MineClass", "MineLayerClass", "MissileClass", "MortarClass",
            "ObjectLobberClass", "OrdnanceClass", "ParticleEffect", "PersonClass",
            "PlanarExplosionClass", "PopperClass", "PopperGunClass", "PortalBlob",
            "PortalClass", "PowerPlantClass", "PowerUpClass", "ProducerClass",
            "ProximityMineClass", "Puff", "QuakeBlastClass", "RadarDamperClass",
            "RadarLauncherClass", "RecyclerClass", "RemoteDetonatorClass", "Render",
            "RepairDepotClass", "RocketClass", "SavClass", "ScavengerClass", "Scorch",
            "ScrapClass", "ScrapDropoffClass", "ScrapFieldClass", "ScrapSiloClass",
            "SeismicWaveClass", "ShieldTowerClass", "ShockBlastClass", "Smoke",
            "SmokeCenter", "SmokeEffect", "SmokeEmit", "SmokeEmitter", "SniperGunClass",
            "SniperShellClass", "SpawnBuoyClass", "SpecialItemClass", "Spark",
            "SparkEmitter", "Sphere", "SprayBombClass", "SprayBuildingClass",
            "SupplyDepotClass", "TargetingGunClass", "TeamSwitcherClass",
            "TerrainExposeClass", "ThermalLauncherClass", "ThermalMissileClass",
            "TorpedoClass", "TracerClass", "Trail", "TugClass", "TurretCraftClass",
            "TurretTankClass", "WalkerClass", "WeaponClass", "WeaponMineClass",
            "WeaponPowerupClass", "WingmanClass",
        };
        std::unordered_map<uint32_t, std::string> map;
        map.reserve(sizeof(kSections) / sizeof(kSections[0]));
        for (const char* name : kSections)
            map.emplace(HashParameterName(name), name);
        return map;
    }

    struct OdfUnusedLabelFinding
    {
        std::string section;
        std::string label;
        uint32_t lineNumber = 0;
        // Other section names (or "0xXXXXXXXX") under which this exact label
        // was requested during the class build.
        std::vector<std::string> requestedUnderOtherSections;
    };

    inline std::vector<OdfUnusedLabelFinding> FindUnusedOdfLabels(
        const OdfParsedDocument& doc,
        const std::unordered_set<uint64_t>& requestedPairs,
        const std::unordered_map<uint32_t, std::vector<uint32_t>>& requestedSectionsByKeyHash,
        const std::unordered_map<uint32_t, std::string>& sectionNamesByHash)
    {
        std::unordered_set<uint32_t> queriedSections;
        queriedSections.reserve(requestedPairs.size());
        for (uint64_t packed : requestedPairs)
            queriedSections.insert(static_cast<uint32_t>(packed >> 32));

        std::vector<OdfUnusedLabelFinding> findings;
        for (const OdfParsedEntry& entry : doc.entries)
        {
            if (requestedPairs.count(PackSectionKey(entry.sectionHash, entry.labelHash)) != 0)
                continue;

            const auto otherIt = requestedSectionsByKeyHash.find(entry.labelHash);
            const bool requestedElsewhere = (otherIt != requestedSectionsByKeyHash.end() && !otherIt->second.empty());
            // Skip sections whose loader never ran at all for this ODF (e.g.
            // [HoverCraftClass] on an unbuilt factory menu preview) unless the
            // exact key was requested under another section (misplaced label).
            if (queriedSections.count(entry.sectionHash) == 0 && !requestedElsewhere)
                continue;

            OdfUnusedLabelFinding finding;
            finding.section = entry.section;
            finding.label = entry.label;
            finding.lineNumber = entry.lineNumber;

            if (requestedElsewhere)
            {
                for (uint32_t otherSecHash : otherIt->second)
                {
                    if (otherSecHash == entry.sectionHash)
                        continue;
                    std::string name;
                    const auto nameIt = sectionNamesByHash.find(otherSecHash);
                    if (nameIt != sectionNamesByHash.end())
                    {
                        name = "[" + nameIt->second + "]";
                    }
                    else
                    {
                        char hexBuf[16] = {};
                        std::snprintf(hexBuf, sizeof(hexBuf), "0x%08X", otherSecHash);
                        name = hexBuf;
                    }
                    if (std::find(finding.requestedUnderOtherSections.begin(),
                                  finding.requestedUnderOtherSections.end(),
                                  name) == finding.requestedUnderOtherSections.end())
                    {
                        finding.requestedUnderOtherSections.push_back(std::move(name));
                    }
                }
            }
            findings.push_back(std::move(finding));
        }
        return findings;
    }

    // A label unread in this many ODFs is a leftover of the stock file format,
    // not a typo: it gets one summary line so real typos are not crowded out.
    inline constexpr size_t kRepeatedLabelOdfCount = 4;

    // Number of ODFs each unread label (by hash) was found in; one entry of
    // findingsByOdf per ODF.
    inline std::unordered_map<uint32_t, size_t> CountOdfsPerUnusedLabel(
        const std::vector<std::vector<OdfUnusedLabelFinding>>& findingsByOdf)
    {
        std::unordered_map<uint32_t, size_t> counts;
        for (const auto& findings : findingsByOdf)
        {
            std::unordered_set<uint32_t> seen;
            for (const OdfUnusedLabelFinding& f : findings)
            {
                const uint32_t hash = HashParameterName(f.label);
                if (seen.insert(hash).second)
                    ++counts[hash];
            }
        }
        return counts;
    }

    inline std::string FormatUnusedOdfLabelFinding(
        std::string_view odfName,
        const OdfUnusedLabelFinding& finding)
    {
        std::string out;
        out.append(odfName.data(), odfName.size());
        out += ":";
        out += std::to_string(finding.lineNumber);
        out += " [";
        out += finding.section;
        out += "] ";
        out += finding.label;
        out += " was never read under [";
        out += finding.section;
        out += "]";
        if (!finding.requestedUnderOtherSections.empty())
        {
            out += " (requested under ";
            for (size_t i = 0; i < finding.requestedUnderOtherSections.size(); ++i)
            {
                if (i > 0)
                    out += ", ";
                out += finding.requestedUnderOtherSections[i];
            }
            out += ")";
        }
        return out;
    }
} // namespace BZROpenShim::OdfUnusedLabels
