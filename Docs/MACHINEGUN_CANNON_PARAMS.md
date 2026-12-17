# MachineGun cannon parameters

A `classLabel = "machinegun"` weapon can use the Cannon firing parameters and keep its looping fire sound, and any machinegun can play a dry-fire sound when it is out of ammo.

## What a modder sets

In the weapon ODF, the same keys a cannon uses. The section matters: the game ignores a key in the wrong one.

- `[WeaponClass]` `shotAlternate = 1`: each weapon of the group fires in turn (needs 2+ copies of the weapon on the unit).
- `[CannonClass]` `salvoCount = n`, `salvoDelay = s`: each trigger cycle fires n shots, s seconds apart.
- `[CannonClass]` `shotDelay`: as for a cannon, the time for one full cycle of the group.

Either one opts the weapon in (shotAlternate needs a group of 2+). A machinegun with neither (every stock Redux machinegun ODF: `shotAlternate` 0, `salvoCount` 1) runs the stock MachineGun code, unchanged.

`shotVariance` (random spread, radians) and `shotPitch` (fixed upward aim offset, radians) need no hook: stock `MachineGun::Simulate` already applies both to every shot (FUN_0050b960.c lines 131-139, the same rotation Cannon uses), and they keep working on the cannon path. They do not opt a weapon in. Campaign Reimagined's `*splsmg` machineguns (shotVariance 0.012-0.030) are therefore unaffected by this hook.

Single player only: in a network game every MachineGun runs stock, because other clients would not run the hook. Kill switch: `OPENSHIM_DISABLE_MG_CANNON_PARAMS=1`.

## How it works (GOG 2.2.301)

- MachineGun : Cannon. The MachineGun ctor `0x0050B8D0` chains the Cannon ctor `0x0048EDA0` (FUN_0048eda0.c), which sets the cycle time `weapon+0xCC = (salvoCount-1)*salvoDelay + shotDelay`. MachineGunClass : CannonClass, so the ODF keys are already parsed into the class (`+0x78` shotAlternate, `+0x84` salvoCount, `+0x88` salvoDelay, `+0x8C` shotVariance, `+0x90` shotPitch). The MachineGunClass ctor `0x0050BFD0` (FUN_0050bfd0.c:6) chains the CannonClass ODF load `0x0048F940`, which reads shotDelay, salvoCount, salvoDelay, shotVariance and shotPitch into `+0x80..+0x90` (FUN_0048f940.c:19-23).
- `MachineGun::Simulate` `0x0050B960` (FUN_0050b960.c) ignores shotAlternate and salvo: while the trigger is down it fires every hardpoint every `shotDelay` (each shot aimed with shotVariance/shotPitch, lines 131-139) and holds a looping sound (flags `0x1001`) in `weapon+0xE0`.
- `Cannon::Simulate` `0x0048EFE0` (FUN_0048efe0.c) honours them: it fires only when slot counter `+0xD0` equals the weapon's group index `+0xB4`, steps the timer by `cycle / groupCount` (`+0xB8`), aims each shot `R(yaw = r*shotVariance, pitch = r*shotVariance - shotPitch)` off the muzzle (see `Docs/LASER_SIGHT.md`), and plays a one-shot sound (flags `0x1000`) on each tick a salvo shot is due.

The hook replaces MachineGun vtable `0x0087D4D0` slot 6. For an opted-in weapon it:

1. parks the shot timer `+0xC0` at -1e9 and runs the stock MachineGun Simulate, which then only starts or stops the loop sound;
2. puts the timer and the trigger byte `+0xD8` back;
3. runs Cannon::Simulate with the class fire-sound name (`+0x58`) blanked for that call, so Cannon's one-shot (FUN_0048efe0.c lines 63-73) never plays: the loop is the only fire sound. The rest of a salvo after release fires silently, and if the loop sound fails to start (a missing sound file) the cannon path is silent too.

Every save is restored in a `__finally`, so a fault in either call cannot leave the class sound blank or the timer parked.

## Limits

- Cannon::Simulate advances at most one group slot per tick (stock cannons do the same), so a very fast alternating group is capped by the frame rate: 4 barrels on `shotDelay = 0.1` need 40 slot steps a second, which a 30 fps sim cannot reach (stock machineguns fire several shots per tick instead).
- The `gtec` muzzle flash MachineGun Simulate adds for the gtechno sound is not drawn on the cannon path.
- Mid-salvo (salvoCount > 1), Cannon::Simulate reaches its sound call before its ammo check (FUN_0048efe0.c lines 66-73, then 87-88), so a stock cannon plays one "click" with no round when it runs dry. With the one-shot blanked that click is silent; set `dryFireSound` for an audible one.

## dryFireSound (any machinegun)

```
[WeaponClass]
dryFireSound = "click.wav"
```

- Read from `[WeaponClass]`, else `[MachineGunClass]` (stock machinegun ODFs keep `fireSound` in `[WeaponClass]` and have no `[MachineGunClass]` section). Read on the first dry press of each weapon class and cached for that class; an ODF that cannot be read counts as no key (logged once).
- Plays once per trigger press while the weapon's ammo is below one shot's cost (`ammo` = `[weapon+0xD4]+0x210` xor `0x33333333`, FUN_00417c80; cost = ordnance `+0x4C`, FUN_0050b960.c line 44), and once when ammo runs out with the trigger held. Holding the trigger does not repeat it. A unit with several copies of the weapon clicks once (at most one click per unit per 100 ms).
- Played as Cannon plays its one-shot: control flags `0x1000`, priority `0x41` on the player's own unit (FUN_0048efe0.c lines 66-73). Stock ignores PlayGlobalSound's return value (FUN_0043aa30 returns 0 when the sound system is off or the voice cannot be created or started), so the log's "sound returned no handle" is not by itself a fault. In the background test harness every click on an enemy turret returned 0, so the audible click is UNVERIFIED until heard in play.
- Absent key: nothing plays (stock behaviour). The name is at most 15 characters (a 16-byte field, as `fireSound`); a longer value or one with a blank inside is logged and ignored.
- Works on every machinegun, stock path or cannon path. Single player only. If a needed engine function does not resolve, the install line says `dryFireSound off` and the cannon path still installs.

## Live checklist

- [ ] Log shows `[MG_CANNON] installed`.
- [ ] A unit with 4 copies of a machinegun ODF with `shotAlternate = 1` fires one barrel at a time in rotation; log shows `[MG_CANNON] <odf> fires as a cannon (shotAlternate 1, group 4, ...)`.
- [ ] The loop sound starts on trigger and stops on release; no one-shot sound per shot while it plays.
- [ ] A machinegun with only `shotVariance = 0.05` stays on the stock path (no `fires as a cannon` line) and still sprays.
- [ ] A stock machinegun unit fires as before, with no `fires as a cannon` line.
- [ ] Install line says `dryFireSound on`.
- [ ] A machinegun with `dryFireSound` set and no ammo: one click per trigger press (once for a 4-gun turret), none while held; log shows `[MG_CANNON] <odf>: dryFireSound "..."` once.
- [ ] Firing until empty with the trigger held: one click as the ammo runs out.
- [ ] A machinegun without the key and no ammo stays silent.
