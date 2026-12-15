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
        Check(OrderStillOurs(kCmdGetRepair, kCmdNone, kCmdGetRepair),
              "still on the released service order");
        Check(OrderStillOurs(kCmdNone, kCmdNone, kCmdGetRepair), "idle is ours");
        Check(OrderStillOurs(kCmdFollow, kCmdNone, kCmdFollow),
              "auto-resupply: the kept Follow order is ours");
        Check(!OrderStillOurs(kCmdGo, kCmdNone, kCmdGetRepair), "a new Go order is the player's");
        Check(!OrderStillOurs(kCmdNone, kCmdGo, kCmdGetRepair), "a queued order is the player's");
        Check(!OrderStillOurs(kCmdDefend, kCmdNone, kCmdFollow), "a changed standing order is the player's");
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
    }

    void TestTable()
    {
        PendingTable table;
        for (uint32_t i = 0; i < static_cast<uint32_t>(kPendingCapacity); ++i)
        {
            Pending& p = table.Upsert(100 + i);
            p.sinceMs = 1000 + i;
        }
        Check(table.count == kPendingCapacity, "the table fills");
        Pending& extra = table.Upsert(9999);
        extra.sinceMs = 50000;
        Check(table.count == kPendingCapacity && table.Find(100) == nullptr && table.Find(9999) != nullptr,
              "a full table evicts the oldest entry");
        Pending& again = table.Upsert(9999);
        Check(&again == table.Find(9999) && table.count == kPendingCapacity, "upsert reuses the unit's entry");
        const int before = table.count;
        table.RemoveAt(0);
        Check(table.count == before - 1, "remove drops one entry");

        Pending waiting;
        waiting.sinceMs = 0;
        Check(!Expired(waiting, kPendingTimeoutMs - 1) && Expired(waiting, kPendingTimeoutMs),
              "a pod that never lands times out");
        Pending driving;
        driving.phase = Phase::Driving;
        Check(Expired(driving, kPickupTimeoutMs), "a drive that never reaches the pod times out sooner");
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
