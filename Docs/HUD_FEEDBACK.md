# Reticle and hit feedback

Experimental, opt-in native feedback for the released GOG 2.2.301 executable.
OpenShim Options → HUD → Reticle & Hits contains the controls. Stock style, reactive feedback
off and hit markers off are the shipped defaults; this combination installs
none of the new adapters.

## Player controls

All controls apply live and persist in `[Display]` in `openshim.ini`.

| Key | Menu choices | INI default |
| --- | --- | --- |
| `ReticleStyle` | Stock, Cross, Dot, CrossDot | Stock |
| `ReticleColor` | White, Green, Cyan, Amber | White |
| `ReticleSize` | Small (75), Normal (100), Large (150) | 100 |
| `ReticleThickness` | Thin (1), Normal (2), Thick (3) | 2 |
| `ReticleOutline` | Off, On | 0 |
| `ReticleOpacity` | 50, 75, 100 percent | 100 |
| `ReactiveReticle` | Off, On | 0 |
| `HitMarkers` | Off, On | 0 |
| `HitMarkerDuration` | 80, 120, 180, 250 ms | 120 |
| `HitMarkerColor` | White, Green, Cyan, Amber | White |
| `HitMarkerSize` | Small (75), Normal (100), Large (150) | 100 |
| `HitMarkerOpacity` | 50, 75, 100 percent | 100 |
| `StockReticleShader` | Off, On (Stock Shader) | 1 |

The INI also accepts reticle/hit size 50–200, opacity 25–100 and duration 60–400.
Unknown styles preserve Stock; unknown colors use White. Styling affects the
custom geometry and feedback, leaving the Stock sprite's appearance alone.
The reticle follows the engine's projected aim point and UI scale. It does
not change weapon spread, aim, projectile behavior or convergence.

Reactive feedback contracts the custom cross's gap and adds two side brackets
when the stock reticle already has an object. Brackets also work with Stock
art. The custom cross, dot and brackets turn red over an enemy and green over
an ally, using the engine's own radar-palette predicates for the local player.
Team 0 (neutral), unknown teams and objects whose perceived team differs from
their actual team (disguised units) keep the configured color, so the tint
never reveals more than the radar does. With Stock art on DX11 the sprite
itself is also recolored through the stock-art shader (below); elsewhere only
the brackets carry the tint. The tint is part of Reactive Reticle and has no
separate setting.

### Stock-art effects

With `ReticleStyle=Stock`, hit markers also ripple the weapon's own reticle
art. Each confirmed hit pops the sprite about 12 percent larger and sends up to
four copies outward, which fade as they travel. Up to four distinct targets make
the ripple wider and the pop larger. The ripple runs for twice the hit duration,
bounded to 200–600 ms, and is colored by `HitMarkerColor` and `HitMarkerOpacity`.

On DX11, `StockReticleShader=1` (default) draws the reticle through
`OpenShim_ReticleFx_fragmentHLSL4`, an optional program in the enhanced
resource payload. The sprite's own atlas material is cloned per atlas
(`OpenShim/ReticleFx/N`). The stock atlas cell is submitted through the native
sized-sprite path (`HudPaletteSizedSprite`), on a quad enlarged so the ripple
can leave the cell. Every sample stays inside that cell, so neighboring atlas
art never bleeds in. The shader recolors the art by brightness to the team
tint, flashes it toward white on the hit kick and composites the rings. Only
the visible reticle changes; other HUD sprites keep their materials.

Elsewhere, or with `StockReticleShader=0`, a missing program, a failed clone or
a mirrored/uncentered submission, the ripple uses sprite-only ghost copies. The
native palette-tint mode draws them (`HudPaletteSpriteTint`, restored after
each copy), and the stock art keeps its own colors. Without that global only the
ripple stands down. Shader constants are per material, so one shaded reticle is
drawn per frame, which is all the stock HUD submits. Mission reset drops the
cached clones; later draws clone again from the current sprite table.

Hit feedback adds short diagonal ticks (white by default), holding for half the configured
duration and fading for the remainder. A successive hit refreshes one pulse.
Each confirmed hit also kicks the ticks outward and thicker; the kick eases out
over the first 45 percent of the duration, so sustained fire reads as a pulse
per hit. Distinct victims confirmed within one duration (splash, sweeps) make
the marker larger and longer, up to four targets; repeated hits on one target
count once. The geometry stays within the shared 96-quad budget.
It requires verified health loss from the local player's weapon against
another live object. Immune/zero damage, healing, collision/environmental
damage, self damage, AI damage and stale object identities do not qualify.
There is no hit sound or damage number. Destroying a unit is reported separately by the
kill ticker (`Docs/KILL_TICKER.md`), which shares these damage wrappers.

Hit color, size and opacity are independent of reticle color, size and opacity.
Line thickness and outline still follow the corresponding reticle controls.
The subpage shows live idle, contact and sample-hit geometry using the same
draw-plan function. The sample hit is shown even when Hit Markers is off;
the preview never produces a simulation event. Stock artwork stays in game,
so Stock previews show optional feedback only. Preview panes use a fixed
design-space scale, rather than promising an exact physical pixel size for
every in-game UI scale.

The initial preview is qualified only for GOG DX11. It uses owned native
UI quads, with a guarded `UiViewReflow` adapter and a 2x2 white texture. The
stock UI shader applies BGRA correction to Ogre-generated vertex colors;
the preview compensates in its own producer without changing shared shaders.
Missing artwork, another backend or a failed guard disables only the preview.
The thirteenth row, Stock Shader, sits in the right column at y 458–500 of the
1440x1080 design space. The preview samples, their clip and the note therefore
start 20 units lower than before (clip y 510–640, note at y 650), clearing the
info box at y 690. The damage page shares that geometry.
The shared preview pool now supports 192 quads for the incoming-damage page's
one/two/three-attacker arc samples.
The existing nine-tile hub is unchanged; HUD links to this subpage, keeping
all thirteen appearance/feedback controls reachable without truncating rows.

Hit markers and damage indicators also run in network sessions (display only,
no sim writes); the
reactive contact tint and custom static reticle styles are cosmetic and run
there too. Unreadable session state fails
closed. Steam, Proton and Wine are not qualified; the initial adapter is
disabled for Steam executables and the Options rows explain that restriction.

### Kill flash

A confirmed hit that takes the victim's health from above zero to zero or
below replaces the hit ticks with a kill marker: four red bars (RGB 255,
50, 40, dark edge) above, below and beside the aim point, clear of the stock
art, at `HitMarkerOpacity` and `HitMarkerSize`, held for 1 second or `HitMarkerDuration`, whichever is longer. The ripple turns red for
its own duration. Until 2026-12-16 a kill only tinted the normal ticks for
`HitMarkerDuration` (120 ms by default), which the explosion hid. A later hit
that does not kill never cancels the marker; a new kill restarts it. The kill flag rides in
`SimDamageApplied` arg slot 2. There is no INI option.

Live tested 2026-12-16 (`Docs/LIVE_TEST_LOG.md`). Still open: a hit right after a
kill keeps the kill marker; splash and sniper kills.

## Native boundaries

`hud_feedback_policy.h` owns portable drawing, clipping, hit eligibility and
pulse timing. `hud_feedback.cpp` owns the guarded native adapter. Every engine
site is a named `engine_addresses` row in `scripts/patches.json`.

Only the first main sprite call in the released Reticle HUD callback is
redirected. The later weapon lock side markers and the 3D reticle are left to
the engine. Drawing uses the current pane, original aim coordinates and
native filled rectangles, with bounded storage and clipping. Invalid panes,
scales or coordinates retain the original submission. Shell screens suppress
custom drawing and feedback.

Hit confirmation wraps the four Building/Craft/Person/Powerup DamageAlloc
entries. Released instructions establish a distributedObject receiver at
complete-object +0x18 and two stack arguments (`RET 8`); wrappers preserve both
arguments and EAX. The producer resolves the damager through the existing
obj76 accessor, checks the local player's handle, samples normalized health
at complete-object +0x200 around the original call, and verifies the same full
handle still resolves to that object afterwards. Missing evidence skips the
confirmation. The source and damager must both exist and differ, excluding
the stock collision path.

`SimDamageApplied` is an optional in-process event, produced only while hit
markers are enabled. It never enters the SDK polling queue. The hook does no
rendering, allocation or logging; its consumer runs at the existing safe
event drain and rejects expired events before starting a pulse. Mission
transitions, resets and configuration changes clear the pulse. Career stats
need not be enabled. All four entry guards must bind before installation;
partial detour installation forwards stock calls without publishing hits.

The incoming-damage extension in `Docs/DAMAGE_INDICATORS.md` also uses these
four wrappers when enabled. So does the kill ticker (`Docs/KILL_TICKER.md`),
which, like hits and arcs, also runs in network sessions; the wrappers pass
the real session type through to the kill ticker. It stores copied directional pulses independently
of outgoing hit markers; `SimDamageApplied` retains its outgoing-only meaning.

## Qualification, 2026-10-19

Released GOG executable SHA-256:
`8D71F56C1314E69A8AD38F4EEAF20A8FF825965A84CF196E5F77EA4CC3377413`.
Static analysis was checked against live released bytes in PID 50980.
Reticle submission observed sprite 415, flags 0x250004 and UI scale 2/2.

- Release Win32 solution build passed. All 113 Windows and 92 Linux host
  tests passed; INI shipping-policy, writer and migration checks passed.
- GOG DX11 windowed fixture, PID 37744: local player fired at a stationary
  craft, then native damage resistance held health unchanged, then resistance
  cleared, then health was reduced for a lethal shot. Frida observed 109
  damage callbacks, including 32 unchanged-health callbacks. White feedback
  submissions appeared during actual damage, disappeared during immunity,
  resumed after immunity cleared and stopped after depletion. Cyan custom
  reticle submissions continued throughout. The lethal health transition was
  observed; it does not establish a separate kill-notification contract.
- Stock/Off fresh launch, PID 36000: original main reticle visibly restored;
  all four damage entries and the main draw CALL retained their original
  bytes before instrumentation. Custom CrossDot/contact art was also
  inspected in a separate live mission.
- Frontend Options, PID 4404: HUD category contains all 14 rows. Selecting a
  custom style writes the INI and installs the draw adapter without restarting.
  The style control cycles Cross → Dot → CrossDot → Stock, reporting each as
  applied.
- Guard refusal, PID 45196: deliberately mismatching only the catalog's main
  reticle CALL guard logs a stand-down. The live CALL and all four damage
  entries retain their original bytes. The deployed catalog was restored and
  its SHA-256 matched the source afterwards.
- All-class follow-up, PID 1864: sequential stationary `absilo`, elevated
  `aspilo` and `apammo` targets exercised the Building, Person and Powerup
  adapters. The captured callback sample contains 24 building, 48 person and
  48 powerup calls; health decreases and white feedback submissions were
  observed for each class. PID 528 independently exercised the powerup path.
  These fixtures use repeated local cannon fire and establish narrow adapter
  coverage, not general weapon or damage-source acceptance.
- `verify_windows.ps1` accepted deployed catalog identity, load chain and the
  absence of stale configuration. Its overall result remains FAIL because
  the development build and installed suite both report 1.0.0.53: the suite
  updater can overwrite this build. No release version was changed. The final
  DLL/catalog were redeployed and their source/deployed hashes compared.

Remaining acceptance: broad weapon/source coverage; long mission/restart/save/load
sessions; other view modes, resolutions and renderers; live multiplayer
suppression; Steam/Proton/Wine qualification. The local direct-mission pause
menu rendered black with both feedback enabled and Stock/Off. This observation
does not qualify the pause-menu path. The narrow-window Options crop observed
in this initial pass is addressed by the customization follow-up below.

Raw probes and fixture output are local scratch under ignored
`bin/hud-feedback/`; no decompiler output, game binaries or private symbols
are part of this feature.

### Customization follow-up, 2026-10-19

Frontend PID 14856 verified independent meter-color controls and the retained
Stock/Legacy switch. PID 38092 verified HUD-to-Reticle navigation, all twelve
controls, live geometry changes and independent marker-color application.
The initial subpage action sentinel collision was corrected before acceptance.
The three feedback toggle rows now default to Off when their INI keys are
absent, matching the runtime defaults. Released UI reflow bytes were captured
from PID 42864 before using the adapter.

Frontend PID 35672 visually verified corrected cyan reticles and amber
sample-hit ticks. Changing reticle opacity to 50% left marker opacity at 75%
and updated the preview immediately. Escape returned to HUD. The preview
uses owned screen widgets, and no HUD events are published by its samples.

The layout follow-up moves the twelve reticle controls onto their own page,
shortens repeated marker labels and reserves a separate preview card. Compact
window runs verified two-line descriptions contained in the info panel.
The narrow-window fit now centers the complete options canvas and maps hover
coordinates through the same transform. Its first live pass exposed a second
font-scale correction, which was removed because native fonts already fit
the viewport width. The corrected build and all 115 Windows tests pass;
final visual verification of that font correction and narrow-window click
targets was interrupted and remains pending. Reopen a page after changing
window aspect to rebuild its fit.

A frontend startup stall in PID 36164 was traced to the existing multiplayer
readiness diagnostic's thread suspension while the main thread was inside
the graphics driver. Debugger resumption allowed a graceful close; subsequent
isolated fixtures disabled that diagnostic using its existing environment
override. This work does not change the diagnostic or thread-suspension code.

## Team tint and hit pulse qualification, 2026-10-20

- Release Win32 solution build passed; all 120 Windows CTest suites passed.
- Instance6 (GOG 2.2.301, DX11 windowed), lcbench Lua fixture, CrossDot style,
  PID 52992 and a repeat run: the log reported `draw adapter installed (team
  tint ready)`. A stationary team-2 svtank 30 m ahead turned the cross and
  brackets red; a team-1 avtank in the same spot turned them green. The stock
  command line agreed in each case ("No Action Tank" and "Select Tank").
- With the player firing at the enemy, white ticks were captured popped
  outward on the confirming frame and settled closer in on the next frames.
  `Confirmed player hit` was logged. Two side attackers then produced two
  independent incoming arcs with owner ticks.

## Stock-art ripple and shader qualification, 2026-10-20

- Release Win32 plugin build passed; all 120 Windows CTest suites passed.
- Instance6 (GOG 2.2.301, DX11 windowed), lcbench Lua fixture, Stock style,
  `HitMarkerDuration=400`. The workstation was locked, so frames were captured
  in-process via Ogre `RenderTarget::writeContentsToFile` with a local-only
  build; that hook is not part of this change.
- `StockReticleShader=1`: the log reported `ripple ready` and `Stock reticle
  shader material OpenShim/ReticleFx/1 ready for sprite 415`. Over the team-2
  svtank the yellow/green stock art drew red; over the team-1 avtank it drew
  green. During fire the art flashed and copies of its arms travelled outward
  and faded between hits. The DX11 compatibility layer logs `instantiate
  declined ... reason=excluded-class` for the clone, the normal outcome for UI
  materials; the clone's own technique renders.
- `StockReticleShader=0`: the stock colors stayed unchanged over both teams, and
  each confirmed hit sent ghost copies of the stock art outward.
