#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace BZROpenShim
{
    namespace ServiceDepotPolicy
    {
        inline constexpr float kDefaultSupplyRange = 30.0f;
        inline constexpr float kDefaultSupplyDelay = 1.0f;
        inline constexpr float kMinServiceDelay = 0.05f;
        inline constexpr int32_t kDefaultSupplyAmount = 100;
        inline constexpr char kDefaultSupplySound[] = "weapon.wav";

        inline constexpr int kRepairSlotMin = 0x3C;
        inline constexpr int kRepairSlotMax = 0x40;
        inline constexpr int kSupplySlotMin = 0x41;
        inline constexpr int kSupplySlotMax = 0x45;

        inline constexpr size_t kMaxServiceTargets = 256;

        struct SupplyConfig
        {
            float range = kDefaultSupplyRange;
            float delay = kDefaultSupplyDelay;
            int32_t amount = kDefaultSupplyAmount;
            char sound[16] = "weapon.wav";
        };

        struct RawSupplyKeys
        {
            char range[64] = {};
            char delay[64] = {};
            char amount[64] = {};
            char sound[64] = {};
        };

        inline bool ParseNonNegativeFloat(const char* raw, float& out)
        {
            if (!raw || raw[0] == '\0')
                return false;
            char* end = nullptr;
            const double val = std::strtod(raw, &end);
            if (end == raw || !std::isfinite(val) || val < 0.0)
                return false;
            out = static_cast<float>(val);
            return true;
        }

        inline bool ParseNonNegativeInt(const char* raw, int32_t& out)
        {
            if (!raw || raw[0] == '\0')
                return false;
            char* end = nullptr;
            const long val = std::strtol(raw, &end, 10);
            if (end == raw || val < 0)
                return false;
            out = static_cast<int32_t>(val);
            return true;
        }

        inline void ParseSoundName(const char* raw, char (&out)[16])
        {
            if (!raw || raw[0] == '\0')
                return;
            const char* p = raw;
            while (*p == ' ' || *p == '\t' || *p == '"')
                ++p;
            size_t len = 0;
            char buf[16] = {};
            while (*p != '\0' && *p != '"' && *p != '\r' && *p != '\n' && len + 1 < sizeof(buf))
            {
                buf[len++] = *p++;
            }
            while (len > 0 && (buf[len - 1] == ' ' || buf[len - 1] == '\t'))
                buf[--len] = '\0';
            if (len > 0)
            {
                std::memcpy(out, buf, sizeof(out));
            }
        }

        inline SupplyConfig ParseSupplyConfig(const RawSupplyKeys& raw)
        {
            SupplyConfig cfg;
            float f = 0.0f;
            if (ParseNonNegativeFloat(raw.range, f))
                cfg.range = f;
            if (ParseNonNegativeFloat(raw.delay, f))
                cfg.delay = f < kMinServiceDelay ? kMinServiceDelay : f;
            int32_t amt = 0;
            if (ParseNonNegativeInt(raw.amount, amt))
                cfg.amount = amt;
            ParseSoundName(raw.sound, cfg.sound);
            return cfg;
        }

        // Policy: in single player, the INI option owns multi-unit servicing.
        // In a network game, the INI option is ignored so peers stay in step;
        // only the mission opt-in (EXU) or host-authoritative MpGateLiftActive
        // enables it.
        inline bool ShouldMultiUnitService(bool iniEnabled,
                                           bool isNetGame,
                                           bool mpOptIn,
                                           bool mpGateLiftActive)
        {
            if (!isNetGame)
                return iniEnabled;
            return mpOptIn || mpGateLiftActive;
        }

        // In multiplayer each peer services only its own local objects so
        // health/ammo mutations stay authoritative and replicate cleanly.
        inline bool ShouldServiceTarget(bool isNetGame, bool targetIsRemote)
        {
            if (!isNetGame)
                return true;
            return !targetIsRemote;
        }

        // Exact stock RepairDepot/SupplyDepot enemy filter: skip only when
        // both objects consider the other an enemy.
        inline bool ServiceTeamAllowed(bool depotSeesTargetEnemy,
                                       bool targetSeesDepotEnemy)
        {
            return !(depotSeesTargetEnemy && targetSeesDepotEnemy);
        }

        inline bool InRangeSq(float dx, float dy, float dz, float range, float& outDistSq)
        {
            if (!(range > 0.0f))
                return false;
            const float distSq = dx * dx + dy * dy + dz * dz;
            outDistSq = distSq;
            return distSq < range * range;
        }

        inline bool IsSupplySlotQuery(int minSlot, int maxSlot)
        {
            return minSlot == kSupplySlotMin && maxSlot == kSupplySlotMax;
        }
    }
}
