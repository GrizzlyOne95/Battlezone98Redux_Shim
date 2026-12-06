#include "techbuilding_policy.h"
#include "test_check.h"

#include <cstring>

using namespace BZROpenShim::TechBuildingPolicy;
using OpenShimTest::Check;

namespace
{
    void Set(char (&dst)[kRawLen], const char* value)
    {
        size_t i = 0;
        for (; i + 1 < kRawLen && value[i] != '\0'; ++i)
            dst[i] = value[i];
        dst[i] = '\0';
    }

    uint64_t Engine(const char* name)
    {
        // An engine packed name: raw bytes, original case, zero padded.
        uint64_t packed = 0;
        for (size_t i = 0; i < 8 && name[i] != '\0'; ++i)
            packed |= static_cast<uint64_t>(static_cast<uint8_t>(name[i])) << (8 * i);
        return packed;
    }
}

int main()
{
    // ODF names pack like the engine's 8-byte names, case-insensitively.
    {
        Check(PackOdfName("abhqcp") == Engine("abhqcp"), "plain name packs");
        Check(PackOdfName("\"ABHQCP.odf\"") == Engine("abhqcp"), "quotes, case and .odf dropped");
        Check(PackOdfName("  bsheav  ; comment") == Engine("bsheav"), "blanks and comment dropped");
        Check(PackOdfName("averylongname") == Engine("averylon"), "truncated to 8 chars");
        Check(PackOdfName("") == 0 && PackOdfName(nullptr) == 0, "empty is 0");
        Check(NormalizePacked(Engine("AbHqCp")) == PackOdfName("abhqcp"), "engine name normalized");
        char text[9];
        FormatPacked(Engine("assold"), text);
        Check(std::strcmp(text, "assold") == 0, "packed name formats");
    }

    // [TechBuildingClass] defaults.
    {
        RawTechKeys raw;
        const TechConfig cfg = ParseTechConfig(raw);
        Check(!cfg.requirePower, "requirePower defaults off");
        Check(cfg.upgradeCount == 0, "no upgrades by default");
        Check(cfg.pilotRate == 0, "no pilot trickle by default");
        Check(cfg.pilotInterval == kDefaultPilotInterval, "default pilot interval");
    }

    // [TechBuildingClass] values.
    {
        RawTechKeys raw;
        Set(raw.requirePower, "1");
        Set(raw.upgradeFrom[0], "\"assold\"");
        Set(raw.upgradeTo[0], "\"asheav\"");
        Set(raw.upgradeFrom[1], "bssold");   // missing To: skipped
        Set(raw.upgradeFrom[2], "cvsold");
        Set(raw.upgradeTo[2], "cvsold");     // From == To: skipped
        Set(raw.upgradeFrom[7], "svsold");
        Set(raw.upgradeTo[7], "svheav");
        Set(raw.pilotRate, "2");
        Set(raw.pilotInterval, "0.1");
        const TechConfig cfg = ParseTechConfig(raw);
        Check(cfg.requirePower, "requirePower parsed");
        Check(cfg.upgradeCount == 2, "two usable upgrade pairs");
        Check(FindUpgrade(cfg, PackOdfName("assold")) == PackOdfName("asheav"), "upgrade 1 maps");
        Check(FindUpgrade(cfg, PackOdfName("svsold")) == PackOdfName("svheav"), "upgrade 8 maps");
        Check(FindUpgrade(cfg, PackOdfName("bssold")) == 0, "half pair ignored");
        Check(FindUpgrade(cfg, 0) == 0, "no lookup for empty name");
        Check(cfg.pilotRate == 2, "pilotRate parsed");
        Check(cfg.pilotInterval == kMinPilotInterval, "pilotInterval clamped to the minimum");
    }

    // techGroup: parsed, and satisfies a requireName equal to the group.
    {
        RawTechKeys raw;
        Check(ParseTechConfig(raw).group == 0, "no techGroup by default");
        Set(raw.techGroup, "\"HQ\"");
        const TechConfig cfg = ParseTechConfig(raw);
        Check(cfg.group == PackOdfName("hq"), "techGroup parsed and normalized");
        RawRequireKeys rk;
        Set(rk.requireName[0], "hq");
        const Requirements req = ParseRequirements(rk);
        const uint64_t withGroup[] = {PackOdfName("abhqcp"), cfg.group};
        const uint64_t without[] = {PackOdfName("abhqcp")};
        Check(RequirementsMet(req, withGroup, 2), "requirement met by techGroup");
        Check(!RequirementsMet(req, without, 1), "requirement not met without the group");
    }

    {
        RawTechKeys raw;
        Set(raw.requirePower, "true");
        Set(raw.pilotRate, "-3");
        Set(raw.pilotInterval, "abc");
        const TechConfig cfg = ParseTechConfig(raw);
        Check(cfg.requirePower, "requirePower accepts true");
        Check(cfg.pilotRate == 0, "negative pilotRate ignored");
        Check(cfg.pilotInterval == kDefaultPilotInterval, "bad pilotInterval ignored");
    }

    // requireCount / requireName: counted.
    {
        RawRequireKeys raw;
        Set(raw.requireCount, "2");
        Set(raw.requireName[0], "\"abhqcp\"");
        Set(raw.requireText[0], "\"Requires HQ\"");
        Set(raw.requireName[1], "abcafe");
        Set(raw.requireName[2], "ablpad"); // beyond requireCount: ignored
        const Requirements req = ParseRequirements(raw);
        Check(req.count == 2, "requireCount limits the names read");
        Check(std::strcmp(req.text[0], "Requires HQ") == 0, "requireText kept");

        const uint64_t none[1] = { 0 };
        const uint64_t hqOnly[1] = { PackOdfName("abhqcp") };
        const uint64_t both[3] = { PackOdfName("ablpad"), PackOdfName("abcafe"), PackOdfName("abhqcp") };
        Check(!RequirementsMet(req, none, 0), "nothing active: unmet");
        Check(FirstUnmetRequirement(req, hqOnly, 1) == 1, "all-of: the second name is still missing");
        Check(RequirementsMet(req, both, 3), "all names active: met");
    }

    // Uncounted names stop at the first empty one; empty requirements are met.
    {
        RawRequireKeys raw;
        Set(raw.requireName[0], "abhqcp");
        Set(raw.requireName[2], "abcafe");
        const Requirements req = ParseRequirements(raw);
        Check(req.count == 1, "uncounted names stop at the first gap");

        RawRequireKeys empty;
        const Requirements none = ParseRequirements(empty);
        Check(none.count == 0 && RequirementsMet(none, nullptr, 0), "no requirements: met");

        RawRequireKeys counted;
        Set(counted.requireCount, "99");
        Set(counted.requireName[0], "abhqcp");
        Set(counted.requireName[2], "abcafe");
        const Requirements gaps = ParseRequirements(counted);
        Check(gaps.count == 2, "counted names skip gaps; count clamped to 16");
    }

    // Provider activity.
    {
        Check(IsProviderActive(true, false, false), "unpowered building without requirePower is active");
        Check(!IsProviderActive(true, true, false), "requirePower needs power");
        Check(IsProviderActive(true, true, true), "powered building is active");
        Check(!IsProviderActive(false, false, true), "dead building is never active");
    }

    // Pilot trickle timer.
    {
        float timer = 0.0f;
        Check(PilotTrickleStep(timer, 4.0f, 10.0f, true, true) == 0, "no grant before the interval");
        Check(PilotTrickleStep(timer, 6.0f, 10.0f, true, true) == 1, "grant at the interval");
        Check(timer < 0.001f, "timer carries the remainder");
        PilotTrickleStep(timer, 5.0f, 10.0f, true, true);
        Check(PilotTrickleStep(timer, 1.0f, 10.0f, true, false) == 0 && timer == 0.0f,
              "no barracks: no grant and the interval restarts");
        PilotTrickleStep(timer, 5.0f, 10.0f, true, true);
        Check(PilotTrickleStep(timer, 1.0f, 10.0f, false, true) == 0 && timer == 0.0f,
              "inactive pad: no grant and the interval restarts");
        timer = 0.0f;
        Check(PilotTrickleStep(timer, 100.0f, 1.0f, true, true) == kMaxGrantsPerStep && timer == 0.0f,
              "a long step is capped and drops the backlog");
        timer = 0.0f;
        Check(PilotTrickleStep(timer, 0.0f, 1.0f, true, true) == 0, "zero dt grants nothing");
    }

    // Multiplayer gate.
    {
        Check(ShouldTechBuildingRun(false, false, false), "single player runs");
        Check(!ShouldTechBuildingRun(true, false, false), "network game is gated by default");
        Check(ShouldTechBuildingRun(true, true, false), "mission opt-in lifts the gate");
        Check(ShouldTechBuildingRun(true, false, true), "MpGateLiftActive lifts the gate");
    }

    return OpenShimTest::ExitCode();
}
