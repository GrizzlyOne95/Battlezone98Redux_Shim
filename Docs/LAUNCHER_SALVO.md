# Launcher salvo and shot variance

A lock-on launcher weapon (`classLabel` `launcher`, `thermallauncher` (Hornet) or `imagelauncher` (Shadower)) can fire a salvo and spread its rounds, with the keys a Cannon uses. Battlezone 1.5 added the same keys to launchers.

## What a modder sets

In `[WeaponClass]` or `[LauncherClass]` (also read: `[ThermalLauncherClass]`, `[ImageLauncherClass]`; the first section that has the key wins):

- `salvoCount = n`: each release with a lock fires n rounds (capped at 32).
- `salvoDelay = s`: seconds between rounds of a salvo (default 0: all in one tick).
- `shotVariance = v`: random spread in radians on every round, as Cannon: yaw and pitch each `r * v`, r from the engine's spread table.

`salvoCount > 1` or `shotVariance > 0` opts the weapon in. Every stock ODF sets neither and runs the stock code unchanged. `shotDelay`, `lockDelay`, `coneAngle` and `targetCount` keep their stock meaning; the clock takes `shotDelay` once per salvo.

Single player only: in a network game every launcher runs stock. Kill switch: `OPENSHIM_DISABLE_LAUNCHER_SALVO=1`.

## How it works (GOG 2.2.301)

`Launcher::Simulate` `0x004F82D0` is slot 6 of the Launcher, ImageLauncher and ThermalLauncher vtables. On a release with a lock it fires one round at the locked target and clears the lock; the class loader `0x004F8BC0` reads none of the three keys, so the hook reads them from the ODF itself (once per class).

For an opted-in class the hook runs the same fire logic itself (same clock, lock, trigger, aim gate, ammo check, fire sound, ammo debit, muzzle matrix, ordnance factory and target handoff `0x004DA060` then `0x0056A490`), with Cannon's spread rotation applied to the muzzle matrix. With `salvoCount > 1` it keeps the rest of the salvo per weapon and fires one more round each `salvoDelay`, each one paying ammo and aimed at the same target. The fire sound plays once per salvo, as Cannon's.

A salvo stops early when:

- ammo is below the shot cost,
- the target handle no longer resolves (target destroyed): the rest is not fired,
- the weapon's class, owner or ordnance changed (weapon swapped or freed).

## Limits

- RadarLauncher (Comet) uses different code and is not covered.
- Salvo rounds are back-dated within the tick as Cannon's are: a round that fell due t seconds before the end of the tick starts where the launcher was then (position only, from the holder's velocity; the spin over that time is not undone) and flies t on its first update, so rounds closer together than a frame leave spaced along the path. They do not re-check the aim gate (Cannon's salvo rounds do not either).
- Salvo state is not saved: a salvo in flight during a save is not resumed on load.
- The fire sound plays once per salvo.

## Diagnostics

The first 64 diagnostic lines of a session are logged under `[LAUNCHER_SALVO]`: each opted-in weapon's first tick, `salvo start` (target handle and object, ammo, class and round cost), the first few `salvo tick` lines of each salvo, every `salvo round`, and every `salvo cancel` with its reason (weapon changed, ammo, target handle no longer resolves, engine call faulted, Simulate not called for 2 s). The first 8 stock launcher releases are logged as `stock <odf> ... released lock` with ammo before and after, to compare with an opted-in weapon in the same run.

## Live checklist

1. Log has `[LAUNCHER_SALVO] installed (3 of 3 launcher vtables; ...)`.
2. Stock Hornet and Shadower: one round per release, no `opts in` line.
3. A copy of `ghornet.odf` with `salvoCount = 3`, `salvoDelay = 0.25`: log has `<odf> opts in: salvoCount 3, ...`; one release fires 3 missiles 0.25 s apart at the locked target, and ammo drops by 3 rounds.
4. Same ODF with `shotVariance = 0.1`: rounds leave visibly spread.
5. Kill the target after the first round: no more rounds fire and no ammo is spent.
6. Run dry mid-salvo: the salvo stops, no crash.
7. Multiplayer: the opted-in ODF fires one round (stock).
8. `OPENSHIM_DISABLE_LAUNCHER_SALVO=1`: `disabled by environment`, stock behaviour.

### Results (2026-12-08, Steam 2.2.301, CR `sxshow.bzn`, AI `avfigh` with miniguns disabled attacking an `svscav`)

- 1: passed (`installed (3 of 3 launcher vtables ...)`).
- 3: passed. `zhrnsalv opts in: salvoCount 3, salvoDelay 0.250, shotVariance 0.0300`; `salvo start` then two `salvo round ... fired` lines; ammo 700 -> 575 -> 450 -> 325 within 0.5 s (heatmsl ammoCost 125).
- 8: passed. With the kill switch the same ODF fires one 125-ammo round per release, as stock.
- 2: not observed. The stock `ghornet` control never locked in this layout (it does not fire with or without the hook), a fixture limit.
- 4-7: not run. Spread needs a visual check; target death, running dry and multiplayer are covered by code review only.

### Sub-frame back-dating (2026-12-08, Steam 2.2.301, CR `sxshow.bzn`)

- Installed and opted in (`zhrnsalv`: salvoCount 6, salvoDelay 0.004); no fault in 3 runs.
- Not observed: the AI fighter (CR `avfigh` with miniguns removed) never locked with the launcher, so no salvo fired. Back-dating is covered by code review against the Cannon/ChargeGun salvo (`0x0048EFE0`, `0x0048FEC0`) only.

