# MRU deploy animation

An MRU (`classLabel = "mru"`, Docs/MRU_CLASS.md) plays its model's deploy
animation when it deploys and the undeploy animation when it packs, the way
a TurretTank does. A model without them behaves as before: it stays still,
and the log says so once per object (see Decision log).

## Where the code lives

- `src/patches/mru_class.cpp`, `SyncDeployAnim`, called from `MruTick`
  (the slot 15 Simulate wrapper of the MRU vtable copy) after the stock
  Simulate:
  - owner or single player: with `state.deployed`, at the end of the tick;
  - remote copy in a network game: with `state.remoteDeployed`, the owner's
    state as the mission script relayed it, after `ReplicaTick`.
- Engine rows `AnimObjStart`, `AnimObjStatus`, `AnimObjStop` in
  `scripts/patches.json`. They are bound by `BindAnimRows`, apart from the
  gameplay rows, so a missing row only turns the animation off.
- It runs only while MRU gameplay runs, and only in single player
  (`[SinglePlayer] MruGameplay = 1`; see Multiplayer below). Kill switch:
  `OPENSHIM_DISABLE_MRU_DEPLOY_ANIM`. The install line reads
  `deploy animation on|off`.

## The TurretTank mechanism it mirrors

These are GOG Redux 2.2.301 addresses. 1.5 `TurretTank_Simulate` is the same
logic.

- **Deploy.** TurretTank::Simulate 0x005F2A40 calls
  `AnimObj_Start(obj+0xF4 /*obj76*/, 0, obj+0x304 /*handle*/)` at 0x005F2C86
  (`push obj+0x304; push 0; push [obj+0xF4]; call; add esp,0xC`).
  - Undeploy plays index 1. The calls are at 0x005F2F8E and 0x005F55B6, and
    in 1.5 TurretTank_Simulate lines 178-193.
- **Reap.** Each frame, a handle whose slot is no longer running is stopped
  and set to -1: `if (h >= 0 && (Status(h,&e) != 0 || e->status != 1)) {
  Stop(h); h = -1; }`. This is 1.5 TurretTank_Simulate lines 115-121, and
  Stop is at 0x005F2AB8.
- **AnimObj_Start 0x0062A270** (FUN_0062a270.c):
  - It sets `*handle = -1`.
  - It finds the anim header whose +0x38 is obj76. That is the object's VDF
    ANIM, registered for any class by Process_ANIM_Chunk, so there is no
    TurretTank dependency.
  - It finds the ANIM element whose index matches. If there is none, it logs
    `AnimObj_Start - requested obj %.8s has no animation at index %d` and
    returns -1.
  - Otherwise it takes a free 0x20-byte slot of the active list at
    0x02A17498 (status 1, header at +4) and returns 0.
- **AnimObj_Status 0x0062A540** (FUN_0062a540.c) returns -1 for a freed slot.
- **AnimObj_Stop 0x0062A5D0** (FUN_0062a5d0.c) zeroes the slot and lowers the
  active count whatever the slot held.
- **Why the MRU checks the slot's owner.** The MRU first checks that the
  slot's header still belongs to its own obj76, and only then stops it. It
  never stops a freed or reused slot.
  - On entity delete, the engine's DelEntCallback (0x0062A0B0 calls Stop)
    stops the object's anims itself.
  - So the MRU destructor only drops its state.
- **Where the pose is applied.** AnimObj_Simulate runs every frame from the
  global Simulate and moves the parts. Stopping a finished slot leaves the
  pose at its last frame, which is how a TurretTank stays deployed.

## What a model must provide

The format is the TurretTank's: legacy VDF ANIM elements chosen by index,
not Ogre clips.

| VDF ANIM index | Played when | Examples (CR avmru.vdf, stock avturr.vdf) |
| --- | --- | --- |
| 0 | the MRU deploys | avmru start 0, length 21; avturr start 0, length 16 |
| 1 | the MRU packs | avmru start 20, length -21; avturr start 16, length -16 |

- **Index 1** usually replays index 0's keys backwards: start at index 0's
  last frame, with a negative length. Speed is frames per second (stock 15).
  Set loop to 1, as stock does: a finished one-shot holds its last frame.
- **Animated parts** are VDF GEO parts. Each part listed in the ANIM's mesh
  table carries keys. Its name must match its GEO part name; the stock bvmru
  animates `bng11bda`, `POV`, `GS1`, `ror`, `NFR`, `NFl` and `LGT`.
  - The keys are absolute local matrices, in the VDF frame (the Ogre frame
    mirrored in X).
  - On Redux, the `.mesh` skeleton bone whose 8-character name matches a
    VDF part follows that part. That is the same "bone takeover" the walkers
    and turrets use (BZ98RBlenderToolKit
    `Docs/REDUX_COCKPITS_AND_WALKERS.md` section 4). So each moving piece
    needs its own VDF part, and a bone with the same name.
- **Lengths.** Deploy takes about |length| / speed seconds. The deploy hold
  and the service do not wait for it: service starts at once. Keep it short.
  avturr's is about 1 s; bvmru's 121 frames are about 8 s.
- **Missing indices.** A model with no ANIM, or with only one of the two
  indices, still works.
  - A deploy-state change always stops the animation that is playing, then
    plays the new index if the model has it. With index 0 only, packing
    early freezes the deploy pose where it is; packing after it finished
    leaves the deployed pose.
  - Each missing index logs once per object and is not retried for that
    object. A full engine active list (512 slots) counts as missing too:
    that object's animation stays off for the rest of the mission.
  - The engine also logs its own `AnimObj_Start ... has no animation at
    index` or `... is not in any animation` line once.
- **cvmru:** the two outrigger arms with foot pads and the rising mast are
  each their own part, with keys at index 0 (out and up) and index 1
  (reverse).
  - A pad parented to its arm rides the arm, as stock hierarchies do.
  - Moving parts keep their GEO collision with them (the parts' boxes move).
- **CR avmru and bvmru:** both use the Resurgence MRU geometry (`avmru.skeleton`;
  the bvmru is the Black Dog skin of it). Their VDFs carry a 21-frame ANIM
  (about 1.4 s at speed 15): the wing thrusters `rwi`/`lwi` fold up 55 degrees
  about local Z over frames 0-10, and the body `bng11bda` settles 0.7 m over
  frames 8-20.
  - Sign: `rwi` is keyed -55 degrees and `lwi` +55. The opposite sign droops
    the pods into the ground; a live A/B on 2026-12-01 decided it.
  - Index 1 is the same keys backwards (start 20, length -21).
- **Stock bvmru (not shipped by CR):** its ANIM is a placeholder: its 7 keyed
  parts are attachment points (bda, POV, GS1, ror, NFR, NFl, LGT), each with
  two identical keys at frames 0 and 120, so nothing visible moves.
- **Live test harness:** `reverse_engineering/mru_anim/live.ps1` (background,
  windowed, hash-restores everything) builds a bvmru and an avmru on the
  lcbench map from the CR mod folder and cycles them with the test-only
  `OPENSHIM_TEST_MRU_DEPLOY_CYCLE_S=N` (N s deployed, N s packed). `-ModFiles`
  overlays branch assets (a CR worktree's models, materials, textures) into the
  mod folder for the run. Expect `deploy animation started (VDF ANIM index 0`
  and `undeploy animation started (VDF ANIM index 1` each cycle for both.

## Multiplayer and determinism

- **Single player only for now.** `SyncDeployAnim` returns at once unless
  `Hooks::IsSinglePlayerSession()`, even where a mission opted MRU gameplay
  into a network game. The points below describe the network design; it turns
  on only after a network test clears the lockstep question.
- **Visual and local.** It adds no network traffic and no new decision. It
  follows the deploy state each machine already has:
  - the owner's own `deployed`;
  - a remote copy's relayed `remoteDeployed` (Scripts/CRCoopMru.lua via
    `PollMruDeployChange`, `SetMruRemoteDeployed`).
  - So a remote copy animates late, by the relay's delay.
  - Machines without OpenShim show no animation, the same as they show no
    MRU behaviour.
- **Lockstep impact.** The animated parts' collision moves with them, which
  could matter for a lockstep game. UNVERIFIED whether a moving MRU part
  affects any synced simulation. The MRU network mode is already per-machine
  (each machine services only its own craft), and stock TurretTank deploys
  move parts the same way in stock MP.
- **Gate.** It is on only where MRU gameplay is already on. That is off by
  default, and in a network game it is on only with a mission's opt-in.
- **Save and load.** Nothing is saved. After a load an MRU is packed
  (Docs/MRU_CLASS.md, Limits) and the model is at its load pose.
  UNVERIFIED whether that load pose is frame 0 or the pose saved with the
  object.
- **Owner change.** When the owner changes, the deploy states are cleared, so
  a deployed-looking MRU plays the undeploy animation.

## Decision log

These are budgeted, at 256 lines per process. Tag `[MRU]`:

- `obj=<p> deploy|undeploy animation started (VDF ANIM index N, slot S)`
- `obj=<p> no deploy|undeploy animation (AnimObj_Start failed for VDF ANIM
  index N); the model stays still`. Logged once per object and index. A full
  active list (512 slots) gives the same line.
- `deploy animation off (OPENSHIM_DISABLE_MRU_DEPLOY_ANIM set)`,
  `deploy animation off: an AnimObj row did not bind`
