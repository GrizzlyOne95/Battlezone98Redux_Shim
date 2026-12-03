# Constructor build-order path use-after-free (issue #1056)

Reports: TRO "Lifeline" crash right after picking a building from a constructor's
menu (Steam, 2017; Rebellion: "data corrupted much earlier"), and constructors
"warping" ~1000 m away when given a build order while still on a move order
(Steam, 2018: Strike at the Heart, Tapping the Core).

Addresses are GOG Redux 2.2.301 (SHA256 8D71F56C...3377413), read from the
shipped image; BZ 1.5 (PDB) has the same logic.

## Defect 1: the running task's AiPath is freed under it

- Picking a building: ConstructionRig::SetActiveMode 0x0049D0E0 queues CMD_BUILD
  (0x15) with the class and no where (SetCommand 0x004DBF90).
- RigProcess::ChangesState 0x0049DC90 (vtable 0x00877C80 slot 9): case 0x15 with
  nextCmd.where (+0xD4) == 0, and case 9 (NO_DROPOFF), call GameObject::GetWhat
  0x004DBB40 and return 0 (no state change). BZ 1.5: LAB_0041081c.
- GetWhat releases curCmd.where (+0xB4) via 0x00460600 (deletes when label == 0,
  i.e. every player-issued path), then copies nextCmd over curCmd.
- The running task still borrows that path: UnitProcess::ChangeState 0x005FB1E0 /
  RigProcess::ChangeState 0x0049DEB0 copy +0xB4 to process +0x10; InitGoto
  0x005FB500 / RigProcess::InitUState 0x0049E940 build GotoTask / BuildGoto with
  it at task +0x134, release byte +0x13C = 0 (GotoTask dtor 0x004E5A70 frees only
  when set).
- GotoTask::DoState re-reads path count/type/points at every plan-segment end
  (0x004E69CC..0x004E6AC2), copies the point into the goto point (+0x28) and
  re-plans. A reused block gives a garbage destination; a bad pointer faults.

Fix ([Fixes] ConstructorBuildOrderFix, SP-gated): detour ChangesState; on those
two branches, if task +0x38 is GotoTask/BuildGoto (RTTI-checked) with +0x134 ==
curCmd.where and release == 0, null curCmd.where, set release = 1 (task's dtor
frees it), and clear process +0x10 if equal (only read at task creation;
stock clears it in 0x005FB720 / 0x005FB794).

## Defect 2: BuildGoto back-off writes goal Z into goal X

BuildGoto::DoStateProlog 0x0049E3D0 stage 0 (rig starts inside the footprint,
backs off to radius + 5) writes the new plan end correctly but stores both
goal-point components to +0x34: 0x0049E532 (X) and 0x0049E582
`F3 0F 11 42 34` (Z; should be +0x3C). Goal point layout +0x34/+0x38/+0x3C per
UnitTask::InitGoto 0x00601070. Fix: displacement byte 0x0049E586 34 -> 3C,
reverted in network games.

## Not explained yet

The video report describes an instant ~1000 m jump. No AI path writes a unit's
position directly in single player (GameObject position setter 0x005873A0
callers are editor drag 0x00587EF0 / 0x0059ADD0 and tug attach 0x005ED4B0), so
the live test should confirm whether the jump is the re-plan above seen through
the camera, or something else.

## Live test

1. Build a constructor, order it far away, pick a building while it is moving.
   Expect `[RIGBUILDPATH] Kept running task's path alive across where-less BUILD`.
2. Same with OPENSHIM_DISABLE_CONSTRUCTOR_BUILD_ORDER_FIX=1 under PageHeap
   (`gflags /p /enable battlezone98redux.exe /full`): expect an AV in
   GotoTask::DoState at a plan-segment end. With the fix: no AV.
