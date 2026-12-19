# Cloak special item (`[WeaponClass] classLabel = "cloak"`)

OpenShim modding enhancement for BzE compatibility (issue #1590). BzE's `cloak` is a special item that is a Phantom VIR and a RED Field in one: while it is on, the vehicle is hidden like a Phantom VIR and off the radar like a RED Field. Stock Redux does not know the class, so a BzE weapon ODF such as `icloak.odf` does not load there.

This is not TRO's craft cloaking (`cloakAllowed`, `cloakTime`), which Redux already has.

Status: implemented and unit tested, not live-tested. Everything below that needs the game is UNVERIFIED until the checklist at the end passes.

## Options

- No ini option. An ODF without `classLabel = "cloak"` is untouched, and stock Phantom VIR and RED Field items behave as before.
- Kill switch: environment variable `OPENSHIM_DISABLE_CLOAK_CLASS=1`. `cloak` is then an unknown class label, as in stock Redux.
- Network games: the effect is off unless the mission calls the SDK opt-in `OpenShimSetCloakClassNetworkEnabled(TRUE)` on every machine, or the host runs `[Multiplayer] LiftGatesWhenAllOpenShim = 1` with every peer on the same OpenShim build. See "Multiplayer".

## ODF

```ini
[WeaponClass]
classLabel = "cloak"
; everything else as for a Phantom VIR weapon ODF

[SpecialItemClass]
; the stock special item keys: ammo cost, trigger delay, sounds
```

The class adds no keys of its own (BzE's did not either). It is a toggle, `ammoCost` drains per second while it is on, it switches off when the ammo runs out, and it switches on and off at once, with no fade. All of that is the stock special item's own code.

## How it works

A cloak ODF is built by the stock `ImageRefractClass`. The class keeps the 4CC `IREF` and its label is stamped `cloak`. Redux's unit AI switches on a weapon's 4CC (0x00604130; 0x00605270 looks for `IREF` or `RDMP` to use a special item), so a cloak is handled there as a Phantom VIR. BzE's own 4CC `CLOK` is not used: Redux would send an unknown code down its ordinary-weapon path.

Two call sites inside `WeaponClass::Find` (0x00611E30) are redirected. Nothing else in the engine is written.

| Site | Stock | Redirect |
|---|---|---|
| 0x0061200E, row `WeaponClass::Find class-label comparison` | `call [_stricmp]` on a registered class's label and the ODF's `classLabel` | the same compare, and `cloak` also matches the registered `imagerefract` class |
| 0x00612028, row `WeaponClass::Find class build dispatch` | `mov ecx,[ebp-44h]; mov eax,[edx+4]; call eax`: the matched class's `Build(lo, hi)` | calls the same slot, then moves a class built for a cloak ODF onto an OpenShim copy of the `ImageRefractClass` vtable |

The class copy's `BuildWeapon` slot (2) moves each weapon it builds onto an OpenShim copy of the 17-slot `ImageRefract` vtable:

| Slot | Stock | Cloak |
|---|---|---|
| 14 Activate | 0x004F2D20: sets 0x1 on the vehicle model's child parts, then `0x40000400` on the root | the stock call, then the RED Field's `0x20000001` on the root |
| 16 Deactivate | 0x004F2D70: clears 0x1 on every part and `0x40000400` on the root | the stock call, then clears `0x20000001` |
| 0 destructor | 0x004F2C40: switches an active item off with the stock Deactivate | clears `0x20000001` first when the item is on, then the stock destructor |

Every other slot is a `jmp [stock slot]` thunk, and the wrapped slots call the stock slot they read at call time. The stock vtables are never written.

Cleanup, case by case:

- **Switched off:** the special item's Simulate calls Deactivate (slot 16).
- **Out of ammo:** the stock ammo check clears the item's "on" request, and the next Simulate calls Deactivate.
- **Removed or vehicle destroyed:** the weapon's destructor (slot 0).

Install fails closed: if either site does not hold the stock bytes, if the two sites are not 0x1A bytes apart, or if a vtable row is not the expected RTTI type and slot count, nothing is written and `cloak` stays an unknown label. The log names the reason.

Known limits:

- **Two specials on one vehicle.** The cloak clears the RED Field bits when it goes off, and its own cleanup looks at the Phantom VIR marker. A vehicle that mounts a cloak together with a separate stock RED Field or Phantom VIR and runs both at once can be left with the other item's state wrong. A vehicle with one special is not affected.
- **The network gate is read when the cloak is switched on.** A gated cloak sets no state and drains nothing, but the stock special item still plays its "on" sound, and a cloak that was on when the gate closed stays on until it is switched off.

## Multiplayer

A peer without OpenShim does not know the class: its copy of the vehicle has no such weapon. So content that uses `cloak` in a network game needs OpenShim on every machine, and players without it still need a stock item in its place.

The effect is balance-changing, so it follows the standard gate: single player, or a network game where the mission opted in (`OpenShimSetCloakClassNetworkEnabled`, cleared at mission end) or the gates are lifted (`MpGateLiftActive()`). Without either, a cloak in a network game mounts and toggles but sets no state and drains no ammo; the log says so once.

There is no EXU Lua wrapper for the opt-in yet.

## Evidence

| Claim | Source |
|---|---|
| Redux Phantom VIR sets `0x40000400` on the owner's +0x14 word, with 0x1 on the child parts only | `ImageRefract::Activate` 0x004F2D20, GOG 2.2.301 |
| Redux RED Field sets `0x20000001` | `RadarDamper::Activate` 0x005B1D30 |
| Each stock item's "is active" test reads only its own top bit | 0x004F2CE0 (`0x40000000`), 0x005B1CF0 (`0x20000000`) |
| BzE's cloak sets 0x1 on every part and `0x400 \| 0x1` on the root, and clears them when switched off or destroyed | BzE 1.3.9.1 0x00587760, 0x00587790, 0x005876F0 |
| BzE's class is 4CC `CLOK`, label `cloak`, with no keys of its own | BzE 1.3.9.1 0x00587570, 0x005875D0 |
| The toggle, the per-second drain and the switch-off at empty ammo are the special item's | `SpecialItem::Simulate` 0x005D9990 and 0x005D9930 |

So Redux still uses the two states the issue names (0x400 and 0x1) and adds one marker bit per item.

## Not copied from BzE

BzE's craft update (1.3.9.1 0x004B8CA0) sets the carrier's enabled-weapons mask (+0x34) to 0 on every tick while a mounted cloak is on, and back to the mask of mounted weapons (+0x2C) when it is off. So in BzE the vehicle's weapons do not fire while it is cloaked. This build does not do that: a cloaked vehicle can still fire.

Two things to settle before copying it:

- Redux fires only weapons that are both selected and enabled (`Carrier::TriggerSelected` 0x00511FC0). With the mask at 0 that path would not reach the cloak's own trigger either. How BzE lets the player switch the cloak off again was not confirmed.
- BzE rewrites the mask on every tick for any vehicle that mounts a cloak, which overrides anything else that disables a weapon.

## Live test checklist

1. Copy a stock Phantom VIR weapon ODF, or use BzE's `icloak.odf`, with `classLabel = "cloak"`, and mount it on a unit. The mission loads and `openshim.log` has `[CLOAK] installed classLabel=cloak` and `weapon ODF "..." built as classLabel=cloak`.
2. Switch it on: the unit is hidden like a Phantom VIR and leaves the enemy's radar like a RED Field. The log has `cloak on ... -> 0x6000xxxx`.
3. Switch it off: both effects end. The log has `cloak off`.
4. Leave it on until the ammo runs out: both effects end by themselves.
5. Pick up another special while it is on, and destroy a unit while it is on: no crash, and the replaced unit is visible and on the radar.
6. Stock Phantom VIR and stock RED Field on other units behave as before.
7. With `OPENSHIM_DISABLE_CLOAK_CLASS=1`: the log has `classLabel=cloak off`, and the game's own log reports the unknown class label.
8. Network game without the opt-in: the item mounts, switching it on does nothing, and the log has `cloak left off`.
