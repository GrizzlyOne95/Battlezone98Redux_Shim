#include "service_depot_policy.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
    int g_Failures = 0;

    void Check(bool cond, const char* msg)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL: %s\n", msg);
            ++g_Failures;
        }
    }

    namespace Policy = BZROpenShim::ServiceDepotPolicy;

    void TestDefaultSupplyConfig()
    {
        Policy::RawSupplyKeys raw{};
        const Policy::SupplyConfig cfg = Policy::ParseSupplyConfig(raw);
        Check(std::fabs(cfg.range - 30.0f) < 1e-5f, "default supplyRange is 30");
        Check(std::fabs(cfg.delay - 1.0f) < 1e-5f, "default supplyDelay is 1");
        Check(cfg.amount == 100, "default supplyAmount is 100");
        Check(std::strcmp(cfg.sound, "weapon.wav") == 0, "default supplySound is weapon.wav");
    }

    void TestParsedSupplyConfig()
    {
        Policy::RawSupplyKeys raw{};
        std::snprintf(raw.range, sizeof(raw.range), "50.0");
        std::snprintf(raw.delay, sizeof(raw.delay), "0.5");
        std::snprintf(raw.amount, sizeof(raw.amount), "75");
        std::snprintf(raw.sound, sizeof(raw.sound), "\"supply.wav\"");

        const Policy::SupplyConfig cfg = Policy::ParseSupplyConfig(raw);
        Check(std::fabs(cfg.range - 50.0f) < 1e-5f, "parsed supplyRange is 50");
        Check(std::fabs(cfg.delay - 0.5f) < 1e-5f, "parsed supplyDelay is 0.5");
        Check(cfg.amount == 75, "parsed supplyAmount is 75");
        Check(std::strcmp(cfg.sound, "supply.wav") == 0, "parsed supplySound strips quotes");
    }

    void TestInvalidAndClampedSupplyConfig()
    {
        Policy::RawSupplyKeys raw{};
        std::snprintf(raw.range, sizeof(raw.range), "-10.0");
        std::snprintf(raw.delay, sizeof(raw.delay), "0.001");
        std::snprintf(raw.amount, sizeof(raw.amount), "-5");
        std::snprintf(raw.sound, sizeof(raw.sound), "   ");

        const Policy::SupplyConfig cfg = Policy::ParseSupplyConfig(raw);
        Check(std::fabs(cfg.range - 30.0f) < 1e-5f, "negative supplyRange falls back to default");
        Check(std::fabs(cfg.delay - Policy::kMinServiceDelay) < 1e-5f, "tiny supplyDelay floors at min delay");
        Check(cfg.amount == 100, "negative supplyAmount falls back to default");
        Check(std::strcmp(cfg.sound, "weapon.wav") == 0, "blank supplySound keeps default");
    }

    void TestMultiUnitPolicyGating()
    {
        // Single player: INI owns it.
        Check(!Policy::ShouldMultiUnitService(false, false, false, false), "SP off when INI off");
        Check(Policy::ShouldMultiUnitService(true, false, false, false), "SP on when INI on");
        Check(!Policy::ShouldMultiUnitService(false, false, true, true), "SP ignores MP flags when INI off");

        // Network game: INI is ignored; requires mission opt-in or MpGateLiftActive.
        Check(!Policy::ShouldMultiUnitService(true, true, false, false), "MP ignores INI without opt-in or gate lift");
        Check(Policy::ShouldMultiUnitService(false, true, true, false), "MP on with mission opt-in");
        Check(Policy::ShouldMultiUnitService(false, true, false, true), "MP on with MpGateLiftActive");
        Check(Policy::ShouldMultiUnitService(false, true, true, true), "MP on with both opt-in and gate lift");
    }

    void TestOwnershipAndTeamAndRange()
    {
        Check(Policy::ShouldServiceTarget(false, true), "SP services regardless of remote flag");
        Check(Policy::ShouldServiceTarget(true, false), "MP services local target");
        Check(!Policy::ShouldServiceTarget(true, true), "MP skips remote target");

        Check(Policy::ServiceTeamAllowed(false, false), "allies/same-team allowed");
        Check(Policy::ServiceTeamAllowed(true, false), "one-sided enemy allowed (stock rule)");
        Check(Policy::ServiceTeamAllowed(false, true), "reverse one-sided enemy allowed (stock rule)");
        Check(!Policy::ServiceTeamAllowed(true, true), "mutual enemy blocked");

        float distSq = 0.0f;
        Check(Policy::InRangeSq(30.0f, 0.0f, 39.0f, 50.0f, distSq), "within 50m radius");
        Check(std::fabs(distSq - (900.0f + 1521.0f)) < 1e-3f, "distSq matches");
        Check(!Policy::InRangeSq(30.0f, 0.0f, 40.0f, 50.0f, distSq), "exact boundary excluded like stock");
        Check(!Policy::InRangeSq(0.0f, 0.0f, 0.0f, 0.0f, distSq), "zero range excludes");

        Check(Policy::IsSupplySlotQuery(0x41, 0x45), "0x41..0x45 is supply slot query");
        Check(!Policy::IsSupplySlotQuery(0x3C, 0x40), "0x3C..0x40 is not supply slot query");
    }
}

int main()
{
    TestDefaultSupplyConfig();
    TestParsedSupplyConfig();
    TestInvalidAndClampedSupplyConfig();
    TestMultiUnitPolicyGating();
    TestOwnershipAndTeamAndRange();
    if (g_Failures != 0)
    {
        std::fprintf(stderr, "%d test(s) failed\n", g_Failures);
        return 1;
    }
    return 0;
}
