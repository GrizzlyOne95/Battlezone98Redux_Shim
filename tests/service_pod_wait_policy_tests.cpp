#include "service_pod_wait_policy.h"

#include <cstdio>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::ServicePodWaitPolicy;

namespace
{
    void TestWaitAction()
    {
        Check(DecideWaitAction(false, kStateRepair, 0, 0) == WaitAction::Stock,
              "an unrecognised task/process pair keeps the stock spin");
        Check(DecideWaitAction(true, kStateIdle, 0, 0) == WaitAction::Stock,
              "outside the repair/reload states the stock task runs");
        Check(DecideWaitAction(true, kStateRepair, 0, 0x1234) == WaitAction::Hold,
              "waiting for a busy armory: hold still, no spin");
        Check(DecideWaitAction(true, kStateReload, 0, 0x1234) == WaitAction::Hold,
              "reload waits hold too");
        Check(DecideWaitAction(true, kStateRepair, 0, 0) == WaitAction::Release,
              "request sent (armory handle cleared): release the unit");
        Check(DecideWaitAction(true, kStateReload, kStateIdle, 0) == WaitAction::Hold,
              "a state already leaving this tick is not released twice");
        Check(PodSigForState(kStateRepair) == kSigRepairKit && PodSigForState(kStateReload) == kSigAmmo,
              "repair waits for RKIT, reload for AMMO");
    }

    void TestOrderOwnership()
    {
        Check(OrderStillOurs(kCmdGetRepair, 0, kCmdNone, kCmdGetRepair, 0),
              "still on the released service order");
        Check(OrderStillOurs(kCmdNone, 0, kCmdNone, kCmdGetRepair, 0), "idle is ours");
        Check(OrderStillOurs(kCmdFollow, 7, kCmdNone, kCmdFollow, 7),
              "auto-resupply: the kept Follow order is ours");
        Check(!OrderStillOurs(kCmdFollow, 8, kCmdNone, kCmdFollow, 7),
              "a Follow on a different target is the player's");
        Check(!OrderStillOurs(kCmdGo, 0, kCmdNone, kCmdGetRepair, 0), "a new Go order is the player's");
        Check(!OrderStillOurs(kCmdNone, 0, kCmdGo, kCmdGetRepair, 0), "a queued order is the player's");
        Check(OrderStillOurs(kCmdFollow, 7, kCmdGo, kCmdGo, 0),
              "our own Go, still pending in the sim, is ours");
        Check(!OrderStillOurs(kCmdDefend, 7, kCmdNone, kCmdFollow, 7), "a changed standing order is the player's");
        Check(IsRestorableOrder(kCmdFollow) && IsRestorableOrder(kCmdDefend) && !IsRestorableOrder(kCmdGo) &&
                  !IsRestorableOrder(kCmdNone),
              "only Follow and Defend are given back");
    }

    void TestDistances()
    {
        Check(PodMatchesLanding(10.0f, 10.0f, 0.0f, 0.0f), "a pod 14 m from the landing point matches");
        Check(!PodMatchesLanding(40.0f, 0.0f, 0.0f, 0.0f), "a pod 40 m away is someone else's");
        Check(UnitCloseEnough(100.0f, 0.0f, 0.0f, 0.0f) && !UnitCloseEnough(130.0f, 0.0f, 0.0f, 0.0f),
              "units that wandered off past 120 m are not called back");
        Check(kUnitSearchRadius >= kMaxUnitDrift + kPickupRadius,
              "the pod search reaches every pod a callable unit may take");
        Check(PodLanded(12.0f, 10.0f) && !PodLanded(40.0f, 10.0f), "a pod still high in the air is not driven to");
        Check(ArrivedAt(5.0f, 5.0f, 0.0f, 0.0f) && !ArrivedAt(50.0f, 0.0f, 0.0f, 0.0f),
              "a unit far from the Go target was moved by the player");
    }

    void TestTable()
    {
        PendingTable table;
        for (uint32_t i = 0; i < static_cast<uint32_t>(kPendingCapacity); ++i)
        {
            Pending& p = table.Upsert(100 + i);
            p.since = 10.0f + static_cast<float>(i);
        }
        Check(table.count == kPendingCapacity, "the table fills");
        Pending& extra = table.Upsert(9999);
        extra.since = 5000.0f;
        Check(table.count == kPendingCapacity && table.Find(100) == nullptr && table.Find(9999) != nullptr,
              "a full table evicts the oldest entry");
        Pending& again = table.Upsert(9999);
        Check(&again == table.Find(9999) && table.count == kPendingCapacity, "upsert reuses the unit's entry");
        const int before = table.count;
        table.RemoveAt(0);
        Check(table.count == before - 1, "remove drops one entry");

        Pending waiting;
        waiting.since = 100.0f;
        Check(!Expired(waiting, 100.0f + kPendingTimeoutSeconds - 1.0f) &&
                  Expired(waiting, 100.0f + kPendingTimeoutSeconds),
              "a pod that never lands times out");
        Check(Expired(waiting, 50.0f), "a game clock that went backwards (new mission) drops the entry");
        Pending driving;
        driving.since = 100.0f;
        driving.phase = Phase::Driving;
        Check(Expired(driving, 100.0f + kPickupTimeoutSeconds), "a drive that never reaches the pod times out sooner");
        Check(LimitRelease(WaitAction::Release, true) == WaitAction::Release &&
                  LimitRelease(WaitAction::Release, false) == WaitAction::Hold &&
                  LimitRelease(WaitAction::Hold, false) == WaitAction::Hold,
              "only the player's own team is released; AI teams just stop spinning");
    }
}

int main()
{
    TestWaitAction();
    TestOrderOwnership();
    TestDistances();
    TestTable();
    if (OpenShimTest::FailureCount() != 0)
    {
        std::fprintf(stderr, "service_pod_wait_policy_tests: %d check(s) failed\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("service_pod_wait_policy_tests: all checks passed\n");
    return 0;
}
