# Scope: drop-in / drop-out co-op

**Status (2026-12-20):** read-only scoping. No code written. Nothing here has
been run in game; every engine claim below that is not marked as observed
needs the two-client probe in the build order before anything is built on it.

Scope: guests joining and leaving a running Campaign Reimagined (CR) co-op
mission. The host stays the campaign leader; host migration of campaign
authority is out of scope.

## The core problem

A late guest loads its own copy of the mission's **starting BZN**, while the
host's world has changed completely since the mission began. Objects the
host destroyed or a script removed are back on the joiner, buildings the host
moved or re-teamed are in their starting state, and none of the mission
script's state (phase, objectives, `M` table) exists on the joiner.

## What the engine does for a late joiner

- **1.5 has a join-in-progress path.** The joiner loads the map, the host
  pushes stored object state for the existing players' objects, a sync
  barrier (`SS`/`AK`) holds the joiner until every peer has synced, then the
  host sends a spawn point (`PS`) and the first free team. A rejoiner gets a
  new player id and possibly a different team. Redux still carries all of
  those messages, and its lobby still has the Sync Join button (strings in
  the released executable). **An end-to-end late join on Redux has never been
  run**, with Sync Join on or off.
- **1.5 matches starting objects by load order.** Mission-loaded objects get
  "global" ids from a counter as the BZN loads (1.5 reference, PDB-matched:
  `DistributedObject::GlobalSetLocal` @ `0x0048EBAF`), so the same starting
  object has the same id on every machine, and the joiner reads the host's
  stored state for each one (`DistributedObject_ReadPermStateGlobal` @
  `0x00490213`). The 1.5 changelog credits this with "destroyed objects not
  being destroyed for players joining late" being fixed. 1.5 kept that state
  in DirectPlay player data; Redux moved to Steam/BZRNet, so whether it still
  reaches a Redux joiner is **unknown**. The reported behaviour suggests it
  does not, or not fully.
- **Not covered even in 1.5:**
  - starting objects that never get a network id (geysers, beacons, scenery:
    id 0 in Redux, see [LUA_MAPOBJECT_HANDLES.md](LUA_MAPOBJECT_HANDLES.md));
  - building moves and team changes, which do not replicate even live
    (`reverse_engineering/coopflow/REPLICATION_FINDINGS.md` cases G1, H1);
  - starting objects a script removed (no deletion record in the join path:
    a "ghost" copy is predicted to simulate and deal damage on the joiner
    only; strong inference, not reproduced);
  - all mission-script state: Lua variables, timers, objectives, AI orders.
- **Objects the host spawned since start** arrive through the normal object
  state stream (live replication works, REPLICATION_FINDINGS A1/A2); the
  join-time catch-up for them is 1.5 behaviour, untested on Redux.
- **Save and BZN share one serializer.** A save game is the same record
  container as a BZN (1.5 `SaveGame` @ `0x0054B217`, version 1045; a
  `missionSave` flag selects how much mission state goes in). In a network
  game the loader skips the mission's own PostLoad (1.5
  `AiMission::PostLoadMission` @ `0x00401AC9`).

## What exists today in OpenShim, CR and EXU

### Drop-out

- **Guest leaves:** works in a basic way. The stock `NetPlayer` destructor
  (`0x00575BF0`) destroys every dynamic object the leaver owned and SetLocals
  the rest (1.5 instead re-owned a leaver's pilotless objects on the
  survivors). In CR co-op the host owns all AI, so a guest leaving removes
  only that guest's own craft and anything it spawned locally. CR's
  `CRCoop.DeletePlayer` drops the record and frees the slot.
- **Host leaves:** `[Network] HostLeave` (`src/patches/mp_host_leave.cpp`)
  keeps the match and the AI alive on the new host. CR fails the mission on
  purpose when the campaign leader departs (`HasLeaderDeparted` in every
  co-op mission).
- **Lobby websocket blip:** `LobbyDropKeepsMatch` keeps a player whose P2P
  link is alive and drops one that misses 10 pings
  (`reverse_engineering/notes/lobby_drop_keeps_match_20261026.md`). This is
  the only reconnect support, and it covers a lobby drop with P2P intact, not
  a player who left.

### Drop-in

- **OpenShim session settings already handle late joiners:** the host
  re-sends the latched co-op gameplay mask (`CG`) and the co-op turbo mode
  whenever the peer count changes (`src/patches/os_version_handshake.cpp`).
  A joiner runs stock rules for the moment before that arrives.
- **CR blocks late join on purpose.** `CRCoop` marks any player registered
  after `MarkMissionStarted()` as `lateJoin`; every co-op mission then stops
  its Update with "Late join/rejoin requires a mission restart." While a late
  joiner is present, mission progression is frozen for everyone; it resumes
  when that player leaves.
- **Lives:** CR keeps native lives at 999 because at zero MultST drops the
  player from the match and a dropped player cannot rejoin.
- **EXU building blocks:** `AdoptObject`, `GetOwnerID`, `GetNetworkID` /
  `GetHandleFromNetworkID`, `AllPlayers`, `GetMyNetID`, `Get/SetLives`,
  `Get/SetStartLocation`, `BuildSyncObject` / `BuildAsyncObject`,
  `GetPlayerSteam64`. There is no join/leave event or snapshot API.
- **Mission save data:** 50 of CR's 55 mission scripts already implement Lua
  `Save()` / `Load()`.

## Options for bringing the joiner's world in line

| Option | How | Engine support | Cost | Main risks |
|---|---|---|---|---|
| **A. Load the starting BZN, then reconcile** | The joiner loads as today. The host sends the starting objects that are gone (by label) and corrections for team, position and health of ones that changed; the joiner removes or fixes its local copies. Objects spawned since start come from the engine. | Labels resolve to the same object on every peer; a local `RemoveObject` of a non-networked object stays local (what is wanted); the label remap in `LuaMapObjectHandles` already exists. | **Medium.** A first version can be Lua only, in `CRCoop`. | Starting objects with no label or a duplicate label; a short window where the joiner sees stale objects (hide it behind the sync); a script-removed object whose replacement is networked could still double up. |
| **B. Host sends its current world as a BZN** | The host writes its world with the engine's save writer in mission mode; the file goes to the joiner; OpenShim redirects the joiner's map load to it. | Same serializer and loader as the BZN (1.5); the loader already has a network-game path. | **High.** | Needs a native file transfer (hundreds of KB; Lua `Send` packets are 1150 bytes with 127-byte strings); the lobby map CRC check would differ; every host-networked object would load locally **and** arrive from the host as a remote copy, so the snapshot must strip networked objects; global-id order must still match; Lua state is still separate. |
| **C. Joiner loads a full save game** | B plus the mission's Lua `Save()` data loaded through the save path. | Save/load exists only in single player (OpenShim autosave is single-player gated). | **Highest.** | All of B, plus handles in the saved Lua table are the host's local handles and mean nothing on the joiner. |

### Pick: A, with mission state from each mission's own `Save()`

- A fixes the problem with the fewest new parts, works with the engine's own
  world load instead of replacing it, and can start in Lua.
- The joiner's mission state (phase, objectives, markers, lives, `M`) can
  reuse each mission's existing `Save()` output, sent field by field after the
  joiner's own `Start`, with handles re-resolved by label on the joiner and
  ack/retry (Lua `Send` during join, spawn or `AddPlayer` is expected to be
  lost). Each string argument must stay at or under 127 bytes, or the
  receiver crashes (REPLICATION_FINDINGS J3).
- Move the transfer into OpenShim (a native reliable channel) only if the Lua
  `Send` limits get in the way.
- Keep B as the fallback if the probe shows starting objects cannot be
  matched or removed reliably on the joiner.

## What each repo would need

### OpenShim

1. **Admission check:** whether Sync Join must be on for a usable late join
   (likely, unproven), whether a co-op map hands the joiner a valid team 2-4,
   and a readback so CR can refuse a late join when Sync Join is off.
2. **Starting-object reconciliation support**, only if the Lua version runs
   into unlabeled objects: a host-to-joiner removal list applied before the
   joiner's spawn, building on `LuaMapObjectHandles`.
3. **Guest leave handover (optional):** the same shape as `HostLeave`, so a
   departing guest's non-craft units are re-owned by the host instead of
   destroyed. Only needed if guests own units in practice.
4. **Version gate for joiners:** `LiftGatesWhenAllOpenShim` and the co-op mask
   assume every peer runs this build; a joiner on another build must be
   refused or kept on stock.

### Campaign Reimagined

1. **Admission instead of the freeze:** the host answers the joiner's sync
   request (`Q`) with the reconcile list and the mission-state snapshot, then
   marks the joiner admitted.
2. **Per-mission join hook** for each co-op mission: spawn point and what the
   others were given (weapons, wingmen, nav beacons); stop assuming a fixed
   player set in `AllPlayersNear` / `AllPlayersSatisfy` checks.
3. **Leave cleanup:** on guest `DeletePlayer`, drop that player from
   proximity and all-players checks and release anything reserved for the
   slot.
4. **Rejoin:** optionally restore the same team and lives used for a returning
   player (Steam64 through EXU).
5. **Cinematics:** a joiner arriving mid-film skips it; guard `CameraFinish`
   (it aborts the Lua chunk silently with no camera pushed).

### ExtraUtilities

Mostly sufficient. Possibly a join/leave event raised by the shim instead of
polling `AllPlayers`, and a host-side adopt call if the guest handover is done
from Lua.

## Risks and unknowns

1. Redux late join end to end, with Sync Join on and off.
2. Whether Redux's global-id matching still marks destroyed starting objects
   on the joiner, and how script-removed starting objects behave.
3. Which starting objects lack a unique label in each co-op mission.
4. What a guest owns in practice (only its craft, or more).
5. The joiner's spawn point and team (CR requires distinct teams 1-4).
6. Host departure still ends the campaign.

## Build order (each a draft PR)

1. **Probe only:** a two-client misn03 run where the guest joins late, with
   Sync Join on and off, plus a run where a script removes a starting object
   before the join. Log on both peers every starting object (label, ODF,
   position, team, alive) and every networked object, plus `AddPlayer`, the
   joiner's spawn point and team. No behaviour change.
2. **CR: guest drop-out cleanup.** Small and independent.
3. **CR: starting-object reconcile v1** (option A) on misn03.
4. **CR: mission-state catch-up** from the mission's `Save()` data.
5. **OpenShim: native channel and unlabeled-object handling**, only if steps
   1-3 show they are needed.
6. **CR: roll out mission by mission**, then optional rejoin with the same
   team.

## Sources

- OpenShim: `src/patches/mp_host_leave.cpp`, `lobby_drop_keeps_match.cpp`,
  `coop_gameplay_gate.cpp`, `os_version_handshake.cpp`,
  `mp_mission_end_sync.cpp`; `reverse_engineering/coopflow/REPLICATION_FINDINGS.md`,
  `reverse_engineering/notes/coop_campaign_netcode_notes_20260324.md`,
  `reverse_engineering/notes/lobby_drop_keeps_match_20261026.md`,
  [MP_LUA_REPLICATION_QUALIFICATION.md](MP_LUA_REPLICATION_QUALIFICATION.md),
  [LUA_MAPOBJECT_HANDLES.md](LUA_MAPOBJECT_HANDLES.md).
- Campaign Reimagined: `Scripts/CRCoop.lua`, the co-op mission Update gates,
  `Docs/MISN03_COOP.md`, `Docs/FOUR_PLAYER_QUALIFICATION_20261016.md`.
- ExtraUtilities: `src/Game/Multiplayer.cpp`, `src/luaexport.cpp`.
- Private `Battlezone_Source`: `BZ1/reverse_engineering/redux_coop_session_semantics_20260922.md`
  (join, rejoin and leave semantics; its section 11 test matrix covers the
  probe), the 1.5 changelog, and `BZ1/research/MISSION_SAVE_LOAD_CONTRACT_20261102.md`.
  No decompiler output is reproduced here.
