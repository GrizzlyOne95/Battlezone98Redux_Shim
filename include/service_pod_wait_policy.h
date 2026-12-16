#pragma once
// service_pod_wait_policy.h
// BZR Open Shim - [Gameplay] PodWaitFix: pure rules (no engine access).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Stock Get Repair / Get Reload for an undeployed unit (UnitProcess states 10
// and 11, GOG 2.2.301 InitRepair 0x005FBCE0 / DoRepair 0x005FC040 and
// InitReload 0x005FC2B0 / DoReload 0x005FC5F0) with an Armory and no repair or
// supply depot within 300 m runs SitSpinTask: every tick it writes steer 0.5
// and throttle 0 into the craft's controls (SitSpinTask::DoState 0x00608790),
// so the unit turns in place and does nothing else until a pod lands within
// 5.5 m of it (the engine compares its 30.0f with a squared distance; then GoGet drives it in). The Armory aims the pod at the unit's
// position at the moment it takes the request, so that spot is the landing
// point; the wait can last a minute or more.
//
// With PodWaitFix on:
//   * while the Armory is still busy (the request is not sent yet) the unit
//     holds still without spinning;
//   * once the request is sent the unit leaves the service state and is free
//     (it fights, and takes new orders) while the pod is in the air; the
//     landing point is remembered;
//   * when a matching pod is on the ground within kPickupRadius of the
//     landing point and the unit is near and has no new order, the unit is
//     sent onto the pod (AiCommand 3, go to the pod's position);
//   * units whose pod came from RtsAutoResupply's direct Armory request keep a
//     standing Follow or Defend order: it is given back after the pickup.
// A player order given at any point wins: the entry is dropped.

#include <cstdint>

namespace BZROpenShim
{
    namespace ServicePodWaitPolicy
    {
        // UnitProcess states (process +0x1C current, +0x20 next).
        constexpr int kStateIdle = 3; // the state every stock "done" path sets
        constexpr int kStateRepair = 10;
        constexpr int kStateReload = 11;

        // AiCommand ids.
        constexpr int kCmdNone = 0;
        constexpr int kCmdSelect = 1;
        constexpr int kCmdStop = 2;
        constexpr int kCmdGo = 3;
        constexpr int kCmdFollow = 5;
        constexpr int kCmdGetRepair = 10;
        constexpr int kCmdGetReload = 11;
        constexpr int kCmdDefend = 15;

        // Pod class signatures (class +0x14), the ones DoRepair / DoReload
        // search for: 'RKIT' and 'AMMO'.
        constexpr uint32_t kSigRepairKit = 0x524B4954u;
        constexpr uint32_t kSigAmmo = 0x414D4D4Fu;

        constexpr float kPickupRadius = 30.0f;      // how far from the request spot a pod still counts as this unit's
        constexpr float kMaxUnitDrift = 120.0f;     // a unit farther than this from the landing point is not called back
        constexpr float kUnitSearchRadius = kMaxUnitDrift + kPickupRadius; // covers every pod a callable unit can take
        constexpr float kLandedHeight = 8.0f;       // estimate: a pod higher than this above the request spot is still flying
        constexpr float kArrivedRadius = 20.0f;     // estimate: the unit reached the pod spot (else the player moved it)
        // Game seconds, so a pause or a slowed game does not run them down.
        constexpr float kPendingTimeoutSeconds = 240.0f; // estimate: no pod by then = none coming
        constexpr float kPickupTimeoutSeconds = 45.0f;   // estimate: drive onto the pod by then

        inline bool IsRepairState(int state) { return state == kStateRepair; }
        inline bool IsServiceState(int state) { return state == kStateRepair || state == kStateReload; }
        inline uint32_t PodSigForState(int state) { return state == kStateRepair ? kSigRepairKit : kSigAmmo; }

        // What the SitSpinTask hook does this tick. `process*` fields are
        // read from the unit's AI process after the stock task ran.
        enum class WaitAction
        {
            Stock,   // not a service wait we recognise: leave the stock spin
            Hold,    // waiting for a busy Armory: steer 0, no spin
            Release, // the request is sent: leave the state, remember the spot
        };

        inline WaitAction DecideWaitAction(bool identityOk, int state, int nextState, uint32_t targetHandle)
        {
            if (!identityOk || !IsServiceState(state))
                return WaitAction::Stock;
            if (nextState != 0)
                return WaitAction::Hold; // already leaving this tick; just do not spin
            // DoRepair/DoReload keep the Armory's handle in +0x3C until the
            // request is made, then clear it and look for the pod.
            return targetHandle == 0 ? WaitAction::Release : WaitAction::Hold;
        }

        // The unit's order state still belongs to the pickup: the service
        // order it was released from (stock path), or no order, or (for an
        // auto-resupply pod) the standing order it kept.
        inline bool IsIdleWhat(int what) { return what == kCmdNone || what == kCmdSelect || what == kCmdStop; }

        // Standing orders given back after an auto-resupply pickup.
        inline bool IsRestorableOrder(int what) { return what == kCmdFollow || what == kCmdDefend; }

        // A pending order equal to the one we just issued is ours (the sim has
        // not consumed it yet); a kept Follow/Defend must still name the same
        // target. Anything else is a new order from the player or a script.
        inline bool OrderStillOurs(int currentWhat, uint32_t currentWho, int pendingWhat, int releasedWhat,
                                   uint32_t releasedWho)
        {
            if (pendingWhat != kCmdNone && pendingWhat != kCmdSelect)
                return pendingWhat == releasedWhat; // ours, issued but not yet taken by the sim
            if (IsIdleWhat(currentWhat))
                return true;
            if (currentWhat != releasedWhat)
                return false;
            return !IsRestorableOrder(releasedWhat) || currentWho == releasedWho;
        }

        inline float DistSq2D(float ax, float az, float bx, float bz)
        {
            const float dx = ax - bx;
            const float dz = az - bz;
            return dx * dx + dz * dz;
        }

        inline bool PodMatchesLanding(float podX, float podZ, float landX, float landZ)
        {
            return DistSq2D(podX, podZ, landX, landZ) <= kPickupRadius * kPickupRadius;
        }

        inline bool UnitCloseEnough(float unitX, float unitZ, float landX, float landZ)
        {
            return DistSq2D(unitX, unitZ, landX, landZ) <= kMaxUnitDrift * kMaxUnitDrift;
        }

        inline bool PodLanded(float podY, float landY) { return podY - landY <= kLandedHeight; }

        inline bool ArrivedAt(float unitX, float unitZ, float goX, float goZ)
        {
            return DistSq2D(unitX, unitZ, goX, goZ) <= kArrivedRadius * kArrivedRadius;
        }

        enum class Phase : uint8_t
        {
            Waiting, // pod in the air
            Driving, // sent onto the pod
        };

        struct Pending
        {
            uint32_t handle = 0;
            uint32_t podSig = 0;
            float landX = 0.0f;
            float landY = 0.0f;
            float landZ = 0.0f;
            float goX = 0.0f;         // the Go target, once Driving
            float goZ = 0.0f;
            float since = 0.0f;       // game seconds
            int releasedWhat = 0;     // the order the unit had when it was released
            int restoreWhat = 0;      // auto-resupply: Follow/Defend to give back, else 0
            uint32_t restoreWho = 0;  // its target handle
            Phase phase = Phase::Waiting;
        };

        constexpr int kPendingCapacity = 128;

        struct PendingTable
        {
            Pending entries[kPendingCapacity] = {};
            int count = 0;

            void Clear() { count = 0; }

            Pending* Find(uint32_t handle)
            {
                for (int i = 0; i < count; ++i)
                    if (entries[i].handle == handle)
                        return &entries[i];
                return nullptr;
            }

            // Replaces the unit's entry; when full, the oldest goes.
            Pending& Upsert(uint32_t handle)
            {
                if (Pending* existing = Find(handle))
                    return *existing;
                if (count >= kPendingCapacity)
                {
                    int oldest = 0;
                    for (int i = 1; i < count; ++i)
                        if (entries[i].since < entries[oldest].since)
                            oldest = i;
                    entries[oldest] = entries[count - 1];
                    --count;
                }
                Pending& slot = entries[count++];
                slot = Pending{};
                slot.handle = handle;
                return slot;
            }

            void RemoveAt(int index)
            {
                if (index < 0 || index >= count)
                    return;
                entries[index] = entries[count - 1];
                --count;
            }
        };

        // A game clock that went backwards is a new mission: expired too.
        inline bool Expired(const Pending& p, float now)
        {
            const float limit = p.phase == Phase::Driving ? kPickupTimeoutSeconds : kPendingTimeoutSeconds;
            return now < p.since || now - p.since >= limit;
        }

        // Release (leave the service state) only for the local player's own
        // team; any other team (AI) just stops spinning. Released units keep
        // their Get Repair/Reload order as current, and an AI team's script
        // could re-issue the order and buy a pod each time.
        inline WaitAction LimitRelease(WaitAction action, bool playerTeam)
        {
            return action == WaitAction::Release && !playerTeam ? WaitAction::Hold : action;
        }
    }
}
