#include "remote_building_health_policy.h"

#include "armory_repair_pick_policy.h"

#include <limits>
#include "test_check.h"

namespace
{
    using BZROpenShim::ArmoryRepairPickHealth;

    // Read through volatile so the compiler cannot fold the calls: MSVC warns
    // (C4756, an error here) when it folds the deliberate overflow below.
    float Health(float current, float ratio, float maxHealth)
    {
        volatile float c = current;
        volatile float r = ratio;
        volatile float m = maxHealth;
        return BZROpenShim::RemoteBuildingCurrentHealth(c, r, m);
    }

    void TestFollowsRatio()
    {
        CHECK(Health(2000.0f, 0.5f, 2000.0f) == 1000.0f);
        // Repaired again, and exactly full so "current < max" is false.
        CHECK(Health(1000.0f, 1.0f, 2000.0f) == 2000.0f);
        CHECK(Health(2000.0f, 0.0f, 2000.0f) == 0.0f);
        // Destroyed: negative, as on the owner.
        CHECK(Health(2000.0f, -0.25f, 2000.0f) == -500.0f);
    }

    void TestKeepsCurrentWhenUnusable()
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        const float big = std::numeric_limits<float>::max();
        CHECK(Health(5.0f, nan, 100.0f) == 5.0f);
        CHECK(Health(5.0f, inf, 100.0f) == 5.0f);
        CHECK(Health(5.0f, 0.5f, nan) == 5.0f);
        CHECK(Health(5.0f, 0.5f, inf) == 5.0f);
        CHECK(Health(5.0f, 0.5f, 0.0f) == 5.0f);
        CHECK(Health(5.0f, 0.5f, -1.0f) == 5.0f);
        CHECK(Health(5.0f, 2.0f, big) == 5.0f);
    }

    // The Armory repair pick (#728) derives the same value from the ratio, so
    // it gives the same answer whether or not current health was corrected.
    void TestArmoryPickAgrees()
    {
        const float maxHealth = 1500.0f;
        for (int percent = 1; percent <= 100; ++percent)
        {
            const float ratio = static_cast<float>(percent) / 100.0f;
            const float fixed = Health(maxHealth, ratio, maxHealth);
            CHECK(ArmoryRepairPickHealth(fixed, ratio, maxHealth) ==
                  ArmoryRepairPickHealth(maxHealth, ratio, maxHealth));
        }
    }
}

int main()
{
    TestFollowsRatio();
    TestKeepsCurrentWhenUnusable();
    TestArmoryPickAgrees();
    return OpenShimTest::ExitCode();
}
