#include "service_pod_policy.h"
#include "test_check.h"

#include <cmath>

using namespace BZROpenShim::ServicePodPolicy;
using OpenShimTest::Check;

int main()
{
    // Defaults when no extra keys are set.
    {
        RawPodKeys raw{};
        const PodConfig cfg = ParsePodConfig(raw);
        Check(cfg.ammoUp == 500, "default ammoUp is 500");
        Check(!cfg.hasRepairOverride, "no repair override by default");
    }

    // Standard BZ1 [AmmoPowerupClass] ammoUp takes priority.
    {
        RawPodKeys raw{};
        raw.ammoUp[0] = '7'; raw.ammoUp[1] = '5'; raw.ammoUp[2] = '0';
        raw.ammoAdd[0] = '2'; raw.ammoAdd[1] = '0'; raw.ammoAdd[2] = '0';
        const PodConfig cfg = ParsePodConfig(raw);
        Check(cfg.ammoUp == 750, "ammoUp overrides ammoAdd");
    }

    // BZ2-style [ServicePowerup] ammoAdd and repairAdd fallback.
    {
        RawPodKeys raw{};
        raw.ammoAdd[0] = '6'; raw.ammoAdd[1] = '0'; raw.ammoAdd[2] = '0';
        raw.repairAdd[0] = '8'; raw.repairAdd[1] = '5'; raw.repairAdd[2] = '0';
        const PodConfig cfg = ParsePodConfig(raw);
        Check(cfg.ammoUp == 600, "ammoAdd parsed as fallback");
        Check(cfg.hasRepairOverride && std::fabs(cfg.repairOverride - 850.0f) < 1e-4f,
              "repairAdd parsed as override");
    }

    // Health and ammo eligibility.
    Check(NeedsHealth(500.0f, 1000.0f, 500.0f), "damaged unit needs health");
    Check(!NeedsHealth(1000.0f, 1000.0f, 500.0f), "full health unit does not need health");
    Check(!NeedsHealth(0.0f, 1000.0f, 500.0f), "dead unit does not need health");
    Check(!NeedsHealth(500.0f, 1000.0f, 0.0f), "zero healthUp does not heal");

    Check(NeedsAmmo(100, 1500, 1u, 500), "armed low-ammo unit needs ammo");
    Check(!NeedsAmmo(1500, 1500, 1u, 500), "full ammo unit does not need ammo");
    Check(!NeedsAmmo(100, 1500, 0u, 500), "unarmed unit (weaponMask=0) does not need ammo");
    Check(!NeedsAmmo(100, 0, 1u, 500), "zero maxAmmo does not need ammo");

    // Combined decision & MRU guard.
    Check(CanGiveService(false, true, false), "health-only need accepts pod");
    Check(CanGiveService(false, false, true), "ammo-only need accepts pod");
    Check(CanGiveService(false, true, true), "both health and ammo need accepts pod");
    Check(!CanGiveService(false, false, false), "full health and full ammo rejects pod");
    Check(!CanGiveService(true, true, true), "MRU never consumes service pod");

    return OpenShimTest::ExitCode();
}
