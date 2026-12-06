#pragma once

// Pure rules for the `techbuilding` classLabel (issue #1102): ODF key parsing,
// prerequisite evaluation, the production-swap lookup, the pilot-trickle timer
// and the multiplayer gate. No engine access; unit tested by
// tests/techbuilding_policy_tests.cpp. Portable C++17, no Windows headers.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace BZROpenShim
{
    namespace TechBuildingPolicy
    {
        inline constexpr int kMaxUpgrades = 8;     // upgradeFrom1..8 / upgradeTo1..8
        inline constexpr int kMaxRequires = 16;    // requireName1..16 (BZ2 caps requireCount at 16)
        inline constexpr size_t kRawLen = 64;
        inline constexpr size_t kTextLen = 48;
        inline constexpr float kDefaultPilotInterval = 10.0f;
        inline constexpr float kMinPilotInterval = 0.5f;
        inline constexpr int kMaxPilotRate = 100;
        inline constexpr int kMaxGrantsPerStep = 4;

        // Barracks team slots (BarracksClass ctor: team slot range 0x4B..0x4F).
        inline constexpr int kBarracksSlotMin = 0x4B;
        inline constexpr int kBarracksSlotMax = 0x4F;

        // --- ODF names -----------------------------------------------------

        // Redux packs an ODF name into 8 bytes (GameObjectClass +0x30). Packs a
        // value from an ODF the same way: surrounding blanks and quotes
        // dropped, a trailing ".odf" dropped, lower-cased, at most 8 chars.
        // Returns 0 for an empty name.
        inline uint64_t PackOdfName(const char* raw)
        {
            if (!raw)
                return 0;
            const char* p = raw;
            while (*p == ' ' || *p == '\t' || *p == '"')
                ++p;
            size_t len = 0;
            while (p[len] != '\0' && p[len] != '"' && p[len] != ' ' && p[len] != '\t' &&
                   p[len] != '\r' && p[len] != '\n' && p[len] != ';')
                ++len;
            if (len >= 4 && p[len - 4] == '.' &&
                (p[len - 3] == 'o' || p[len - 3] == 'O') &&
                (p[len - 2] == 'd' || p[len - 2] == 'D') &&
                (p[len - 1] == 'f' || p[len - 1] == 'F'))
                len -= 4;
            if (len > 8)
                len = 8;
            uint64_t packed = 0;
            for (size_t i = 0; i < len; ++i)
            {
                char c = p[i];
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
                packed |= static_cast<uint64_t>(static_cast<uint8_t>(c)) << (8 * i);
            }
            return packed;
        }

        // Lower-cases a packed engine name and clears every byte after the
        // first NUL, so engine and ODF names compare equal.
        inline uint64_t NormalizePacked(uint64_t packed)
        {
            uint64_t out = 0;
            for (int i = 0; i < 8; ++i)
            {
                uint8_t c = static_cast<uint8_t>(packed >> (8 * i));
                if (c == 0)
                    break;
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<uint8_t>(c - 'A' + 'a');
                out |= static_cast<uint64_t>(c) << (8 * i);
            }
            return out;
        }

        // Writes the packed name as a NUL-terminated string (for logs and for
        // GameObjectClass lookup by name).
        inline void FormatPacked(uint64_t packed, char (&out)[9])
        {
            for (int i = 0; i < 8; ++i)
                out[i] = static_cast<char>(static_cast<uint8_t>(packed >> (8 * i)));
            out[8] = '\0';
        }

        // --- value parsing --------------------------------------------------

        inline bool ParseInt(const char* raw, long& out)
        {
            if (!raw)
                return false;
            const char* p = raw;
            while (*p == ' ' || *p == '\t' || *p == '"')
                ++p;
            if (*p == '\0')
                return false;
            char* end = nullptr;
            const long val = std::strtol(p, &end, 10);
            if (end == p)
                return false;
            out = val;
            return true;
        }

        inline bool ParseFloat(const char* raw, float& out)
        {
            if (!raw)
                return false;
            const char* p = raw;
            while (*p == ' ' || *p == '\t' || *p == '"')
                ++p;
            if (*p == '\0')
                return false;
            char* end = nullptr;
            const double val = std::strtod(p, &end);
            if (end == p || !std::isfinite(val))
                return false;
            out = static_cast<float>(val);
            return true;
        }

        // ODF booleans: a number (non-zero = true) or true/false/yes/no.
        inline bool ParseBool(const char* raw, bool& out)
        {
            if (!raw)
                return false;
            const char* p = raw;
            while (*p == ' ' || *p == '\t' || *p == '"')
                ++p;
            const char c = static_cast<char>(*p | 0x20);
            if (c == 't' || c == 'y')
            {
                out = true;
                return true;
            }
            if (c == 'f' || c == 'n')
            {
                out = false;
                return true;
            }
            long v = 0;
            if (!ParseInt(p, v))
                return false;
            out = v != 0;
            return true;
        }

        inline void CopyText(const char* raw, char (&out)[kTextLen])
        {
            out[0] = '\0';
            if (!raw)
                return;
            const char* p = raw;
            while (*p == ' ' || *p == '\t' || *p == '"')
                ++p;
            size_t len = 0;
            while (p[len] != '\0' && p[len] != '"' && p[len] != '\r' && p[len] != '\n' && len + 1 < kTextLen)
            {
                out[len] = p[len];
                ++len;
            }
            while (len > 0 && (out[len - 1] == ' ' || out[len - 1] == '\t'))
                --len;
            out[len] = '\0';
        }

        // --- [TechBuildingClass] on the techbuilding ODF ----------------------

        struct RawTechKeys
        {
            char requirePower[kRawLen] = {};
            char upgradeFrom[kMaxUpgrades][kRawLen] = {};
            char upgradeTo[kMaxUpgrades][kRawLen] = {};
            char pilotRate[kRawLen] = {};
            char pilotInterval[kRawLen] = {};
            char techGroup[kRawLen] = {};
        };

        struct Upgrade
        {
            uint64_t from = 0;
            uint64_t to = 0;
        };

        struct TechConfig
        {
            bool requirePower = false;
            int upgradeCount = 0;
            Upgrade upgrades[kMaxUpgrades] = {};
            int pilotRate = 0;
            float pilotInterval = kDefaultPilotInterval;
            uint64_t group = 0;   // optional extra requireName this building satisfies
        };

        inline TechConfig ParseTechConfig(const RawTechKeys& raw)
        {
            TechConfig cfg;
            bool b = false;
            if (ParseBool(raw.requirePower, b))
                cfg.requirePower = b;
            // Pairs keep their index; a pair with either side empty is skipped.
            for (int i = 0; i < kMaxUpgrades; ++i)
            {
                const uint64_t from = PackOdfName(raw.upgradeFrom[i]);
                const uint64_t to = PackOdfName(raw.upgradeTo[i]);
                if (from == 0 || to == 0 || from == to)
                    continue;
                cfg.upgrades[cfg.upgradeCount].from = from;
                cfg.upgrades[cfg.upgradeCount].to = to;
                ++cfg.upgradeCount;
            }
            long rate = 0;
            if (ParseInt(raw.pilotRate, rate) && rate > 0)
                cfg.pilotRate = rate > kMaxPilotRate ? kMaxPilotRate : static_cast<int>(rate);
            float interval = 0.0f;
            if (ParseFloat(raw.pilotInterval, interval) && interval > 0.0f)
                cfg.pilotInterval = interval < kMinPilotInterval ? kMinPilotInterval : interval;
            cfg.group = PackOdfName(raw.techGroup);
            return cfg;
        }

        // The upgradeTo for `from` (both normalized packed names), or 0.
        inline uint64_t FindUpgrade(const TechConfig& cfg, uint64_t from)
        {
            if (from == 0)
                return 0;
            for (int i = 0; i < cfg.upgradeCount; ++i)
            {
                if (cfg.upgrades[i].from == from)
                    return cfg.upgrades[i].to;
            }
            return 0;
        }

        // --- [GameObjectClass] requireCount / requireName / requireText -------
        // (BZ2 key names, on any buildable ODF.)

        struct RawRequireKeys
        {
            char requireCount[kRawLen] = {};
            char requireName[kMaxRequires][kRawLen] = {};
            char requireText[kMaxRequires][kRawLen] = {};
        };

        struct Requirements
        {
            int count = 0;
            uint64_t names[kMaxRequires] = {};
            char text[kMaxRequires][kTextLen] = {};
        };

        // requireCount (clamped to 0..16) says how many names to read; without
        // it, names are read from 1 until the first empty one. Empty names
        // inside the counted range are skipped.
        inline Requirements ParseRequirements(const RawRequireKeys& raw)
        {
            Requirements req;
            long count = 0;
            const bool hasCount = ParseInt(raw.requireCount, count);
            if (hasCount)
            {
                if (count < 0)
                    count = 0;
                if (count > kMaxRequires)
                    count = kMaxRequires;
            }
            const int limit = hasCount ? static_cast<int>(count) : kMaxRequires;
            for (int i = 0; i < limit; ++i)
            {
                const uint64_t name = PackOdfName(raw.requireName[i]);
                if (name == 0)
                {
                    if (!hasCount)
                        break;
                    continue;
                }
                req.names[req.count] = name;
                CopyText(raw.requireText[i], req.text[req.count]);
                ++req.count;
            }
            return req;
        }

        // Index of the first requirement not among the active provider names,
        // or -1 when every one is met (all-of, as BZ2's CanBuild).
        inline int FirstUnmetRequirement(const Requirements& req,
                                         const uint64_t* active,
                                         size_t activeCount)
        {
            for (int i = 0; i < req.count; ++i)
            {
                bool found = false;
                for (size_t j = 0; j < activeCount && !found; ++j)
                    found = active[j] == req.names[i];
                if (!found)
                    return i;
            }
            return -1;
        }

        inline bool RequirementsMet(const Requirements& req,
                                    const uint64_t* active,
                                    size_t activeCount)
        {
            return FirstUnmetRequirement(req, active, activeCount) < 0;
        }

        // A techbuilding provides its ODF name while alive and, when
        // requirePower is set, powered (a live allied power plant in range).
        inline bool IsProviderActive(bool alive, bool requirePower, bool powered)
        {
            return alive && (!requirePower || powered);
        }

        // --- pilot trickle -------------------------------------------------

        // Advances one pad's timer by dt seconds of simulation and returns how
        // many grants of pilotRate are due (capped per step). An inactive pad,
        // or a team without a barracks, restarts its interval.
        inline int PilotTrickleStep(float& timer,
                                    float dt,
                                    float interval,
                                    bool padActive,
                                    bool teamHasBarracks)
        {
            if (!padActive || !teamHasBarracks || !(dt > 0.0f) || !std::isfinite(dt))
            {
                if (!padActive || !teamHasBarracks)
                    timer = 0.0f;
                return 0;
            }
            if (!(interval >= kMinPilotInterval))
                interval = kMinPilotInterval;
            timer += dt;
            int grants = 0;
            while (timer >= interval && grants < kMaxGrantsPerStep)
            {
                timer -= interval;
                ++grants;
            }
            if (timer >= interval)
                timer = 0.0f;
            return grants;
        }

        // --- multiplayer gate ----------------------------------------------

        // The classLabel is the content's opt-in, so single player always runs
        // it. A network game runs it only by mission opt-in (SDK
        // OpenShimSetTechBuildingNetworkEnabled) or host-authoritative
        // MpGateLiftActive(); otherwise every peer takes the stock path.
        inline bool ShouldTechBuildingRun(bool isNetGame, bool mpOptIn, bool mpGateLiftActive)
        {
            if (!isNetGame)
                return true;
            return mpOptIn || mpGateLiftActive;
        }
    }
}
