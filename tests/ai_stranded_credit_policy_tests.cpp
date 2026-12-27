#include "ai_stranded_credit_policy.h"

#include <cstdio>
#include "test_check.h"

using OpenShimTest::Check;

using namespace BZROpenShim;
namespace P = AiStrandedCreditPolicy;

namespace
{
    P::Node MakeNode(int account, int cost, int remaining = 1)
    {
        P::Node n;
        n.remaining = remaining;
        n.account = account;
        n.cost = cost;
        return n;
    }

    int Sum(const int (&credit)[P::kAccounts], const P::Plan& plan, int from)
    {
        int s = 0;
        for (int a = from; a < P::kAccounts; ++a)
            s += credit[a] + plan.delta[a];
        return s;
    }

    void TestIdleAccountFundsStrandedNode()
    {
        int credit[P::kAccounts] = {};
        credit[1] = 40;   // wants met, stranded credit
        credit[2] = 30;   // pending node costing 60
        credit[0] = 70;   // total
        const P::Node nodes[] = { MakeNode(2, 60) };
        const P::Plan plan = P::Compute(credit, nodes, 1);
        Check(plan.moved == 30, "moves exactly the deficit");
        Check(plan.delta[1] == -30 && plan.delta[2] == 30, "donor gives, receiver gets the deficit");
        Check(plan.fromMask == (1u << 1) && plan.toMask == (1u << 2), "masks name the donor and receiver");
        Check(plan.delta[0] == 0, "the total (account 0) is never written");
        Check(Sum(credit, plan, 1) == 70, "the sum of accounts 1..31 is conserved");
    }

    void TestPendingAccountsNeverDonate()
    {
        int credit[P::kAccounts] = {};
        credit[3] = 500;  // pending but blocked elsewhere (already affordable)
        credit[4] = 10;   // pending, unaffordable
        const P::Node nodes[] = { MakeNode(3, 100), MakeNode(4, 50) };
        const P::Plan plan = P::Compute(credit, nodes, 2);
        Check(plan.moved == 0 && plan.fromMask == 0 && plan.toMask == 0,
              "an account with a pending node keeps its credit");
    }

    void TestOnlyFullyFundableNodesReceive()
    {
        int credit[P::kAccounts] = {};
        credit[1] = 25;
        credit[2] = 0;    // needs 100: pool of 25 cannot fund it, skipped
        credit[3] = 5;    // needs 20: funded
        const P::Node nodes[] = { MakeNode(2, 100), MakeNode(3, 20) };
        const P::Plan plan = P::Compute(credit, nodes, 2);
        Check(plan.delta[2] == 0, "a node the pool cannot fully fund gets nothing");
        Check(plan.delta[3] == 15 && plan.delta[1] == -15 && plan.moved == 15,
              "the next fundable node in list order is funded");
        Check(Sum(credit, plan, 1) == 30, "total conserved");
    }

    void TestRichestDonorFirstAcrossSeveral()
    {
        int credit[P::kAccounts] = {};
        credit[5] = 10;
        credit[6] = 30;
        credit[7] = 30;
        credit[8] = 0;
        const P::Node nodes[] = { MakeNode(8, 65) };
        const P::Plan plan = P::Compute(credit, nodes, 1);
        Check(plan.moved == 65 && plan.delta[8] == 65, "receiver gets the whole cost");
        Check(plan.delta[6] == -30 && plan.delta[7] == -30 && plan.delta[5] == -5,
              "richest donors drain first, ties to the lower account");
        for (int a = 1; a < P::kAccounts; ++a)
            Check(credit[a] + plan.delta[a] >= 0, "no account goes negative");
        Check(Sum(credit, plan, 1) == 70, "total conserved");
    }

    void TestIgnoredNodes()
    {
        int credit[P::kAccounts] = {};
        credit[1] = 1000;
        credit[0] = 1000;
        const P::Node nodes[] = {
            MakeNode(0, 50),                      // account 0 node: total pool, not ours
            MakeNode(2, 50, 0),                   // remaining 0: consumed
            MakeNode(3, P::kUnbuildableCost),     // unbuildable type
            MakeNode(4, 0),                       // no cost
            MakeNode(40, 50),                     // out-of-range account
        };
        const P::Plan plan = P::Compute(credit, nodes, 5);
        Check(plan.moved == 0 && plan.toMask == 0, "ignored nodes receive nothing");
        Check(plan.delta[0] == 0, "account 0 untouched");
    }

    void TestTwoNodesSameAccount()
    {
        int credit[P::kAccounts] = {};
        credit[1] = 100;
        credit[2] = 10;
        const P::Node nodes[] = { MakeNode(2, 30), MakeNode(2, 50) };
        const P::Plan plan = P::Compute(credit, nodes, 2);
        Check(plan.delta[2] == 70 && plan.moved == 70,
              "an account is funded for the summed cost of its pending nodes");
        Check(Sum(credit, plan, 1) == 110, "total conserved");
    }

    void TestRemainingUnitsAreSummed()
    {
        int credit[P::kAccounts] = {};
        credit[1] = 500;
        credit[2] = 10;
        const P::Node nodes[] = { MakeNode(2, 40, 3) };
        const P::Plan plan = P::Compute(credit, nodes, 1);
        Check(plan.delta[2] == 110 && plan.moved == 110, "remaining 3 x cost 40 is funded, less the 10 held");
        Check(Sum(credit, plan, 1) == 510, "total conserved");
    }

    void TestPartialUnitsOnlyWhole()
    {
        int credit[P::kAccounts] = {};
        credit[1] = 75;
        credit[2] = 0;
        const P::Node nodes[] = { MakeNode(2, 30, 5) };
        const P::Plan plan = P::Compute(credit, nodes, 1);
        Check(plan.delta[2] == 60 && plan.delta[1] == -60, "only whole units the pool covers are funded");
    }

    void TestSkippedNodeReservesNothing()
    {
        int credit[P::kAccounts] = {};
        credit[1] = 40;
        credit[2] = 0;
        const P::Node nodes[] = { MakeNode(2, 100), MakeNode(2, 30) };
        const P::Plan plan = P::Compute(credit, nodes, 2);
        Check(plan.delta[2] == 30 && plan.moved == 30, "an unfundable node does not block a cheaper one in its account");
    }

    void TestThrottle()
    {
        P::TeamClock clock;
        uint64_t t = 1000;
        Check(!P::OnPlannerTick(clock, t, false), "first tick never fires");
        // 59.5 s of 500 ms planner ticks without a purchase.
        for (int i = 0; i < 119; ++i)
            Check(!P::OnPlannerTick(clock, t += 500, false), "no move before 60 s of stall");
        Check(P::OnPlannerTick(clock, t += 500, false), "fires at 60 s of stall");
        P::OnMoved(clock);
        Check(!P::OnPlannerTick(clock, t += 500, false), "throttled right after a move");
        for (int i = 0; i < 118; ++i)
            P::OnPlannerTick(clock, t += 500, false);
        Check(P::OnPlannerTick(clock, t += 500, false), "fires again 60 s after the last move");
        P::OnMoved(clock);

        // A purchase resets the stall clock.
        for (int i = 0; i < 120; ++i)
            P::OnPlannerTick(clock, t += 500, false);
        Check(!P::OnPlannerTick(clock, t += 500, true), "a purchase resets the stall");
        Check(!P::OnPlannerTick(clock, t += 500, false), "stall restarts from zero");
    }

    void TestPauseDoesNotRunStallClock()
    {
        P::TeamClock clock;
        P::OnPlannerTick(clock, 0, false);
        // A ten-minute pause between two ticks counts as one capped gap.
        Check(!P::OnPlannerTick(clock, 600000, false), "a long gap counts as kMaxTickGapMs");
        Check(clock.stalledMs == P::kMaxTickGapMs, "gap capped");
    }

    void TestNoMoveLogIsChangeOnlyAndRateLimited()
    {
        P::NoMoveLog log;
        Check(P::ShouldLogNoMove(log, 60000, 1), "first no-move logs");
        Check(!P::ShouldLogNoMove(log, 60500, 1), "same reason next tick is silent");
        Check(!P::ShouldLogNoMove(log, 61000, 2), "a new reason within 60 s of the last line waits");
        Check(!P::ShouldLogNoMove(log, 600000, 1), "same reason stays silent later");
        Check(P::ShouldLogNoMove(log, 600500, 2), "a new reason 60 s after the last line logs");
        P::ClearNoMoveLog(log);
        Check(P::ShouldLogNoMove(log, 601000, 2), "after a purchase or move the next no-move logs");
    }

    void TestPilotGate()
    {
        Check(P::LacksPilots(1, 0), "no pilots: a one-pilot unit waits");
        Check(P::LacksPilots(3, 2), "too few pilots: waits");
        Check(!P::LacksPilots(1, 1), "exactly enough pilots: buys, as StartBuild does");
        Check(!P::LacksPilots(0, 0), "a unit without pilot cost is never held back");
        Check(!P::LacksPilots(0, -1), "no pilot cost, negative pool: still buys");
        {
            // Factory: ordered, deployed (the engine keeps ordered at 1), destroyed.
            P::OrderTrack t;
            Check(P::LostOrders(t, true, 0, 0, 1000) == 0, "nothing ordered");
            Check(P::LostOrders(t, true, 0, 1, 2000) == 0, "an order on its way is not lost");
            Check(P::LostOrders(t, true, 1, 1, 30000) == 1, "a finished building ends its order");
            Check(P::LostOrders(t, true, 0, 1, 60000) == 1, "destroyed: the old order does not hide the loss");
            Check(P::LostOrders(t, true, 0, 2, 61000) == 1, "the replacement is ordered once");
            Check(P::LostOrders(t, true, 1, 2, 90000) == 2, "the replacement finished");
            Check(P::LostOrders(t, true, 1, 1, 91000) == 1, "one of the two ended after all");
        }
        {
            // Two in flight; the first finishes and the counter repair ends its count.
            P::OrderTrack t;
            P::LostOrders(t, true, 0, 2, 1000);
            Check(P::LostOrders(t, true, 1, 2, 20000) == 1, "first of two finished");
            Check(P::LostOrders(t, true, 1, 1, 21000) == 0, "the second is still on its way");
            Check(P::LostOrders(t, true, 1, 1, 21000 + P::kLostBuildingOrderMs - 1) == 0, "a building gets longer");
            Check(P::LostOrders(t, true, 1, 1, 21000 + P::kLostBuildingOrderMs) == 1, "then it is lost");
            Check(P::LostOrders(t, true, 1, 0, 300000) == 0, "never more than the engine's count");
        }
        {
            // Unit: the engine ends the count itself, unless the producer died.
            P::OrderTrack t;
            P::LostOrders(t, false, 0, 1, 1000);
            Check(P::LostOrders(t, false, 1, 1, 5000) == 0, "a new unit does not end the next order");
            Check(P::LostOrders(t, false, 1, 1, 5000 + P::kLostOrderMs - 1) == 0, "still waiting");
            Check(P::LostOrders(t, false, 1, 1, 5000 + P::kLostOrderMs) == 1, "no change for too long: lost");
            Check(P::LostOrders(t, false, 1, 0, 200000) == 0, "count ended by the engine");
            Check(P::LostOrders(t, false, 1, 1, 100) == 0, "clock went back (new mission): start over");
        }
        Check(P::RowCount(4, false) == 4, "with pilots a row keeps its real count");
        Check(P::RowCount(4, true) + 1 > 1000, "without pilots the row does not hold back the plan");
    }

    void TestPilotShortNodeGetsNoCredit()
    {
        // The gate reports a unit the team has no pilots for as unbuildable.
        int credit[P::kAccounts] = { 40, 40 };
        P::Node nodes[2];
        nodes[0].remaining = 1;
        nodes[0].account = 2;
        nodes[0].cost = P::kUnbuildableCost;
        Check(P::Compute(credit, nodes, 1).moved == 0, "no credit moves to a pilot-short unit");

        // Its own account funds the barracks (account 3, cost 8) that brings pilots.
        int held[P::kAccounts] = { 20, 0, 18, 2 };
        nodes[1].remaining = 1;
        nodes[1].account = 3;
        nodes[1].cost = 8;
        const P::Plan plan = P::Compute(held, nodes, 2);
        Check(plan.moved == 6 && plan.delta[2] == -6 && plan.delta[3] == 6, "a pilot-short account funds the barracks");
        nodes[0].cost = 10;
        Check(P::Compute(held, nodes, 2).moved == 0, "with pilots back it keeps its credit");
    }
}

int main()
{
    TestIdleAccountFundsStrandedNode();
    TestPendingAccountsNeverDonate();
    TestOnlyFullyFundableNodesReceive();
    TestRichestDonorFirstAcrossSeveral();
    TestIgnoredNodes();
    TestTwoNodesSameAccount();
    TestRemainingUnitsAreSummed();
    TestPartialUnitsOnlyWhole();
    TestSkippedNodeReservesNothing();
    TestThrottle();
    TestPauseDoesNotRunStallClock();
    TestNoMoveLogIsChangeOnlyAndRateLimited();
    TestPilotGate();
    TestPilotShortNodeGetsNoCredit();

    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "ai_stranded_credit_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("ai_stranded_credit_policy_tests: all checks passed\n");
    return 0;
}
