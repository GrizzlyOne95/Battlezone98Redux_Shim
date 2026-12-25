# techbuilding classLabel: RE notes and hook plan (issue #1102)

Status: implemented 2026-12-05 in `src/patches/techbuilding.cpp` (modder reference `Docs/TECHBUILDING.md`); the "As built" section at the end lists where the code differs from the plan below. Target: exact GOG Redux 2.2.301 (`battlezone98redux.exe`, SHA256 8D71F56C...3377413).
Evidence classes, per `BZ_RE_RULES.md`:
- **corpus**: `reverse_engineering/repo_corpora/bzr_gog_best_effort/.../decomps/<FUN>.c`, the GOG decompile.
- **ghidra**: the live `bzr-ghidra` project of the GOG exe (xrefs and bytes).
- **pj**: an existing `scripts/patches.json` row with its identity note.
- **UNVERIFIED**: not checked against a decompile line.

## Summary verdicts

| | Topic | Verdict |
|---|---|---|
| A | classLabel alias + ODF keys | Feasible. Add `MatchTechBuildingClassLabel` to the `pond_class_label.cpp` stricmp chain, and a pending flag consumed in the existing `BuildingClass::BuildClass` detour. Read the keys with ParameterDB OpenScope/RawGet/PopScope, as `service_depot.cpp` does. Conflicts with PR #1101 on the same chain. |
| B | Power | Feasible. Stock `ClosestPower` 0x005CA740 `(pos*, team, prevSourceHandle) -> sourceHandle or 0`. CommTower, ShieldTower and TurretCraft all use it. Call it per techbuilding with `obj+0x108` and team `obj+0x174`. |
| C | Comm Tower -> Satellite | No reusable "team has building" path. It is a local-player counter at ControlPanel+0x1178, changed only on CommTower power transitions. Copy the idea (a counter updated on power edges), not the code. |
| D | Build menus | Feasible. (a) Grey: clear ModeList enable bits after the stock `UpdateModeList`. (b) Reject: detour `Producer::StartBuild` 0x005AECB0. For AI, clear the AI prereq availability byte, because the AI ignores the StartBuild result. |
| E | Unit creation | Feasible. Redirect 3 `GameObjectClass::Build` call sites: 2 in `Producer::FinishBuild`, 1 in the APC soldier deploy. `ecx` is the class and the team is a stack argument. |
| F | Pilot pool | Feasible. Team +0x174 holds current pilots and +0x178 holds max. `Team::AddPilot` 0x005E11B0 clamps to max. Script `AddPilot(team,n)` is at 0x005CAC80. Barracks presence is Team slots 0x4B..0x4F. |
| G | Counting | Feasible. Walk `GameObject::objectList` as `producer_badges.cpp` does. A building only exists once complete, so no under-construction filter is needed; filter out dead objects with obj76 flag 0x200. |
| H | MP gating | Copy `service_depot` exactly: a pure policy `Should...(ini/ODF, isNet, mpOptIn, MpGateLiftActive())`, an SDK export plus an EXU wrapper for the mission opt-in, and a reset in `global_feature_config.cpp`. |

---

## A. Registering a classLabel alias and reading its keys

- **Label dispatch.** `src/patches/pond_class_label.cpp:372-404` `PondClassLabelCompareHook` replaces the `_stricmp` call inside `GameObjectClass::Find`. The resolve is "GameObjectClass::Find class-label comparison" and the patch lives at `pond_class_label.cpp:462-503`.
  - On a stock miss, the hook asks each alias matcher in turn: tracked, mru, servicedepot, convoy (`:391-401`).
  - A matcher returns true and sets a thread-local "build pending" flag. Example: `service_depot.cpp:1090-1103` `MatchServiceDepotClassLabel` maps `repairdepot` to `servicedepot`.
- **Building aliases.** These go through `BuildingClass::BuildClass`.
  - That function is already detoured by pond: `pond_class_label.cpp:406-447` `PondBuildingBuildClassHook`, installed at `:515-544`.
  - `techbuilding` needs a matcher that pairs `"i76building"` with `"techbuilding"`, plus its own pending flag. The flag is consumed in that same detour, which keeps one detour per function.
  - Pond rewrites the class signature (+0x14), label (+0x18) and rank (+0x1C) (`:423-428`). For techbuilding, keep the stock `BLDG` signature 0x424C4447 (the BuildingClass constructor 0x0047FF00 stores signature 0x424C4447 at class +0x14 and the label "i76building"). AI/IsBuilding code keys on it (pj `AI IsBuilding`, `AttackTaskIsBuildingClass`).
  - Only swap the label pointer (+0x18), as servicedepot does (`service_depot.cpp:858-866`). Record the class in a side table keyed by the packed ODF name at class+0x30, as tuggable does (`pond_class_label.cpp:81-145`).
- **Reading the keys.**
  - `service_depot.cpp:270-320` `ReadSupplyDepotKeys`: `OpenScope(&scope, "<odf>.odf")`, then `RawGet(&scope, FNV1a(section), FNV1a(key))` returns the raw string, then `PopScope`, all under SEH.
  - Resolves are bound at `:1151-1153`: `ParameterDB::OpenScope`, `WeaponPresentation::RawGet`, `WeaponPresentation::PopScope`. Hashes come from `TrackedPhysics::OdfHash`.
  - It is called from the BuildClass hook with `"%.8s.odf"` built from the packed name (`:868-873`).
  - For ints inside a live scope, `ParameterDB::GetInt` 0x005896C0 is used via the String16 detour (`pond_class_label.cpp:159-218`). It is not needed here: RawGet plus a policy parser covers everything.
- **Keys on the gated ODF** (requireName, see D). They sit on arbitrary classes (units, buildings, powerups), so there is no BuildClass to hook.
  - Read them lazily the first time a producer lists or starts the class: OpenScope on the class's packed name.
  - Cache per packed name and clear the cache on mission reset. No class-construction hook is needed.
- **PR #1101** (`agent/servicepod-class-label`, OPEN). It touches `pond_class_label.cpp` (another matcher line), `service_depot.cpp`, `patches.json` and `bzr_hooks.cpp`.
  - Stack on it, or rebase after it merges. The conflict is a one-line addition to the matcher chain.

## B. Stock power

- **No per-building "powered" flag** on plain buildings. Powered classes poll the shared helper `FUN_005ca740` (corpus), named ClosestPower in pj `RtsPowerRuntimePoint`.
  - Signature: `(float* pos, int team, uint32 prevSource)`.
  - If `team >= 0` and `prevSource` is still alive and `Dist3D^2(pos, plant pos) < powerRadius^2`, it keeps prevSource. powerRadius is PowerPlantClass +0x160.
  - Otherwise it walks the global plant vector `0x025CCE7C` (pj `RtsPowerPlantList`). It skips plants whose obj76 flag 0x200 is set (dead), keeps plants allied to `team` (via `FUN_005e1310`, Team+0x17C ally mask) and applies the same radius test. It returns the plant handle or 0.
- **Callers.** CommTower 0x0049BAE0 (corpus) passes its position (+0x108), team (+0x174) and cached source (+0x238), and stores the result back in +0x238. ShieldTower `0x005D0CC0` (pj `ShieldTowerPowerUpdate`). TurretCraft `FUN_005f0750` (pj `RtsPowerRuntimePoint`).
- **Model.** Power is range-based: any live allied plant whose radius covers the building. There is no team supply/demand budget in BZ98.
- **OpenShim helpers.**
  - Nothing calls ClosestPower today.
  - `rts_placement.cpp:99-113,303,1278` only re-implements the plant walk for the placement preview (read-only).
  - Add a `"ClosestPower"` engine row at 0x005CA740 with the prologue bytes read at install. Call it from the techbuilding tick with `obj+0x108`, the team at `obj+0x174`, and the previous source handle cached per object.
- **Team field.** Team at obj+0x174 is the same field that `GameObject::GetTeam` (pj `GameObjectGetTeam`, `[iface+0x15C]`, iface = obj+0x18) returns. Producer code uses it directly (`FUN_005aecb0.c`).

## C. Comm Tower enabling the Satellite

- **CommTower power edge** (`FUN_0049bae0.c`):
  - When the source goes from 0 to non-0, it clears flag 0x200 on the tower's sub-parts (`FUN_005ca920`).
  - If the user team (0x00917B00) equals the tower team, it calls `FUN_0049b7a0` with `ecx=0x00978E20`. The bytes at 0x0049BB7E are `b9 20 8e 97 00 e8 ..`.
  - That function increments the counter at `+0x1178` and, for the first tower, plays message 0xC through 0x0047C500 / 0x0047C540 on 0x0094F4B0.
  - The 1 -> 0 edge decrements it (`FUN_0049b7f0`) and sets 0x200 on the parts (`FUN_005ca980`).
- **0x00978E20 is the ControlPanel.** `FUN_004a0160.c:52-57` zeroes +0x1178 and stores BuildMenuRoot 0x009174C4 at +0x1180.
- **Satellite available** (0x0049F500): the counter at 0x00979F98 (0x00978E20 + 0x1178) is non-zero, or one of two cheat/config flags is set. It is read by ControlPanel::Render `FUN_004a08e0` and `FUN_0061bd20`.
- **Conclusion.** "ENABLES" is a UI gate for the local player only. It is not a per-team production prerequisite, and AI teams never touch it.
  - It cannot be reused for build gating.
  - It does show the pattern to copy: a team-level counter moved only on powered/unpowered edges, with power from ClosestPower.

## D. Build menus: grey a slot and reject the order

- **Stock list.**
  - `Producer::UpdateModeList` `FUN_005ae660.c` (pj `ProducerUpdateModeList`, vtable slot 23), deployed state 2: for slots 1..9 it calls `ModeList::SetMode(slot, class, enabled)` (`FUN_0046fa60`).
  - A slot is enabled when the producer is idle, the team has the scrap and pilots, and `Team::FirstEmptySlot` finds a free slot in the class's range (class +0x13C/+0x140).
  - ModeList is at obj+0x1A4 with its enable mask at +0x2C (`reverse_engineering/notes/producer_build_menu_notes.md:362-375`).
  - ProducerClass fills its 9 classes at class+0x608 from `buildItem1..9` via `GameObjectClass::Find` 0x004E0F70 (`FUN_005b03c0.c`). In a net game it already nulls barracks/commtower items behind flags.
- **Existing vtable hooks** (`producer_build_menu.cpp`):
  - `ProducerUpdateModeListHook` (`:1088-1096`) for Producer/Recycler/Factory, which calls `RtsBuildQueueAfterUpdateModeList` (`rts_build_queue.cpp:587-622`). That function *sets* enable bits while building.
  - `ConstructionRigUpdateModeListHook` (`:1163`).
  - Armory (`Armory::UpdateModeList` 0x00472780, slot 23 at 0x00875D0C, notes `:394-404`) has **no** OpenShim hook yet.
- **(a) Grey.** Add `TechBuildingAfterUpdateModeList(self)` as the **last** call in both existing hooks, after RtsBuildQueue. Add an Armory slot-23 hook that does the same.
  - For each slot 1..9 whose mode is a class pointer (`> 0x1A`, not a PRODMENU stub), clear bit `1<<slot` in `[obj+0x1A4+0x2C]` when `!PrereqsMet(team obj+0x174, class)`.
  - The new Armory vtable hook must also go into `scripts/audit_vtable_hooks.py`, per `Docs/AGENT_PATCH_WORKFLOW.md`.
  - UNVERIFIED: that ControlPanel ignores a click or hotkey on a disabled slot. (b) backstops it either way.
- **(b) Reject.** Detour `Producer::StartBuild` 0x005AECB0 (pj `ProducerStartBuild`, thiscall `(class)`, returns bool, `FUN_005aecb0.c`).
  - Return 0 before charging when the prerequisites are not met.
  - Callers (ghidra xrefs): ProducerProcess `FUN_005b3cb0` (fail -> state 2, handled), Armory `FUN_00473210` (checked), ConstructionRig `FUN_0049dfa0` / `FUN_0049e230` (result ignored; the rig just does not build), and AI `FUN_006a4230` / `FUN_006a4380`.
  - This covers player clicks, the RTS queue drain and Lua `Build()` orders.
  - Decide whether mission scripts may bypass it. Default: no bypass.
  - **Conflict:** `ai_build_ledger_trace.cpp:352` (an opt-in diagnostic) also inline-detours StartBuild with a prologue check. Two detours cannot both install. Give StartBuild one shared detour that calls both features.
- **AI.** `Build_ConstructUnit` `FUN_006a4230.c` ignores the StartBuild return. It charges AI credits and starts the construction count anyway, which would leak the counters that `ai_construction_counter_repair.cpp` fights. So the AI must be stopped at planning time:
  - The AI prereq table entry (stride 0x9C, base pj `AiPrereqTable` 0x02CEB7E8) holds `+0x6C[team]` = "buildable now".
  - It is recomputed by `FUN_0069feb0(team)` (`FUN_0069feb0.c:12,29`), called on every count change (`FUN_0069fff0`, `FUN_006a00f0`).
  - The planner `FUN_006912b0.c` skips a type when `FUN_006a01f0` (that byte) is 0 and `FUN_00691230` is 0.
  - Plan: detour `FUN_0069feb0`. After the original, clear `+0x6C[team]` for every prereq id whose class is gated for that team. Map class to id with `AI GetPrereq` 0x006A3D50 (pj).
  - Call `FUN_0069feb0(team)` yourself whenever a team's tech state flips.
  - Backstop: in the existing `AiBuildConstructUnit` detour (`ai_construction_counter_repair.cpp:114`), a gated type takes the stock "producer busy" branch: `FUN_00690020(team, rec, 0)`, `FUN_006905d0(team, prereq)`, `rec[7]=1`, return 0. That branch is at `FUN_006a4230.c` lines 10-14.
  - UNVERIFIED: whether `FUN_00691230` can still schedule a gated type through its upgrade path.
- **BZ2 reference** (BZ2 1.3 community beta, private decompile corpus; citations kept there).
  - `[GameObjectClass] requireCount` (0..16), `requireName1..N` (ODF names) and `requireText1..N` (tooltip) are read by the GameObjectClass constructor.
  - The build-dependency check is **all-of**: each name needs at least 1 live provider.
  - Providers: an object's own ODF name, plus `provideCount` / `provideName1..N` aliases. Per-team counts are kept by object create/delete events.
  - UI: the factory reports the item as unavailable and the factory panel hides it.
  - AI: the scheduler skips the type ("Team can't build %s yet").
  - BZ2 ignores power for prerequisites.
  - **Recommendation:** use BZ2's names on the gated ODF instead of #1102's `requireBuilding1..4`:
    - `[GameObjectClass] requireCount`, `requireName1..N`, optional `requireText1..N`, all-of.
    - To be lenient, read names 1..N up to requireCount, or until the first empty name if requireCount is absent.
    - Our difference from BZ2: a provider counts only if it is a live techbuilding whose effects are active (powered when `requirePower=1`).
    - `provideName1..N` (BZ2 aliasing) is a cheap V1.1 add, not needed for the HQ.

## E. Unit creation choke point

- **`Producer::FinishBuild`** `FUN_005af160` (pj `ProducerFinishBuild`): the only creation path of producer output. Virtual slot 42 of Producer, Recycler, Factory and ConstructionRig. AI-built units use it too, since the AI only calls StartBuild.
  - It calls `GameObjectClass::Build` 0x004E1190 at **0x005AF206** (building/turret branch) and **0x005AF6B5** (unit branch) (ghidra xrefs).
  - `ecx` = the build class `[this+0x300]`, team = `this+0x174` pushed (`FUN_005af160.c:53,153`).
  - The class is also read at `:51` for the building/TURR branch choice, before the call.
- **APC soldier deploy.** APC Simulate `FUN_0046ffc0` calls Build at **0x004707B7**.
  - `ecx = [ebp-0xCC]` (bytes `8b 8d 34 ff ff ff e8 ..` at 0x004707B1) = `[[apc+0xF8]+0x5F8]`, the APCClass `soldierType` class (`FUN_0046ffc0.c:190`).
  - Team is the arg pushed from `iface->GetTeam()` (`:208-209`).
  - Stock `avapc.odf`: `[APCClass] soldierType = "assold"`.
- **Hook.** Patch those 3 `call rel32` sites to one `__fastcall` thunk with the Build signature: `(cls, edx, transform, team, independent, seq, existing)`.
  - The thunk swaps `cls` for the team's `upgradeTo` class (resolved once via `GameObjectClass::Find` 0x004E0F70 with the packed name), then tail-calls Build.
  - It touches no producer state, and costs and labels stay the From's.
  - Alternative for producers only: pre-swap `+0x300` in the existing FinishBuild vtable hook (`producer_rally_points.cpp:2137`, Recycler/Factory only). The APC would still need the call-site patch.
- **Risk (UNVERIFIED).** The AI ends a construction count when the *expected* type appears (`ai_construction_counter_repair.cpp:20-22`, `FUN_0068fac0`). Swapping an AI producer's output may leave the From type's count at +1.
  - V1 default: swap only for teams without AI planning, or verify `FUN_0068fac0`'s keying first.
- **Other Build sites** (PowerUp spawns, Person eject `FUN_0059d340`, ...) are not production. Leave them stock.

## F. Team pilot pool

- **Team table.** `FUN_005e0bc0(team)` returns `[0x00918370 + team*4]`.
- **Team fields.** Pilots `+0x174`: getter `0x005E1220` (pj `HudFadeGetPilots`). Max `+0x178`: getter `0x0045BBA0` (pj `HudFadeGetMaxPilots`).
- **`Team::AddPilot(n)`** 0x005E11B0 (`FUN_005e11b0.c`) clamps current to max. On a drop to 0 it plays a local alert.
  - `Team::AddMaxPilot` is 0x005E1240.
  - Both are already detoured by `coop_production_sharing.cpp`, so call through the address and the hooks run.
- **ScriptUtils wrappers.** `FUN_005cac80(team, n)` = AddPilot and returns current. `FUN_005cad10(team, n)` = AddMaxPilot.
- **Capacity sources.**
  - Barracks `FUN_004796f0` (post-ctor): `AddMaxPilot(class+0x160)` then `AddPilot(class+0x160)`. class+0x160 = `[BarracksClass] pilotHold`, 5 in stock `abbarr.odf`. Barracks removal `FUN_00479750`: `AddMaxPilot(-pilotHold)`.
  - Recycler `FUN_005ac180` also adds max pilots: ProducerClass +0x604. So the team max is not barracks-only.
  - #1102's "capped by barracks pilotHold" is in practice "capped by team max". Recommend that; a separate barracks-only cap is YAGNI.
- **"While a barracks exists".**
  - BarracksClass ctor `FUN_00479ba0.c`: signature `BARR` 0x42415252 and team slot range 0x4B..0x4F at class+0x13C/0x140.
  - So barracks present = any non-null `Team::GetSlot(0x4B..0x4F)` (pj `TeamGetSlot` 0x005E0F70). The APC deploy uses the same slot range check (`FUN_0046ffc0.c` loop `0x4b..0x50`).
- **EXU.** Nothing extra exists. Stock Lua `AddPilot`/`GetPilot`/`GetMaxPilot` cover scripts.

## G. Counting live, completed techbuildings

- **Walk.** `GameObject::objectList` (pj, global 0x00917A74, std::vector: begin `[p]`, end `[p+4]`).
  - Same walk as `producer_badges.cpp:19-20,251,339` and `service_depot.cpp:1150`.
  - Per object: team `+0x174`; class `[obj+0xF8]` (packed ODF name at class+0x30); dead if `[[obj+0xF4]+0x14] & 0x200`. The dead test is the one ClosestPower and CommTower use (`FUN_005ca740.c`, `FUN_0049bae0.c`).
- **Under construction.**
  - A producer or rig creates the object only in FinishBuild, after `UpdateBuild` counts down (pj `ProducerUpdateBuild`: only ConstructionBlob visuals until then).
  - Map-placed buildings are complete, so no partial-building state exists in BZ98. An existing object is a completed one.
  - UNVERIFIED for Lua `BuildObject`, which also creates complete objects.
- **Cost.**
  - Do not walk per menu draw. Keep a per-team state recomputed at 2-5 Hz in sim time.
  - Better: have the techbuilding tick (below) mark presence and power per object, and decay it on handle death.
  - A full walk is O(objects). Fine at 2 Hz, and it is what producer_badges does at 5 Hz.
- **Tick.** Building vtable slot 15 is Simulate (`BuildingSimulate` 0x0047FCB0 pj; slot index per `team_filter_mines.cpp:362-364`).
  - A slot-15 hook on the plain Building vtable, early-out unless the class is in the techbuilding side table, gives a deterministic sim-time tick for power polling and the pilot trickle.
  - It must go into `audit_vtable_hooks.py`. Subclass vtables do not inherit the hook; techbuilding is plain Building, so that is fine.

## H. MP gating pattern

- **Policy** (`AGENTS.md` "Policy decisions"): in a net game, active only by mission opt-in or host-authoritative `OsVersionHandshake::MpGateLiftActive()`.
- **Template.** `service_depot`:
  - Policy: `include/service_depot_policy.h:100-112` `ShouldMultiUnitService(iniEnabled, isNet, mpOptIn, mpGateLiftActive)`.
  - Active check: `service_depot.cpp:186-196`.
  - Opt-in setter: `:1119-1125` `SetDepotMultiUnitServiceNetworkEnabled`.
  - SDK export: `include/openshim_sdk_exports.inc:151`, `src/winmm.def:314`, `openshim_sdk_provider.cpp:197-199,936`.
  - Reset on mission change: `global_feature_config.cpp:751`.
  - EXU adds the Lua wrapper (check `ExtraUtils.lua` naming first).
- **SP.** The classLabel is itself the ODF author's opt-in (like pond/servicedepot), so no ini switch is needed.
  - CLAUDE.md "new features off by default" is satisfied: nothing changes unless a mod ships `classLabel = "techbuilding"` or `requireName`.
  - Flag this for the owner. If an ini switch is wanted, it is `[SinglePlayer]`, like the depot's `kIniSection` (`service_depot.cpp:52`).
- **MP when gated off.**
  - The UI grey and StartBuild reject must also stand down, so every peer takes the stock path.
  - The pilot trickle and swap run only for locally simulated teams. UNVERIFIED how Redux replicates Team pilots; co-op sharing mirrors them per peer.

---

## Proposed hook plan (V1)

1. **Class registration** (`techbuilding_class.cpp` + `_policy.h`).
   - Add the matcher to the `pond_class_label.cpp` stricmp chain, and a pending-flag branch in `PondBuildingBuildClassHook`. Keep `BLDG`, set label +0x18.
   - Read `[TechBuildingClass]` with OpenScope/RawGet: `requirePower`, `upgradeFrom1..8`/`upgradeTo1..8`, `pilotRate`, `pilotInterval`.
   - Store per packed ODF name. Rebase on #1101.
2. **Tech state per team.**
   - Add a Building vtable slot-15 hook (early-out for non-tech classes) that, every ~0.5 s sim time per object:
     - checks alive and team;
     - if `requirePower`, calls `ClosestPower` 0x005CA740 (new engine row) with obj+0x108, the team and the cached source;
     - updates a `{team -> set of active tech ODF names}` map, plus provider counts by name.
   - On a set change for a team, call AI `FUN_0069feb0(team)` and re-run the visible producer's `UpdateModeList` (vtable slot 23).
3. **Prerequisites** (key names from BZ2: `[GameObjectClass] requireCount/requireName1..N/requireText1..N`, cached lazily per class).
   - Grey: in `ProducerUpdateModeListHook` and `ConstructionRigUpdateModeListHook` (last), plus a new Armory slot-23 hook.
   - Reject: a shared StartBuild 0x005AECB0 detour, merged with `ai_build_ledger_trace`.
   - AI: a post-detour of `FUN_0069feb0` that clears `+0x6C[team]`, plus the ConstructUnit/Build backstop in `ai_construction_counter_repair`'s detours.
4. **Production swap.**
   - Call-site patches at 0x005AF206, 0x005AF6B5 and 0x004707B7 to one Build thunk that swaps the class by `(team, from)`.
   - Prove first that AI counts survive. Otherwise skip AI teams.
5. **Pilot trickle.**
   - In the same slot-15 tick, per active tech building with `pilotRate > 0`: every `pilotInterval` s, if any `Team::GetSlot(0x4B..0x4F)` is non-null, call `Team::AddPilot(pilotRate)` (clamps at max).
   - Several Launch Pads stack. Decide whether that is wanted; the default is to stack.
6. **Gating.** A policy `ShouldTechBuildingRun(isNet, mpOptIn, MpGateLiftActive())`, the SDK export `OpenShimSetTechBuildingNetworkEnabled`, an EXU wrapper, and a reset hook.
7. **New patches.json rows** (identity notes from this file): `ClosestPower`, `AiPrereqRecompute` (0x0069FEB0), `Armory UpdateModeList VTable Hook`, `Building Simulate VTable Hook`, and the 3 Build call sites. Add matching `STRESS_COVERAGE.md` rows.

Owner decisions (issue #1102): mission Lua `Build()`/`BuildAt()` and `BuildObject()` bypass prerequisites; pilot trickle from several pads stacks; the swap skips AI teams in V1; BZ2's `requireName` keys replace `requireBuilding`.

## As built (2026-12-05)

Addresses and guard bytes are the `scripts/patches.json` engine rows named here; each was read from the shipped GOG image with Rizin.

- **Label and keys.** As planned: `MatchTechBuildingClassLabel` in the pond compare chain, consumed in `PondBuildingBuildClassHook`. Only the label pointer changes. `[TechBuildingClass]` is parsed at BuildClass and kept per packed ODF name.
- **Team state.** Not a per-object tick: the object list is walked at most every 250 ms (wall clock), from the Building vtable slot 15 hook (row `BuildingVtable`; it runs for every plain Building, map props included), the UpdateModeList grey and the StartBuild gate. `ClosestPower` (row `ClosestPower`) is called during the walk for `requirePower` buildings, with the previous source cached per object. A changed team list re-runs `AiPrereqRecompute` for AI teams.
- **Grey.** Producer/Recycler/Factory and ConstructionRig through `producer_build_menu.cpp`; Armory through its own slot 23 wrapper (rows `ArmoryVtable`, `ArmoryUpdateModeList`).
- **Reject.** One shared detour, `src/patches/producer_start_build_hook.cpp`; TraceAIBuildLedger is now an observer on it. Refusal applies to human teams only: AI teams are gated at planning, because Build_ConstructUnit ignores the result. A script order is recognized by detours on ScriptUtils Build 0x005CC660 and BuildAt 0x005CC6E0 (rows `LuaBuild`, `LuaBuildAt`), which note (producer handle, class); the next StartBuild of that class by that producer passes once. Without those detours the refusal stands down (grey only). The detour goes in only when the first `requireName` ODF is read, because EXU's opt-in BuildEvents (`Game/BuildEvents.cpp`) detours the same prologue; whichever installs second fails its prologue check and stands down.
- **AI.** Post-detour of `AiPrereqRecompute` 0x0069FEB0. It runs only when the stock guard byte (the operand of the recompute's first `movzx`) is set and the prereq table exists. Unit classes come from the AI class vector (operand of row `AiUnitTypeAt`, count `AiCountsTableSizeB`), with the id from `AI GetPrereq`. Buildings come from the AI building records (row `AiBuildingTypeLoop`: id at +0, ODF name at +0x40, count `AiCountsTableSizeA`). The Build_ConstructUnit backstop was not added. UNVERIFIED: whether the planner's upgrade path (0x00691230) can still schedule a gated type.
- **Swap.** Rows `TechBuildFinishBuildStructureCall`, `TechBuildFinishBuildUnitCall`, `TechBuildApcSoldierCall` pin `ecx = class` and the `call GameObjectClass::Build`; `RedirectCallTarget` points the three calls at one `__fastcall` thunk (5 stack arguments, callee pops 0x14 like the original). The upgradeTo class comes from `GameObjectClassFindByName`, cached per mission.
- **Pilots.** ScriptUtils AddPilot 0x005CAC80 (row `ScriptAddPilot`), per active pad, timed by the slot 15 `dt`; skipped for remote copies in a network game.
- **Animation.** BuildingClass vtable slot 1 (rows `BuildingClassVtable`, `BuildingClassCreate` 0x00480080) is swapped; after the stock create, a techbuilding gets `AnimObj_Start(obj76, 4, &local)`, the call AnimBuilding's ctor 0x0046DD90 makes. That class differs from Building only in the destructor and a forwarding Simulate, and never reads its handle (+0x238, past the end of the 0x238-byte Building), so the handle is dropped. The engine stops an object's slots on delete (0x0062A0B0) and clears the table on mission unload (0x00629FE0); a loaded save runs create again.
- **Gate.** `TechBuildingPolicy::ShouldTechBuildingRun(isNet, mpOptIn, MpGateLiftActive())`; SDK export `OpenShimSetTechBuildingNetworkEnabled` (no EXU wrapper yet); reset from the mission exit seam and the feature registry.
