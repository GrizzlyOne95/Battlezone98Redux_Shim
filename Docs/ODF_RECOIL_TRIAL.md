# ODF recoil trial

## Sustained barrel spin (2026-11-04)

An authored EXU world/cockpit clip can be a complete rotation instead of a
translation. Set `recoilAnimation<N>`, `recoilCockpit<N> = true`,
`recoilSpin<N> = true`, and `recoilHold<N> = 0.15` in CraftClass. The hold is
seconds of simulation time after the last accepted shot (greater than zero,
at most two). Repeated shots renew the hold without resetting angular phase;
after the hold the current revolution completes at its rest angle. Pause,
session changes, scene/weapon lifetime and ownership use the existing recoil
controller and EXU restoration path. Default non-spin clips still restart on
each accepted shot. Author a cyclic 0..360-degree clip with quarter-turn keys
and identical end/rest geometry; use independent clips for independent guns.
This uses the existing `EXU_OdfRecoilAnimation` bridge, with no new Lua polling.
Authored helpers must stay below their original aiming/deployment drivers.

Build and host tests do not establish native visual acceptance, other weapon
producer coverage, Steam/Proton/Wine, or multiplayer support.

2026-10-21 inventory follow-up: CR `Docs/WEAPON_PRESENTATION_ROLLOUT.md` maps
159 combat carriers plus 15 armory suppliers, 61 models and 330 weapon slots.
Its generated CSV records exact hardpoints/parents, cockpit markers, clips,
translation conflicts and 56 dedicated-barrel candidates on 17 distinct nodes.
Candidates are not automatically enabled. MachineGun accepted-shot source
coverage was added alongside Cannon (which includes Mortar/SniperGun); the new
producer remains pending live proof. Walkers, light tanks and integrated pods
often need authored helper parents/clips, preserving aim/locomotion, rather
than moving a hull or whole turret. No new craft recoil keys were enabled.

2026-10-20: experimental source on `agent/odf-recoil-trial` in OpenShim and
EXU. This is a GOG 2.2.301 single-player cannon trial, not a release-qualified
feature. OpenShim Settings > Video > Muzzle Recoil (INI `[SinglePlayer]
MeshRecoil`) is the master switch, default ON in the shipped preset since
revision 10 (2026-10-26); restart required. It acts only on authored craft ODF
nodes/clips with compatible model assets. It supplies
no generic animation. Model reload and scene-lifetime acceptance remain pending.

OpenShim owns accepted cannon shots, slot selection and the simulation clock.
Node slides need only OpenShim. Authored clips additionally need the companion
EXU branch loaded by the mission (normally `require("exu")`). That bridge reuses
EXU's existing `exu.animation` world/cockpit resolver and the guarded Ogre
operations used by its FPS controllers; it does not replace the pilot FSM or
install another EXU animation clock.

## Authoring

In the ship's `[CraftClass]`, suffixes 1..5 select weapon slots 1..5:

```ini
// Generated slide on a native model node (exact case, at most 8 bytes).
recoilName1 = "AGR11BGA"
recoilDistance1 = 0.30
recoilReturn1 = 2.5
```

Distance is metres; return is metres/second. Defaults are 0.6 and 3.0.
The kick is along the node's negative local forward axis. This first adapter
requires a static translation and retains live aiming orientation. It stages
the visual pose through the existing native-to-Ogre writer; it does not write
the supplied gameplay matrix. Node mode currently targets the named world
node, not a separate cockpit node or an arbitrary Ogre-only bone.

### Recoil needs a kick

Recoil is a two-sided opt-in. The weapon declares how hard it kicks and the
craft declares where the recoil goes:

```ini
// weapon ODF
[WeaponClass]
recoilKick = 1.0        // 0..4, absent = 0 (no recoil), inherited

// craft ODF, optional per-slot override
[CraftClass]
recoilKick1 = 0.15
```

Effective kick = craft `recoilKick<N>` if present and valid, otherwise the
weapon's `recoilKick`. A kick of 0 (or none at all) means no recoil for that
shot: no node slide and no `recoilAnimation` clip. A craft value of `0`
disables a weapon that has a kick; a craft value enables a weapon that has
none. The node slide distance is `recoilDistance<N>` multiplied by the kick;
`recoilReturn<N>` is unchanged (the scaled distance must stay within 10). The
kick is taken from the weapon actually fired in that slot, so an armory swap
changes it. A value outside 0..4 or malformed logs one `recoilKick rejected`
warning and is treated as absent. `[SinglePlayer] MeshRecoil` still gates
everything. Examples: the Grizzly gatstab sets `recoilKick = 1.0`, the minigun
sets none, and the Scout sets `recoilKick1 = 0.15` for a dual-minigun chatter.
The `presentation bound` log line shows `kick=<v>`.

Alternatively, use an animation already authored into the model:

```ini
recoilAnimation1 = "recoil"
recoilPlaybackRate1 = 1.0
recoilCockpit1 = true
```

The clip starts at its kicked pose at time zero and ends at rest, matching
ISDFC's authored recoil clips. Its real length comes from EXU/Ogre. Playback
is non-looping, weight one, and uses simulation time. A new accepted shot
restarts it. The cockpit copy is optional and is resolved again when drawn.
Missing cockpit art does not suppress world playback.

For a person using `fireRecoilSniper`, OpenShim matches Redux's hardcoded pilot
profile when no `recoilPlaybackRate<N>` is authored: 0.5 animation-time units
per simulation second, a 0.967 animation-time completion limit, and the final
pose held after a shorter Ogre resource reaches its endpoint. This preserves
the stock sniper pose until the pilot controller replaces that animation.
An explicit playback-rate key still overrides the stock rate.

### Pilot sounds

A `[PersonClass]` can time sounds to the player pilot's first-person actions:

```ini
recoilSound2 = "crpbolt.wav 0.52"
drawSound1 = "crpbutn.wav"
reloadSound1 = "crpgrip.wav 0.30, crpmag.wav 0.90"
inspectSound = "crpgrip.wav 0.05, crpgrip.wav 2.80"
```

`recoilSound<N>` follows each shot, `drawSound<N>` switching to the slot,
`reloadSound<N>` each reload (each shell in `shell` mode) and `inspectSound`
the inspect clip. Each value is up to four `name.wav seconds` entries; the delay
is optional and runs on simulation time. Names are at most 15 characters. A
malformed list logs one `rejected` warning and plays nothing. Only the local
player hears them, in first person. A new action replaces sounds still waiting,
and a cancelled one drops them. Gated by `[SinglePlayer] MeshRecoil`.

### Pilot motion: random kick and lowered run carry

```ini
[PersonClass]
motionBone = "fp_proc"
moveOffset = "0 -0.055 0"
moveRotation = "-2 0 0"
kickMotion1 = "0.020 0.004 1.4 0.9 1.6"
kickSpeed1 = 30
```

`motionBone` names one bone of the first-person skeleton that rests at zero and
that **no clip keys**; put the gun and arms below it and its pivot where the
rifle should turn, such as the right hand. Without that key, or with a bone the
skeleton lacks (one warning), nothing here runs.

`kickMotion<N>` is one shot's typical peak: `back up pitch yaw roll`, in metres
and degrees. Each shot varies the size, and pulls to a different side than the
shot before; yaw and roll are the widest swing. It adds to `recoilAnimation<N>`,
so give the clip the mechanism and a small kick, and leave the rest to this.
`kickSpeed<N>` (4..80, default 26) is how fast the spring snaps and settles.

`moveOffset` (`left up forward`, metres) and `moveRotation` (`pitch yaw roll`,
degrees, positive pitch lifts the muzzle) ease in over about a third of a second
while the pilot runs or walks on the ground, and back out when they stop. The
stock person clips cut from one to the next, so an offset keyed into the run
clips would snap instead.

First person and local player only; shots leave from the same place as before.
The random stream is OpenShim's own, so it is safe online. Gated by
`[SinglePlayer] MeshRecoil`.

A present `recoilAnimationN` wins over `recoilNameN`. An empty, malformed or
unavailable explicit clip does not silently fall back to moving a node. Clips
already enabled by another controller are refused on acquisition. Remove the
legacy ISDFC recoil profile for that craft when testing ODF ownership; this
trial does not migrate those profiles automatically. Missing EXU disables only
the animation path. Shared clips/nodes recover once per simulation step;
conflicting settings for a shared controller are refused.

Accepted bounds: clip name 1..63 printable non-space ASCII characters, clip
length at most 60 seconds, playback rate greater than zero and at most 50,
distance greater than zero and at most 10, return greater than zero and at
most 100. Malformed values disable the affected path. This trial reads ship
slot settings; it does not yet supply weapon-level recoil defaults.
Weapon ODF mesh flashes are now described in [ODF_MUZZLE_FLASH.md](ODF_MUZZLE_FLASH.md).

## avtank / gatstab setup

The stock avtank ODF has `weaponName1="gatstab"`, a cannon with a 0.30-second
shot delay. The shared Toolbox `read_vdf` reader identifies its world barrel
as `AGR11BGA`, under `AGR11TUR`, with muzzle `AGR11GC1` beneath it. The prepared
override uses 0.30 m travel / 2.5 m/s return (0.12 seconds). This is a starting
value, not a visual tuning result. It follows slot one if the weapon is swapped.
The stock model is not claimed to have an authored `recoil` clip.

```powershell
# Preview only, without changing the game:
./reverse_engineering/Prepare-AvtankRecoilTrial.ps1
# Install a reversible addon/avtank.odf override:
./reverse_engineering/Prepare-AvtankRecoilTrial.ps1 -Install
# Restore using the printed receipt; refuses to overwrite a changed ODF:
./reverse_engineering/Prepare-AvtankRecoilTrial.ps1 -RestoreReceipt <receipt.json>
```

The helper reads the local extracted stock ODF or an existing loose override;
it does not distribute stock game assets or modify gatstab/model files.

### Authored clip on the stock tank

`Prepare-AvtankAnimationTrial.py` authors `osh_recoil` into a local copy of
the stock avtank skeleton. The stock `Take_001` has no animation tracks.
The helper uses the sibling Modding Toolbox skeleton codec, first requiring
a byte-identical stock round trip. It inserts identity animation-only parents
above `AGR11BGA` (world) and `AGR21bga` (cockpit); existing bone transforms,
mesh bytes and vertex weights stay intact. Both new tracks start 0.30 m back
and ease monotonically to rest over 0.12 s. `--distance` and `--duration`
customize the authored motion; the ODF playback rate scales its timing.

```powershell
python ./reverse_engineering/Prepare-AvtankAnimationTrial.py `
  --output "$env:TEMP\avtank-animation-trial"
```

The output directory must be new. It contains `avtank.mesh`, `avtank.skeleton`,
an `avtank.odf` selecting `osh_recoil` with cockpit playback, and a hash manifest.
No game files are installed by this helper. For a later live trial, temporarily
mount the matched mesh/skeleton in the test mod and use the generated ship ODF;
back up and restore every override. Do not commit the generated game assets.

Offline inspection confirmed two monotonic tracks with correct kick/rest
endpoints, preserved original clips/bone transforms, and 113 existing weighted
vertices on each barrel bone. Live clip playback, aiming coexistence and cockpit
resolution remain unverified: the user requested leaving the active co-op game
running, so the authored-clip launch was deferred. The node-slide smoke result
below does not qualify these newly authored animation tracks.

Build/deploy the complete OpenShim chain with `scripts/Deploy-OpenShim.ps1`.
For clip tests also deploy the matching EXU build to the mod's EXU location.
Enable Muzzle Recoil before launching through `BZRHarness.ps1` with
`BZR_FORCE_WINDOWED=1`. This permits only the exact-build, byte-guarded GOG/SP
cannon ODF path. Muzzle Flashes is the separate master switch for weapon-authored
mesh flashes and `muzzleRender` smoke/light. Old developer environment flags no
longer bypass either master switch. `kNativePresentationLiveQualified` remains
false for broader/legacy activation; this bounded path requires explicit ODF
configuration and opt-in settings.
Stop only the owned PID through `Stop-BZRGame -Id`; preserve other agents'
running games. See the existing weapon-presentation live qualification guide
for byte/ABI evidence collection before running the candidate.

## Checks and remaining work

Win32 OpenShim/EXU Release builds, 120/120 Windows CTests, EXU hardening
validation and its native HardeningSmoke pass. New runtime checks cover clip
priority, shared-clip timing, repeated shots, playback rate, pause and duplicate
steps, invalid clips, generated slide settings, multiplayer departure and
restoration retries after partial backend failures. These are host checks.

On 2026-10-20 an owned windowed GOG/DX11 avtank/gatstab smoke test bound
`AGR11BGA` and rendered EXU mesh flashes during normal AI cannon fire. The live
trace exposed the earlier misidentified cannon site; the corrected call and
caller frame are documented in the implementation/qualification guides.
A complete bounded baseline trace passed with no read errors or event cap.
An instrumented effects run observed 820 barrel pose writes, 0..0.300000012 m
of visual travel relative to the unchanged native node pose, and 33 completed
shots whose 64-byte firing matrices were unchanged after the bridge returned.
EXU reported 210 spawned flashes, zero failures/orphans, and zero live effects
at shutdown. Screenshots show the flash. These are smoke-test observations,
not general lifetime or descendant-motion acceptance; broader qualification remains open.

The authored fixture is
`reverse_engineering/test_missions/weapon_presentation/avtank_odf_trial.lua`.
Use it temporarily as `lcbench.lua` with the prepared ODFs, EXU on the mission's
Lua DLL search path, and locally supplied flash resources; restore those files
and the complete deployed load chain after testing. The fixture uses stock
`Attack`, not Lua `FireAt`, and contains no Lua flash producer.

Remaining checks include an existing ISDFC clip on world/cockpit targets with
its Lua recoil profile disabled, descendant motion, weapon swaps, pause, destruction,
save/load, model replacement, mission/scene transitions and SP/MP gates.
Steam, Proton and Wine remain unqualified and the exact GOG image guard
rejects other executable identities. No publication is included.
