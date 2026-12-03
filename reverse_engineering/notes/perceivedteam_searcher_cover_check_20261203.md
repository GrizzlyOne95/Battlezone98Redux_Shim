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
