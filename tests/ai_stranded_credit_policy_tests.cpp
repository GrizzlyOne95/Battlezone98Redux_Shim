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

    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "ai_stranded_credit_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("ai_stranded_credit_policy_tests: all checks passed\n");
    return 0;
}
