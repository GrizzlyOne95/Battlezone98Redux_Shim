#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace BZROpenShim
{
    namespace ServicePodPolicy
    {
        inline constexpr int32_t kDefaultAmmoUp = 500;

        struct RawPodKeys
        {
            char ammoUp[64] = {};     // [AmmoPowerupClass] ammoUp
            char ammoAdd[64] = {};    // [ServicePowerup] ammoAdd (BZ2-style fallback)
            char repairAdd[64] = {};  // [ServicePowerup] repairAdd (BZ2-style optional override)
        };

        struct PodConfig
        {
            int32_t ammoUp = kDefaultAmmoUp;
            bool hasRepairOverride = false;
            float repairOverride = 0.0f;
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

        inline PodConfig ParsePodConfig(const RawPodKeys& raw)
        {
            PodConfig cfg;
            int32_t ammo = 0;
            if (ParseNonNegativeInt(raw.ammoUp, ammo))
                cfg.ammoUp = ammo;
            else if (ParseNonNegativeInt(raw.ammoAdd, ammo))
                cfg.ammoUp = ammo;

            float rep = 0.0f;
            if (ParseNonNegativeFloat(raw.repairAdd, rep))
            {
                cfg.hasRepairOverride = true;
                cfg.repairOverride = rep;
            }
            return cfg;
        }

        inline bool NeedsHealth(float curHealth, float maxHealth, float healthUp)
        {
            return healthUp > 0.0f && maxHealth > 0.0f && curHealth > 0.0f && curHealth < maxHealth;
        }

        inline bool NeedsAmmo(int32_t curAmmo, int32_t maxAmmo, uint32_t weaponMask, int32_t ammoUp)
        {
            return ammoUp > 0 && maxAmmo > 0 && weaponMask != 0u && curAmmo >= 0 && curAmmo < maxAmmo;
        }

        inline bool CanGiveService(bool targetIsMru, bool needsHealth, bool needsAmmo)
        {
            return !targetIsMru && (needsHealth || needsAmmo);
        }
    }
}
