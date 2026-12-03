#include "coop_production_sharing_policy.h"

#define CHECK_POLICY(condition) do { if (!(condition)) return __LINE__; } while (0)

int main()
{
    using namespace BZROpenShim::CoopProductionSharingPolicy;

    CHECK_POLICY(!CanActivate(false, true, true));
    CHECK_POLICY(!CanActivate(true, false, true));
    CHECK_POLICY(!CanActivate(true, true, false));
    CHECK_POLICY(CanActivate(true, true, true));

    CHECK_POLICY(!IsHumanTeam(0));
    CHECK_POLICY(IsHumanTeam(1));
    CHECK_POLICY(IsHumanTeam(4));
    CHECK_POLICY(!IsHumanTeam(5));

    const uint32_t alliedTeams = (1u << 1) | (1u << 2);
    CHECK_POLICY(AreMutuallyAllied(1, 2, alliedTeams, alliedTeams));
    CHECK_POLICY(!AreMutuallyAllied(1, 2, 1u << 2, 1u << 2));
    CHECK_POLICY(CanSelectAlliedProducer(true, true, 1, 2, alliedTeams, alliedTeams, true));
    CHECK_POLICY(!CanSelectAlliedProducer(false, true, 1, 2, alliedTeams, alliedTeams, true));
    CHECK_POLICY(!CanSelectAlliedProducer(true, false, 1, 2, alliedTeams, alliedTeams, true));
    CHECK_POLICY(!CanSelectAlliedProducer(true, true, 1, 2, alliedTeams, alliedTeams, false));
    CHECK_POLICY(!CanSelectAlliedProducer(true, true, 1, 5, alliedTeams, alliedTeams, true));
    CHECK_POLICY(!CanSelectAlliedProducer(true, true, 1, 2, 1u << 2, 1u << 2, true));
    CHECK_POLICY(!CanSelectAlliedProducer(true, true, 1, 1, alliedTeams, alliedTeams, true));
    return 0;
}
