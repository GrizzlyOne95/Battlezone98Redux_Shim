# Co-op gameplay gate

SinglePlayer-tier features normally stand down in every network game. On a **co-op map** (its INI
`customtags` names co-op, see `include/coop_map.h`) the gate below lets them run.
Code: `include/coop_gameplay_gate.h`, `src/patches/coop_gameplay_gate.cpp`, and the `'CG'` packet in
`src/patches/os_version_handshake.cpp`.

## Three kinds of feature

| Kind | Rule in co-op | Features |
|---|---|---|
| Local | each player's own `openshim.ini` | SatelliteView zoom/pan, AutoGroupNewUnits (and the Bz2ControlScheme auto-group tick), GroupMemberMenu, FogWake (a map's `.trn` can still opt out), NearestArmoryPods, RtsOrderQueue, RtsBuildQueue, RtsQuickCommands, RtsRemoteTarget, RtsBuildAtNav, RtsSmartCommandMenu, RtsSmartRepairReload and RtsAreaSelect (these five also stand down on BZP maps) |
| Simulation | the **host's** on/off, the same on every machine | `[Fixes]` ApcAlliedTargetDeploy, ConstructorBuildOrder, SplinterUndead, HowitzerUndeployedRetaliation, TugCargoPostLoad, ConstructorRecycleStaleTarget, ConstructorRemoteBuild, SniperEjectAim, AttackRevealPerceivedTeam, OwnedObjectReveal, PerceivedTeamTargeting; NoDamageSlowdown; AiOdfGameplayTuning, SmartScavengerPathing (and ScavengerInstantStart), LegacyTankAi, AiWeaponMaskArtillery/Minelayer, AttackTaskLazyNearest, AiMultiProducerMakers, ProducerScriptPredicates, TurretAttackOrders, HowitzerAttackApproach, DaywreckerDefence, ExtendedUnitCap, RTS native hold, OrdnanceVelocityInheritance, `[Fixes]` AiMapCellSpots, AiSkipUnbuildableItems |
| Mission-scripted | allowed (the script runs on every machine) | AiNativeOrders (follow-as-formation, defend refresh, hold) |

Still single player only: UnitLoadouts, PreciseTimestep/GameSpeed, MeshAccurateHits, and the rest of
the SinglePlayer tier not listed above.

## How the host's choice reaches guests

1. The MP-gate reconcile pass (`TickMpGateReconcile`, every 250 ms while a mission world exists)
   classifies the session once: single player (live check) and co-op map (cached, read only in a
   network game).
2. In the host's first co-op pass, each simulation feature's refresh records its ini value; the host
   latches that mask for the session (`[COOPGATE] host latched co-op feature mask`).
3. The handshake sends it as `'CG'` (tag, version 1, pad, 32-bit mask): first send, every 2 s for 30 s,
   and on a peer-count change. A guest accepts it only from the session host, latches it once, and the
   next reconcile pass applies it. Until then a guest runs the simulation features off.
4. Session end clears the latch, so the next game re-latches.

A mid-session ini change on the host does not move peers (latched, like co-op turbo). A mission that
sets one of these features through an EXU setter is superseded by the host's mask in co-op.

## Cost

No per-frame or per-unit co-op work. Refresh-time gates read cached atomics; the few hot call sites
(scavenger scoring, Daywrecker checks, hold key) do the same single-player read they did before plus one
atomic load.
