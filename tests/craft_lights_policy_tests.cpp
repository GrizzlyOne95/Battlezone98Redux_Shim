// craft_lights_policy_tests.cpp
//
// Pins the rule of [Graphics] CraftLights (include/craft_lights_policy.h,
// issue #1592): which craft go dark, and which material schemes carry the
// lights.

#include "craft_lights_policy.h"

#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::CraftLightsPolicy;
namespace Tug = BZROpenShim::TugPickupPolicy;

namespace
{
    Query EmptyCraft()
    {
        Query q;
        q.optionOn = true;
        q.singlePlayer = true;
        q.readOk = true;
        q.classSig = 0x43524146u;  // not a person
        q.classCategory = Tug::kCraftCategoryA;
        q.hasAiProcess = false;
        q.isUser = false;
        return q;
    }

    void Rule()
    {
        Check(!ShowsEmpty(Query{}), "defaults: nothing goes dark");
        Check(ShowsEmpty(EmptyCraft()), "an empty craft goes dark");
        Query q = EmptyCraft();
        q.classCategory = Tug::kCraftCategoryB;
        Check(ShowsEmpty(q), "the second craft category too");

        q = EmptyCraft();
        q.optionOn = false;
        Check(!ShowsEmpty(q), "option off: nothing");
        q = EmptyCraft();
        q.singlePlayer = false;
        Check(!ShowsEmpty(q), "network game: nothing");
        q = EmptyCraft();
        q.readOk = false;
        Check(!ShowsEmpty(q), "a failed read: nothing");
        q = EmptyCraft();
        q.hasAiProcess = true;
        Check(!ShowsEmpty(q), "a piloted craft keeps its lights");
        q = EmptyCraft();
        q.isUser = true;
        Check(!ShowsEmpty(q), "the player's own craft keeps its lights");
        q = EmptyCraft();
        q.classSig = Tug::kSigPerson;
        Check(!ShowsEmpty(q), "a person is not a craft");
        for (int category : { 0, 2, 3, 4, 5, 7, 8, -1 })
        {
            q = EmptyCraft();
            q.classCategory = category;
            Check(!ShowsEmpty(q), "buildings and other categories are left alone");
        }
    }

    void Schemes()
    {
        Check(IsLightsScheme("en-high") && IsLightsScheme("en-high-pssm") && IsLightsScheme("en-medium") &&
              IsLightsScheme("en-lowest-noshadow") && IsLightsScheme("glow"), "DX11 Enhanced passes and the glow pass");
        Check(!IsLightsScheme("og-high") && !IsLightsScheme("high") && !IsLightsScheme("") &&
              !IsLightsScheme("glowing") && !IsLightsScheme("en"), "Stock, Retro and others are left alone");
    }
}

int main()
{
    Rule();
    Schemes();
    return OpenShimTest::ExitCode();
}
