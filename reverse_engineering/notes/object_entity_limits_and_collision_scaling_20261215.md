# Object and entity limits, and collision scaling at high populations (2026-12-15)

Status: **checked 2026-12-16** (static reading of GOG 2.2.301 plus live counts to
640 craft). The results section replaces the hypotheses below it where they differ.

## Results (2026-12-16, issue #1519)

### Limits
| Question | Answer |
|---|---|
| GameObject slots | **4096**, fixed pool at `0x0260DB20` (stride 0x400), free count at `0x02A0DB24`. When full, the allocator appears to recycle the oldest scrap object, then returns null |
| Entity table | **5120** entries at `0x02A1F570` (stride 0xE4), high-water count at `0x00920C7C`. A separate table, not a split of the GameObject range |
| What takes an entity slot | One per live craft, plus one per loaded ordnance and effect class. **Not** one per round fired |
| Entity table full | The game shows "exceeded the maximum number of entities" and exits. Read from the code, not triggered |

Live counts (`lcbench`, avtank, read from the running game):

| Craft (with player) | GameObjects | Entity slots, idle | Entity slots, firing |
|---|---|---|---|
| 81 | 81 | 114 | 114 |
| 161 | 161 | 194 | 194 |
| 321 | 321 | 354 | 354 |
| 641 | 641 | 674 | 674 |

That is craft + 33 in every run; combat gave the same totals. The static reading alone suggested slots were
per class only; the live counts disprove that for craft. With 4096 GameObjects
at most, the entity table can fill first only if about 1000 further slots are
in use, so a fill warning is not worth adding.

### Cost per frame (ms, main thread, 8 s window, one run each)
| | 80 | 160 | 320 | 640 |
|---|---|---|---|---|
| **Idle**, whole frame | 5.2 | 7.2 | 11.6 | 27.4 |
| Pair loop `0x442E70`, inclusive | 0.6 | 1.2 | 1.5 | 2.6 |
| **Firing**, whole frame | 21.3 | 31.7 | 44.1 | 118.5 |
| Pair loop `0x442E70`, inclusive | 0.2 | 0.5 | 1.1 | 2.3 |
| SitTask evade scan `0x5FD5F0`, inclusive | 0.2 | 1.1 | 4.0 | 20.7 |
| `ControlWeapons` `0x617FA0`, inclusive | 0.6 | 1.6 | 3.8 | 19.5 |
| Ogre `renderOneFrame`, inclusive | 15.6 | 21.3 | 25.6 | 55.3 |
| **Combat** (attacking AI), whole frame | 12.3 | 21.3 | 36.4 | 80.5 |
| Pair loop `0x442E70`, inclusive | 0.3 | 0.8 | 1.2 | 2.5 |
| All AI tasks `0x5FA6E0`, inclusive | 0.8 | 2.6 | 8.3 | 22.2 |
| of which enemy range search `0x463240` | 0.2 | 0.9 | 3.3 | 10.2 |
| `ControlWeapons` `0x617FA0`, inclusive | 0.2 | 0.4 | 1.0 | 2.4 |

"Firing" is units that sit still and shoot on command, so it runs `SitTask`.
"Combat" is units ordered to attack, so it runs `AttackTask`.

- **No spatial partitioning is needed for the pair loop.** It visits every
  pair, but rejects on a cheap box test and is 2-3% of the frame at 640 craft
  firing or in combat (9% of a much shorter frame when idle).
- When firing, the evade scan and weapon movement grow about fivefold from 320
  to 640. Each is under 10% of the frame up to 320 craft and 16-18% at 640.
- `NearestVehicle` (`0x463FC0`) took no samples in combat
  (`ai_nearest_vehicle_lazy.cpp` was active), so candidate C is not needed.
- In combat the largest AI term is the enemy range search: 4% of the frame at
  160 craft, 9% at 320, 13% at 640. It is the next target if very large battles
  ever matter.
- Rendering is the largest cost at every count in firing and combat.
- OpenShim's own `VirtualQuery` calls are 2-3% of the combat frame at 80-160
  craft (0.3-0.6 ms) and 3.8 ms at 640. They are spread over several callers at
  about 0.5% each, the largest being `TryReadBridgeRoots`. Left as is: trusting a
  cached answer there risks the faults fixed in #1392.

Not checked: maps with many buildings (these runs had none), other weapons,
multiplayer. The runs had the CPU sampler on, so frame times are for comparing
counts, not as a performance claim.

To repeat: `run_live_combat_benchmark.ps1 -Scenario idle,firing,combat -Count 80,160,320,640
-SampleCpu`. The bench now accepts up to 800 craft (was 200).

---

# Original hypotheses (2026-12-15)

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
