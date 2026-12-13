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

    CHECK_POLICY(NetMessageLength(kNetBuild) == 16);
    CHECK_POLICY(NetMessageLength(kNetPool) == 20);
    CHECK_POLICY(NetMessageLength(kNetDelta) == 20);
    CHECK_POLICY(NetMessageLength(0) == 0);
    CHECK_POLICY(NetMessageLength(9) == 0);

    CHECK_POLICY(AcceptNetMessage(kNetBuild, true, false));
    CHECK_POLICY(AcceptNetMessage(kNetBuild, false, true));
    CHECK_POLICY(AcceptNetMessage(kNetPool, false, true));
    CHECK_POLICY(!AcceptNetMessage(kNetPool, false, false)); // a guest cannot set the pool
    CHECK_POLICY(!AcceptNetMessage(kNetPool, true, false));
    CHECK_POLICY(AcceptNetMessage(kNetDelta, true, false));
    CHECK_POLICY(!AcceptNetMessage(kNetDelta, false, false)); // only the host applies deltas
    CHECK_POLICY(!AcceptNetMessage(kNetDelta, true, true));
    CHECK_POLICY(!AcceptNetMessage(7, true, false));

    CHECK_POLICY(ShouldForwardGuestChange(false, 2, 2));
    CHECK_POLICY(!ShouldForwardGuestChange(true, 2, 2));  // the host owns the pool
    CHECK_POLICY(!ShouldForwardGuestChange(false, 1, 1)); // Team 1 changes on the host
    CHECK_POLICY(!ShouldForwardGuestChange(false, 3, 2)); // another guest's team
    CHECK_POLICY(!ShouldForwardGuestChange(false, 5, 5)); // not a human team

    CHECK_POLICY(ClampDelta(10, -4) == -4);
    CHECK_POLICY(ClampDelta(10, -15) == -10);
    CHECK_POLICY(ClampDelta(0, -5) == 0);
    CHECK_POLICY(ClampDelta(-3, -5) == 0);
    CHECK_POLICY(ClampDelta(10, 7) == 7);
    return 0;
}
