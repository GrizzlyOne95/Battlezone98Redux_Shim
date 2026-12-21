#include "coop_production_sharing_policy.h"

#include <limits>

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
    CHECK_POLICY(NetMessageLength(kNetPool) == 56);
    CHECK_POLICY(NetMessageLength(kNetDelta) == 28);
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
    CHECK_POLICY(NetMessageLength(kNetBuildState) == 20);
    CHECK_POLICY(AcceptNetMessage(kNetBuildState, true, false));  // a guest's own producer
    CHECK_POLICY(AcceptNetMessage(kNetBuildState, false, true));  // the host's producer
    CHECK_POLICY(AcceptNetMessage(kNetBuildState, false, false)); // another guest's producer

    // Build effects on remote producers: owner side.
    CHECK_POLICY(!ShouldSendBuildState(false, 0, 0, 0.0f, 0.0f, 100, 0));        // idle, unknown
    CHECK_POLICY(ShouldSendBuildState(false, 0, 0x500000, 0.0f, 8.0f, 100, 0));  // a build starts
    CHECK_POLICY(ShouldSendBuildState(true, 0x500000, 0, 1.0f, 0.0f, 100, 5000)); // finished
    CHECK_POLICY(ShouldSendBuildState(true, 0x500000, 0x600000, 4.0f, 9.0f, 100, 5000)); // switched
    CHECK_POLICY(!ShouldSendBuildState(true, 0x500000, 0x500000, 4.0f, 3.8f, 100, 5000)); // running
    CHECK_POLICY(ShouldSendBuildState(true, 0x500000, 0x500000, 4.0f, 3.8f, 5000, 5000)); // heartbeat
    CHECK_POLICY(ShouldSendBuildState(true, 0x500000, 0x500000, 0.1f, 8.0f, 100, 5000)); // same class again
    CHECK_POLICY(!ShouldSendBuildState(true, 0, 0, 0.0f, 0.0f, 9000, 5000));      // idle: no heartbeat

    // Receiver side.
    CHECK_POLICY(ClampMirroredBuildTime(4.5f) == 4.5f);
    CHECK_POLICY(ClampMirroredBuildTime(-1.0f) == 0.0f);
    CHECK_POLICY(ClampMirroredBuildTime(0.0f) == 0.0f);
    CHECK_POLICY(ClampMirroredBuildTime(1.0e9f) == kMaxMirroredBuildTime);
    const float notANumber = std::numeric_limits<float>::quiet_NaN();
    CHECK_POLICY(ClampMirroredBuildTime(notANumber) == 0.0f);
    CHECK_POLICY(AcceptBuildState(true, true, 3, 3));
    CHECK_POLICY(!AcceptBuildState(false, true, 3, 3)); // no finish guard: never
    CHECK_POLICY(!AcceptBuildState(true, false, 3, 3)); // our own producer
    CHECK_POLICY(!AcceptBuildState(true, true, 3, 4));  // the sender does not own it
    CHECK_POLICY(!AcceptBuildState(true, true, 0, 0));  // owner unknown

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
    CHECK_POLICY(ClampDelta(-5, INT32_MIN + 1) == 0); // no signed overflow

    // One source per team: the host drops its copy of a guest team's change.
    CHECK_POLICY(HostDiscardsTeamChange(true, 2, 1));
    CHECK_POLICY(!HostDiscardsTeamChange(true, 1, 1));  // Team 1 is the host's
    CHECK_POLICY(!HostDiscardsTeamChange(false, 2, 2)); // a guest keeps its own
    CHECK_POLICY(!HostDiscardsTeamChange(true, 6, 1));  // not a human team

    {
        InFlightDeltas inFlight;
        ResourceDelta spend{};
        spend.scrap = -20;
        ResourceDelta income{};
        income.scrap = 5;
        income.maxScrap = 10;
        CHECK_POLICY(inFlight.Push(1, spend));
        CHECK_POLICY(inFlight.Push(2, income));
        CHECK_POLICY(inFlight.Sum().scrap == -15 && inFlight.Sum().maxScrap == 10);
        inFlight.Ack(0); // a pool from before either arrived
        CHECK_POLICY(inFlight.count == 2);
        inFlight.Ack(1); // the spend is in the pool now
        CHECK_POLICY(inFlight.count == 1 && inFlight.Sum().scrap == 5);
        inFlight.Ack(7);
        CHECK_POLICY(inFlight.count == 0 && inFlight.Sum().IsZero());
        for (uint32_t i = 0; i < InFlightDeltas::kCapacity; ++i)
            CHECK_POLICY(inFlight.Push(i + 1, spend));
        CHECK_POLICY(!inFlight.Push(99, spend));
    }

    {
        AckTable acks;
        acks.Record(0xAAAA, 3);
        acks.Record(0xBBBB, 1);
        acks.Record(0xAAAA, 4);
        acks.Record(0xAAAA, 2); // never moves back
        CHECK_POLICY(AckTable::Find(acks.key, acks.seq, kMaxAcks, 0xAAAA) == 4);
        CHECK_POLICY(AckTable::Find(acks.key, acks.seq, kMaxAcks, 0xBBBB) == 1);
        CHECK_POLICY(AckTable::Find(acks.key, acks.seq, kMaxAcks, 0xCCCC) == 0);
        CHECK_POLICY(AckTable::Find(acks.key, acks.seq, 1, 0xBBBB) == 0); // count bounds the search
        acks.Record(0, 9); // key 0 is never recorded
        CHECK_POLICY(AckTable::Find(acks.key, acks.seq, kMaxAcks, 0) == 0);
        acks.Record(0xC1, 1);
        acks.Record(0xC2, 1);
        acks.Record(0xC3, 7); // full: evicts the least recently used (0xBBBB)
        CHECK_POLICY(AckTable::Find(acks.key, acks.seq, kMaxAcks, 0xBBBB) == 0);
        CHECK_POLICY(AckTable::Find(acks.key, acks.seq, kMaxAcks, 0xC3) == 7);
        CHECK_POLICY(AckTable::Find(acks.key, acks.seq, kMaxAcks, 0xAAAA) == 4);
    }
    return 0;
}
