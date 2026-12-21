// Tests for Smarter Scavengers scrap claims and drop-off choice
// (include/smart_scavenger_policy.h).

#include "smart_scavenger_policy.h"

#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::SmartScavengerPolicy;

namespace
{
    void TestClaimsKeepFirstClaimant()
    {
        ScrapClaims claims;
        claims.Refresh(100, 1, 2, 10.0f);
        claims.Refresh(100, 2, 2, 10.5f);
        Check(claims.ClaimedByOther(100, 2, 2, 10.6f), "second scavenger sees the first one's claim");
        Check(!claims.ClaimedByOther(100, 1, 2, 10.6f), "claimant does not penalise its own scrap");
        Check(claims.Penalty(100, 2, 2, 10.6f) == kClaimedScrapPenalty, "penalty for scrap held by a teammate");
    }

    void TestClaimsAreTeamScoped()
    {
        ScrapClaims claims;
        claims.Refresh(100, 1, 2, 10.0f);
        Check(!claims.ClaimedByOther(100, 2, 3, 10.5f), "another team ignores the claim");
        claims.Refresh(100, 2, 3, 10.5f);
        Check(claims.ClaimedByOther(100, 9, 3, 10.6f), "the rival team holds its own claim");
        Check(claims.ClaimedByOther(100, 8, 2, 10.6f), "and the first team keeps its claim too");
    }

    void TestClaimsLapse()
    {
        ScrapClaims claims;
        claims.Refresh(100, 1, 2, 10.0f);
        Check(!claims.ClaimedByOther(100, 2, 2, 10.0f + kClaimLifetimeSeconds + 0.01f),
              "claim lapses without refresh");
        claims.Refresh(100, 2, 2, 12.5f);
        Check(claims.ClaimedByOther(100, 1, 2, 12.6f), "a lapsed claim can be taken by another scavenger");
    }

    void TestSwitchReleasesOldClaim()
    {
        ScrapClaims claims;
        claims.Refresh(100, 1, 2, 10.0f);
        claims.Refresh(200, 1, 2, 10.5f);
        Check(!claims.ClaimedByOther(100, 2, 2, 10.6f), "switching scrap releases the old claim at once");
        Check(claims.ClaimedByOther(200, 2, 2, 10.6f), "and holds the new one");
    }

    void TestTaskTableShrinks()
    {
        ScrapClaims claims;
        claims.Refresh(100, 1, 2, 10.0f);
        claims.Refresh(100, 2, 2, 10.1f);
        Check(claims.TaskCount() == 2, "both tasks recorded");
        claims.Sweep(20.0f);
        Check(claims.TaskCount() == 0 && claims.Size() == 0, "sweep drops tasks whose claims are gone");
    }

    void TestPendingPick()
    {
        PendingPick p;
        p.handle = 42;
        p.until = 11.0f;
        int h = 0;
        Check(TakePending(p, 10.5f, h) && h == 42, "pending pick is used within its window");
        Check(!TakePending(p, 10.6f, h) && h == 0, "and only once");
        p.handle = 42;
        p.until = 11.0f;
        Check(!TakePending(p, 12.0f, h), "an old pending pick is dropped");
    }

    void TestSweepAndClear()
    {
        ScrapClaims claims;
        for (int i = 1; i <= 10; ++i)
            claims.Refresh(i, static_cast<uintptr_t>(i), 2, 1.0f);
        claims.Sweep(100.0f);
        Check(claims.Size() == 0, "sweep drops expired claims");
        claims.Refresh(5, 5, 2, 1.0f);
        claims.Clear();
        Check(claims.Size() == 0, "clear empties the table");
        claims.Refresh(0, 5, 2, 1.0f);
        Check(claims.Size() == 0, "handle 0 is never claimed");
    }

    Candidate Planned(float straight, float path, bool bad = false)
    {
        Candidate c;
        c.straight = straight;
        c.planned = true;
        c.pathLength = path;
        c.badPath = bad;
        return c;
    }

    void TestChooseKeepsStockUnlessClearlyShorter()
    {
        Candidate c[2] = { Planned(100.0f, 120.0f), Planned(110.0f, 115.0f) };
        Check(ChooseDropoff(c, 2, 0) == 0, "a few metres shorter keeps the stock pick");
        c[0] = Planned(100.0f, 400.0f);
        Check(ChooseDropoff(c, 2, 0) == 1, "a much shorter route wins");
    }

    void TestBadPathIsPenalisedNotRejected()
    {
        Candidate c[2] = { Planned(100.0f, 0.0f, true), Planned(200.0f, 220.0f) };
        Check(ChooseDropoff(c, 2, 0) == 1, "bad plan at 3x straight loses to a good 220 m route");
        c[1] = Planned(400.0f, 500.0f);
        Check(ChooseDropoff(c, 2, 0) == 0, "bad plan still beats a much longer good route");
    }

    void TestUnplannedNeverWins()
    {
        Candidate c[2] = { Planned(100.0f, 300.0f), Candidate{} };
        c[1].straight = 10.0f;
        Check(ChooseDropoff(c, 2, 0) == 0, "an unplanned candidate cannot win");
        Check(ChooseDropoff(nullptr, 0, -1) == -1, "no candidates keeps stock");
        Candidate none[1] = { Candidate{} };
        Check(ChooseDropoff(none, 1, 0) == -1, "nothing planned keeps stock");
    }

    void TestStockMissingTakesBest()
    {
        Candidate c[2] = { Planned(100.0f, 300.0f), Planned(150.0f, 160.0f) };
        Check(ChooseDropoff(c, 2, -1) == 1, "without a stock pick the shortest route wins");
    }

    void TestRouteNeverShorterThanStraight()
    {
        Check(RouteScore(Planned(100.0f, 50.0f)) == 100.0f, "route clamps up to straight");
    }

    void TestSort()
    {
        Candidate c[3];
        c[0].straight = 30.0f;
        c[1].straight = 10.0f;
        c[2].straight = 20.0f;
        SortByStraight(c, 3);
        Check(c[0].straight == 10.0f && c[1].straight == 20.0f && c[2].straight == 30.0f, "sorted nearest first");
    }

    void TestRecheck()
    {
        RecheckState s;
        Check(!RecheckDue(s, 10.0f, 500.0f), "first call only arms the timer");
        Check(!RecheckDue(s, 12.0f, 500.0f), "not due before the period");
        Check(RecheckDue(s, 10.0f + kRecheckSeconds, 500.0f), "due after the period");
        Check(!RecheckDue(s, 10.0f + 2.0f * kRecheckSeconds, 30.0f), "no recheck when nearly there");
    }
}

int main()
{
    TestClaimsKeepFirstClaimant();
    TestClaimsAreTeamScoped();
    TestClaimsLapse();
    TestSwitchReleasesOldClaim();
    TestTaskTableShrinks();
    TestPendingPick();
    TestSweepAndClear();
    TestChooseKeepsStockUnlessClearlyShorter();
    TestBadPathIsPenalisedNotRejected();
    TestUnplannedNeverWins();
    TestStockMissingTakesBest();
    TestRouteNeverShorterThanStraight();
    TestSort();
    TestRecheck();
    return OpenShimTest::ExitCode();
}
