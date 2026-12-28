#include "tug_pickup_policy.h"

#include <cstdio>
#include "test_check.h"

using OpenShimTest::Check;

using namespace BZROpenShim;
namespace P = TugPickupPolicy;

namespace
{
    // A query the option turns into CMD_PICKUP.
    P::Query Allowed()
    {
        P::Query q;
        q.stockCommand = P::kCmdFollow;
        q.optionOn = true;
        q.singlePlayer = true;
        q.readOk = true;
        q.tugHasCargo = false;
        q.tugTeam = 1;
        q.targetTeam = 1;
        q.userTeam = 1;
        q.targetIsUser = false;
        q.targetIsTug = false;
        q.targetSig = 0x54414E4Bu;  // any non-person signature
        q.targetCategory = P::kCraftCategoryA;
        q.targetHasAiProcess = true;
        q.targetIsCargo = false;
        q.targetDeployState = 0;
        q.tugIsCargo = false;
        return q;
    }

    P::CarriedQuery Held()
    {
        P::CarriedQuery q;
        q.optionOn = true;
        q.singlePlayer = true;
        q.readOk = true;
        q.craftIsUser = false;
        q.processIsCrafts = true;
        q.carrierIsTug = true;
        q.carrierHoldsCraft = true;
        q.carrierTeam = 1;
        q.userTeam = 1;
        return q;
    }

    void TestAllowed()
    {
        Check(P::PilotedPickupAllowed(Allowed()), "piloted own-team craft: pickup");
        Check(P::Decide(Allowed()) == P::kCmdPickup, "decide returns CMD_PICKUP");
        P::Query q = Allowed();
        q.targetCategory = P::kCraftCategoryB;
        Check(P::Decide(q) == P::kCmdPickup, "category 6 too");
        q = Allowed();
        q.tugTeam = q.targetTeam = q.userTeam = 3;
        Check(P::Decide(q) == P::kCmdPickup, "any player team");
    }

    void TestDefaultQueryIsStock()
    {
        P::Query q;
        q.stockCommand = P::kCmdFollow;
        Check(P::Decide(q) == P::kCmdFollow, "default query keeps stock");
    }

    void TestStockResultKept()
    {
        for (int cmd : { 0, 3, 4, 7, 8, 9 })
        {
            P::Query q = Allowed();
            q.stockCommand = cmd;
            Check(P::Decide(q) == cmd, "only CMD_FOLLOW is ever changed");
        }
    }

    void TestGates()
    {
        P::Query q = Allowed();
        q.optionOn = false;
        Check(P::Decide(q) == P::kCmdFollow, "option off");
        q = Allowed();
        q.singlePlayer = false;
        Check(P::Decide(q) == P::kCmdFollow, "network game");
        q = Allowed();
        q.readOk = false;
        Check(P::Decide(q) == P::kCmdFollow, "a faulted read fails closed");
    }

    void TestTargets()
    {
        P::Query q = Allowed();
        q.tugHasCargo = true;
        Check(P::Decide(q) == P::kCmdFollow, "tug already carries something");
        q = Allowed();
        q.targetIsUser = true;
        Check(P::Decide(q) == P::kCmdFollow, "the player's own craft");
        q = Allowed();
        q.targetIsTug = true;
        Check(P::Decide(q) == P::kCmdFollow, "the tug itself");
        q = Allowed();
        q.targetTeam = 2;
        Check(P::Decide(q) == P::kCmdFollow, "an allied team's craft");
        q = Allowed();
        q.tugTeam = q.targetTeam = 2;
        Check(P::Decide(q) == P::kCmdFollow, "an AI team's tug");
        q = Allowed();
        q.tugTeam = q.targetTeam = q.userTeam = 0;
        Check(P::Decide(q) == P::kCmdFollow, "team 0");
        q = Allowed();
        q.targetSig = P::kSigPerson;
        Check(P::Decide(q) == P::kCmdFollow, "a pilot or soldier");
        for (int category : { 0, 2, 3, 4, 5, 7 })
        {
            q = Allowed();
            q.targetCategory = category;
            Check(P::Decide(q) == P::kCmdFollow, "categories stock never picks up");
        }
        q = Allowed();
        q.targetHasAiProcess = false;
        Check(P::Decide(q) == P::kCmdFollow, "an empty craft is stock's own case");
        q = Allowed();
        q.targetIsCargo = true;
        Check(P::Decide(q) == P::kCmdFollow, "already carried by a tug");
        q = Allowed();
        q.tugIsCargo = true;
        Check(P::Decide(q) == P::kCmdFollow, "the tug is itself carried");
        for (int state : { 1, 2, 3 })
        {
            q = Allowed();
            q.targetDeployState = state;
            Check(P::Decide(q) == P::kCmdFollow, "deployed or changing");
        }
    }

    void TestCarriedAi()
    {
        Check(!P::CarriedAiHeld(P::CarriedQuery{}), "default: AI runs");
        Check(P::CarriedAiHeld(Held()), "carried by the player's tug: held");
        P::CarriedQuery q = Held();
        q.optionOn = false;
        Check(!P::CarriedAiHeld(q), "option off");
        q = Held();
        q.singlePlayer = false;
        Check(!P::CarriedAiHeld(q), "network game");
        q = Held();
        q.readOk = false;
        Check(!P::CarriedAiHeld(q), "faulted read");
        q = Held();
        q.craftIsUser = true;
        Check(!P::CarriedAiHeld(q), "the player's own craft");
        q = Held();
        q.processIsCrafts = false;
        Check(!P::CarriedAiHeld(q), "another object's process");
        q = Held();
        q.carrierIsTug = false;
        Check(!P::CarriedAiHeld(q), "carrier is not a tug");
        q = Held();
        q.carrierHoldsCraft = false;
        Check(!P::CarriedAiHeld(q), "dropped");
        q = Held();
        q.carrierTeam = 2;
        Check(!P::CarriedAiHeld(q), "an AI team's tug");
        q = Held();
        q.carrierTeam = q.userTeam = 0;
        Check(!P::CarriedAiHeld(q), "team 0");
    }

    void TestTuggableBuildings()
    {
        namespace B = TuggableBuildingPolicy;
        // Single player: `tuggable = 1` alone is enough, as before.
        Check(B::OpenShimSetsHitch(true, false, true), "SP: tuggable");
        Check(B::OpenShimSetsHitch(true, true, true), "SP: tuggable + MP key");
        // Network game: only with the extra ODF key.
        Check(!B::OpenShimSetsHitch(true, false, false), "MP: tuggable alone is not enough");
        Check(B::OpenShimSetsHitch(true, true, false), "MP: tuggableInMultiplayer allows it");
        // The MP key never makes an ODF tuggable by itself.
        Check(!B::OpenShimSetsHitch(false, true, false), "MP: MP key without tuggable");
        Check(!B::OpenShimSetsHitch(false, true, true), "SP: MP key without tuggable");
        Check(!B::OpenShimSetsHitch(false, false, true), "SP: neither key");
        Check(!B::OpenShimSetsHitch(false, false, false), "MP: neither key");
    }
}

int main()
{
    TestAllowed();
    TestDefaultQueryIsStock();
    TestStockResultKept();
    TestGates();
    TestTargets();
    TestCarriedAi();
    TestTuggableBuildings();
    if (OpenShimTest::ExitCode() != 0)
        return 1;
    std::printf("tug_pickup_policy_tests: all checks passed\n");
    return 0;
}
