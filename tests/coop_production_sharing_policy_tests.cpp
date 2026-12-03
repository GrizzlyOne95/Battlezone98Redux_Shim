#include "coop_production_sharing_policy.h"

#include <cassert>

int main()
{
    using namespace BZROpenShim::CoopProductionSharingPolicy;

    assert(!IsHumanTeam(0));
    assert(IsHumanTeam(1));
    assert(IsHumanTeam(4));
    assert(!IsHumanTeam(5));

    assert(TeamsCanShareProduction(1, 2, true));
    assert(TeamsCanShareProduction(4, 1, true));
    assert(!TeamsCanShareProduction(1, 5, true));
    assert(!TeamsCanShareProduction(5, 1, true));
    assert(!TeamsCanShareProduction(1, 2, false));
    return 0;
}
