# MachineGun cannon parameters

A `classLabel = "machinegun"` weapon can use the Cannon firing parameters and keep its looping fire sound.

## What a modder sets

In the weapon ODF's `[WeaponClass]` / `[CannonClass]` sections, the same keys a cannon uses:

- `shotAlternate = 1`: each weapon of the group fires in turn (needs 2+ copies of the weapon on the unit).
- `salvoCount = n`, `salvoDelay = s`: each trigger cycle fires n shots, s seconds apart.
- `shotVariance = r`: random spread, radians, per shot (yaw and pitch).
- `shotPitch = p`: fixed upward aim offset, radians.
- `shotDelay`: as for a cannon, the time for one full cycle of the group.

Any one of these opts the weapon in (shotAlternate needs a group of 2+). A machinegun with none of them (every stock Redux machinegun ODF: `shotAlternate` 0, `salvoCount` 1, no shotVariance or shotPitch) runs the stock MachineGun code, unchanged.

Campaign Reimagined already sets `shotVariance` on its `*splsmg` machineguns (0.012-0.030), which stock ignores; with this hook they get that spread.

Single player only: in a network game every MachineGun runs stock, because other clients would not run the hook. Kill switch: `OPENSHIM_DISABLE_MG_CANNON_PARAMS=1`.

## How it works (GOG 2.2.301)

- MachineGun : Cannon. The MachineGun ctor `0x0050B8D0` chains the Cannon ctor `0x0048EDA0` (FUN_0048eda0.c), which sets the cycle time `weapon+0xCC = (salvoCount-1)*salvoDelay + shotDelay`. MachineGunClass : CannonClass, so the ODF keys are already parsed into the class (`+0x78` shotAlternate, `+0x84` salvoCount, `+0x88` salvoDelay, `+0x8C` shotVariance, `+0x90` shotPitch). The MachineGunClass ctor `0x0050BFD0` (FUN_0050bfd0.c:6) chains the CannonClass ODF load `0x0048F940`, which reads shotDelay, salvoCount, salvoDelay, shotVariance and shotPitch into `+0x80..+0x90` (FUN_0048f940.c:17-21).
- `MachineGun::Simulate` `0x0050B960` (FUN_0050b960.c) ignores them: while the trigger is down it fires every `shotDelay` and holds a looping sound (flags `0x1001`) in `weapon+0xE0`.
- `Cannon::Simulate` `0x0048EFE0` (FUN_0048efe0.c) honours them: it fires only when slot counter `+0xD0` equals the weapon's group index `+0xB4`, steps the timer by `cycle / groupCount` (`+0xB8`), aims each shot `R(yaw = r*shotVariance, pitch = r*shotVariance - shotPitch)` off the muzzle (see `Docs/LASER_SIGHT.md`), and plays a one-shot sound (flags `0x1000`) on each tick a salvo shot is due.

The hook replaces MachineGun vtable `0x0087D4D0` slot 6. For an opted-in weapon it:

1. parks the shot timer `+0xC0` at -1e9 and runs the stock MachineGun Simulate, which then only starts or stops the loop sound;
2. puts the timer and the trigger byte `+0xD8` back;
3. runs Cannon::Simulate; while the loop plays (`+0xE0` non-zero) the class fire-sound name is blanked for that call, so no one-shot plays over the loop. Once the trigger is up the loop has stopped, so the rest of a salvo plays Cannon's one-shot per shot instead of firing silently.

Every save is restored in a `__finally`, so a fault in either call cannot leave the class sound blank or the timer parked.

## Limits

- Cannon::Simulate advances at most one group slot per tick (stock cannons do the same), so a very fast alternating group is capped by the frame rate: 4 barrels on `shotDelay = 0.1` need 40 slot steps a second, which a 30 fps sim cannot reach (stock machineguns fire several shots per tick instead).
- The `gtec` muzzle flash MachineGun Simulate adds for the gtechno sound is not drawn on the cannon path.

## Live checklist

- [ ] Log shows `[MG_CANNON] installed`.
- [ ] A unit with 4 copies of a machinegun ODF with `shotAlternate = 1` fires one barrel at a time in rotation; log shows `[MG_CANNON] weapon ... fires as a cannon (shotAlternate 1, group 4, ...)`.
- [ ] The loop sound starts on trigger and stops on release; no one-shot sound per shot while it plays.
- [ ] A machinegun with only `shotVariance = 0.05` sprays visibly; log line shows `shotVariance 0.0500`.
- [ ] A stock machinegun unit fires as before, with no `[MG_CANNON] weapon` line.
