#pragma once

// Co-op gameplay gate: lets SinglePlayer-tier features run in a co-op
// network game (a map whose INI tags it co-op, see coop_map.h).
//
// - Local features (camera, grouping, local order queues, fog wake) follow
//   each player's own ini: LocalAllowed().
// - Simulation features take the HOST's on/off choice so every machine runs
//   the same rules: Sim(). The host records each feature's ini value during
//   the first MP-gate refresh pass of a co-op session, latches the mask, and
//   broadcasts it (os_version_handshake.cpp, tag 'CG'); guests latch it once
//   and run those features off until it arrives.
// - Mission-scripted features (no ini option; the mission script runs on every
//   machine) only need the session check: MissionAllowed().
//
// Performance: the co-op map check is classified once per MP-gate reconcile
// tick (250 ms, in-mission only) and cached. SinglePlayer() is the same cheap
// live read the call sites used before; the other queries add one relaxed
// atomic load. Nothing here runs per frame or per unit on its own.

#include <cstdint>

namespace BZROpenShim
{
    namespace CoopGameplay
    {
        enum Bit : uint32_t
        {
            ApcAlliedTargetDeploy = 1u << 0,
            ConstructorBuildOrder = 1u << 1,
            SplinterUndead = 1u << 2,
            HowitzerUndeployedRetaliation = 1u << 3,
            TugCargoPostLoad = 1u << 4,
            ConstructorRecycleStaleTarget = 1u << 5,
            ConstructorRemoteBuild = 1u << 6,
            SniperEjectAim = 1u << 7,
            AttackReveal = 1u << 8,
            OwnedObjectReveal = 1u << 9,
            PerceivedTeamTargeting = 1u << 10,
            NoDamageSlowdown = 1u << 11,
            AiOdfGameplayTuning = 1u << 12,
            SmartScavengerPathing = 1u << 13,
            LegacyTankAi = 1u << 14,
            LegacyTankAiAiTeamsOnly = 1u << 15,
            AiWeaponMaskArtillery = 1u << 16,
            AiWeaponMaskMinelayer = 1u << 17,
            AttackTaskLazyNearest = 1u << 18,
            AiMultiProducerMakers = 1u << 19,
            ProducerScriptPredicates = 1u << 20,
            TurretAttackOrders = 1u << 21,
            HowitzerAttackApproach = 1u << 22,
            DaywreckerDefence = 1u << 23,
            ExtendedUnitCap = 1u << 24,
            RtsHold = 1u << 25,
            OrdnanceVelocityInheritance = 1u << 26,
            ExtendedBuildingCap = 1u << 27,
            RtsAutoResupply = 1u << 28,
            PodWaitFix = 1u << 29,
            AiMapCellSpots = 1u << 30,
            AiSkipUnbuildableItems = 1u << 31,
        };

        // MP-gate tick, before the feature refresh pass: classify the session.
        void BeginRefreshPass();
        // After the pass: the host latches the mask it recorded.
        void EndRefreshPass();

        bool SinglePlayer();
        bool CoopSession();

        // Single player, or a co-op session (each machine's own ini decides).
        bool LocalAllowed();
        // LocalAllowed(), and the map does not run BZP: BZP has its own unit
        // keys and nav builds (cached, classified on the MP-gate tick).
        bool RtsKeysAllowed();
        // The loaded map runs BZP's scripts (cached, as above).
        bool BzpMap();
        // Single player, or a co-op session (mission-scripted features).
        bool MissionAllowed();
        // Refresh-time gate for a simulation feature: single player -> the
        // local ini value; co-op host -> records the local value (until the
        // latch) and returns the latched/recorded value; co-op guest -> the
        // host's latched bit (false until it arrives); other MP -> false.
        bool Sim(bool localEnabled, Bit bit);
        // Hot-path check for code already behind a Sim()-gated active flag:
        // single player, or the co-op mask has the bit. Records nothing.
        bool SessionAllows(Bit bit);

        // Host: latched mask to broadcast, or false when none.
        bool HostMaskToSend(uint32_t& mask);
        // Guest: the host's mask arrived (game thread). Returns true when it
        // was latched now (caller re-runs the feature refreshes).
        bool LatchGuestMask(uint32_t mask);
        // Session end: forget everything.
        void ResetSession();
    }
}
