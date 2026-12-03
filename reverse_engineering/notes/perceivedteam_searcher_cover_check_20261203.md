# PerceivedTeam: Redux-only cover check in the target scans (2026-12-03)

**Issue:** #1063 (DivByZero's report). Preplaced CCA mission 7 gun towers never fire in Redux; disguised AI "refuses to blow its cover".

**Correction to `perceivedteam_victim_retaliation_root_cause_20260831.md`:** that note concluded the searcher's own `perceivedTeam` is never read by target acquisition (§6.1, "Proven (negative)"). That is wrong for Redux. The Ghidra output for `FUN_00463240` folds the extra test into a hard-to-read `goto` chain. The disassembly shows it plainly.

## Finding (PROVEN, GOG 2.2.301 static disassembly)

After the stock pair

```
EnemyP(searcher, candidate->GetTeam())          // 0x0046336E
EnemyP(searcher, candidate->perceivedTeam)      // 0x00463388
```

Redux runs, at 0x00463396:

```
esi = searcher->GetPerceivedTeam()              // 0x004625B0, reads +0x180
if (esi != searcher->GetTeam()                  // vtable+4
    && !candidate->EnemyP(esi))                 // 0x004DB600 on the CANDIDATE
    continue;                                   // skip: firing would blow cover
```

The same 60-byte block appears in three functions:

| Function | Check at | Pass target | Callers |
|---|---|---|---|
| GetClosestEnemyWithin 0x00463240 | 0x00463396 | 0x004633D2 | GunTowerProcess::DoSubTask 0x004E8780 (call 0x004E8A0E, range 40000), OffensiveProcess thunk 0x00583500, TurretTankProcess 0x005F6FF0, 0x004D3B80, 0x005BFBA0 |
| copy 0x004637F0 (identical apart from addresses) | 0x00463946 | 0x00463982 | thunk 0x00614020 |
| list scan 0x00463D90 (no 1.5 counterpart found) | 0x00463E6B | 0x00463EA7 | 0x005BFBA0 |

1.5 `GetClosestEnemyWithin` 0x00406302 and `GetClosestEnemyOrMineWithin` 0x00406597 (PDB-named, clean decomp) go straight from the EnemyP pair to the `maxHealth` / `isCargo` tests. Neither has the check (PROVEN from the 1.5 decomp).

The GunTower process itself matches 1.5. Redux `0x004E8780` follows 1.5 `GunTowerProcess::DoSubTask` 0x00414DC6: the power state check, a 7–10 s scan with `GetClosestEnemyWithin(…, 40000)`, and the attack transition. (The August note's GunTower address 0x004F6470 was an advisory guess. The real slot-11 entry of the GunTowerProcess vtable 0x0087A87C is 0x004E8780.)

## Effect on CCA 7 (STRONG INFERENCE; live test pending)

The towers are team 1 with perceivedTeam 2. Every team-2 candidate fails `candidate->EnemyP(2)`, so the scan returns nothing and the tower stays idle forever. Once a shot lands, stock `SetDamageFlags` reveals the shooter, but a tower that never picks a target never shoots, so it is never revealed. A direct order (wingmen) bypasses the scan, which matches the report.

## Fix

`[Fixes] PerceivedTeamTargeting` (default on, single player only) writes `EB 3A` (jmp to the pass target) over the first two bytes of each check. Stock `8B 4D` is restored online and at mission end. The engine_addresses rows `TargetScanCoverCheck::*` pin each 60-byte block. No branch enters the blocks from outside.

UNKNOWN: whether any Redux-authored content relies on the cover check. The candidates are missions that set a perceived team expecting the unit to hold fire. That needs a content scan for `SetPerceivedTeam` users.

## Content scan (stock + Red Odyssey mission source, bz98r tree)

Source: `Battlezone_Source/BZ1/BZ1-TRO Mission Source.zip`, `BZ1_mission_source/bz98r/{base,tro}`. Teams for the CCA missions come from `bz1/base/bz1_lua_from_GBD/misns7.bzn` / `misns8.bzn`. Calls on `user` are left out because the player's craft never runs the AI target scan. The check only matters for AI units whose perceived team differs from their real team, and only if they would pick a target on their own.

| Mission | Unit (team → perceived) | Orders while disguised | Effect of the fix (= 1.5) |
|---|---|---|---|
| Misns7 CCA 7 | guntower1/2 `sbtowe` (1 → 2) | none (GunTowerProcess scan) | **Intended fix.** Powered towers engage team 2. The mission re-applies perceived 2 at every AIP change, so a tower that gets revealed can be disguised again, and with the fix it keeps firing. |
| Misns7 CCA 7 | svrecycle (0 or 1 → 2) | none | No weapons, so no change. |
| Misns8 CCA 8 | NSDF `abtowe` basetower1/2, avtower1 (2 → 1), plus non-firing power, recycler and muf | none | **Visible change.** While disguised as team 1, these NSDF towers held fire at the player's team in Redux. With the fix they fire, as in 1.5. The player's own AI still ignores them, because that side uses the unchanged double EnemyP. |
| Chinese03 | howitzers (player side → 2) after AI attach | none until `Attack(howitzer, apc, 1)` | Possible change: an idle, *deployed* disguised howitzer may fire at team-2 units in range. TurretTankProcess only scans when deployed. |
| Chinese03 | Soviet APCs (2 → 1) | `Goto(…, 1)` | Probably none (order-driven). Needs a live check. |
| Chinese06 | traitor reinforcements (1 → 2) | `Goto(path, 1)` | Probably none. If they did engage en route, the "health < 0.7" check would trigger the betrayal early. Same as 1.5. |
| Chinese05 | scouts `cvfighh` (1 → 2) | `Goto` / `Formation(…, 1)` | Probably none (order-driven). Needs a live check. |
| Chinese01 | escorts `svfigh` (1 → 2) | `SetIndependence(0)`, `Goto(…, 1)` | None. Independence 0 never self-engages. |
| Chinese02 | walker (0 → 1) | `Retreat` | None. |
| BlackDog08 | APC `cvapc` (2 → 0) | Goto, Stop, Retreat, and pilotless spells | Redux check: `EnemyP(0)` is always false, so the APC could never acquire anything. With the fix it can during idle gaps. Low impact. |
| Misn07 | wingtank2/3 (→ 1) | `SetIndependence(0)`, `Stop` | None. |

Priority 1 means "uncommandable" (`Docs/BZR_LUA_AGENT_REFERENCE.md`), not "ignore enemies". So the "order-driven" rows are expectations, not proof. No stock mission sets a disguise *in order to* make the disguised unit itself hold fire. The scripts that use disguises do it so the *other* side ignores the unit, and that side is unchanged by this patch.
