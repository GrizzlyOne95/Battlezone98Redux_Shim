# Object and entity limits, and collision scaling at high populations (2026-12-15)

Status: **reported, not yet verified against the binary.** The constants below
come from secondhand engine information, not from our own disassembly. Treat
them as hypotheses to check before any patch relies on them. Test plan: issue #1519.

## Reported constants

| Item | Reported value | Our evidence so far |
|---|---|---|
| GameObject handle layout | 32-bit union: low 20 bits `seqNo`, high 12 bits `indexNo` (BZ1 had 23/9) | Consistent: the handle lookup compares `h & 0xFFFFF` with `[obj+0x15C]` (`handle_sequence_check.cpp`, `scripts/patches.json` row `GameObjectSequenceCounter`) |
| `MAX_GAME_OBJECT` | `1 << 12` = 4096 live GameObjects | Follows from the index width; the slot table size is not yet confirmed |
| `MAX_ENTITY` | 5120, so about 1024 non-GameObject entity slots beyond the GameObject range | Unverified |
| What uses non-GameObject entity slots | Weapons and ordnance (and other non-object entities such as effects) | Unverified |

### Consequences if confirmed

- **Sequence budget is global, not per slot.** Our build assigns `seqNo` from a
  single counter (`0x008E8660`, incremented in the GameObject constructor
  `FUN_004DA0B0`), stored unmasked. The real lifetime limit is about 2^20
  GameObject creations per session, independent of the 4096 live cap.
  `handle_sequence_check.cpp` already warns at 90%.
- **The entity table may fill before the GameObject table.** Each craft's
  weapons and every live ordnance round would take entity slots, so heavy fire
  combined with the extended unit cap (#1514) could exhaust the roughly 1024
  extra entries long before 4096 GameObjects. What the engine does on
  exhaustion (refuse, recycle, crash) is unknown.
- **Pushing GameObject counts high hurts before the hard limit.** Some
  low-level C systems scale O(N²), collision tests in particular. Large maps
  using many GameObjects reportedly worked in practice, but did so with that
  cost. BZ2/BZCC uses spatial partitioning for this. BZ98R uses partitioning
  in some places (e.g. the grid range search in `MayHitFriends` `0x462B60`), but
  not in the C-level pair loop.

## What we have measured (up to 80 craft)

- Stock broadphase `0x442E70` (only caller `0x618130`): AABB sweep per object,
  then every mover-mover and mover-other pair. About 0.03 ms/frame at idle 80
  with default settings; the earlier 0.7 ms figure was the experimental
  `VehicleGeometryContact` hook (`frame_time_breakdown_20261020.md`, correction
  section).
- Per-craft combat cost is flat or falling up to 80 craft
  (`nonrender_cpu_attribution_phase2_20260823.md`), so no O(N²) collision term
  shows at those populations.
- Superlinear terms found so far: AttackTask `NearestVehicle`, about quadratic
  (`attacktask_exact_optimisation_20261021.md`; partly addressed by
  `ai_nearest_vehicle_lazy.cpp`), and `ControlWeapons` bullet movement and hit
  tests, 0.12 → 0.36 → 1.24 ms for 20 → 40 → 80 craft firing
  (`combat_hitch_and_sim_breakdown_20261021.md`).

**Gap:** nothing has been measured above 80 craft, which is where an n² pair
loop would start to dominate.

## Open questions to verify

1. Locate `MAX_ENTITY` / the entity table in the GOG 2.2.301 binary; confirm
   5120 and the split with the GameObject range.
2. Confirm which allocations (weapons, ordnance, explosions, other effects)
   take non-GameObject entity slots.
3. Behaviour on entity-table exhaustion.
4. Scaling of `0x442E70`, `Bullet::Collision` `0x00480F40` and `NearestVehicle`
   at 160 / 320 / 640 objects.
5. If a broadphase is warranted: whether the pair visit order affects
   simulation results, since multiplayer peers must agree (same constraint as
   the `NearestVehicle` list-order tie-break).
