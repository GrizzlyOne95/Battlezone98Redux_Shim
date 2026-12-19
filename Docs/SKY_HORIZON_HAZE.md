# Sky horizon haze (`[DX11Enhanced] SkyHorizonHaze`)

Off by default. Visual only, single player and multiplayer (it shows nothing a
stock player could not see). Needs `HdrPipeline = 1` on DX11.

## The problem

On maps whose sky is a texture or a starfield, distant hills draw as flat grey
cut-outs with stepped, vertical edges that change shape as the player moves.
Legacy IA `fgm0658` shows it from the start position.

Two stock behaviours combine:

- **Terrain is fogged, the sky is not.** The far terrain fades to the distance
  fog colour (with `VolumetricFog`, the far froxel scatter). Sky materials draw
  unfogged (`fog_override true none` on `Sky_*`; `Effect_*` skies never fog), so
  fully fogged hills sit as flat shapes on a sky of another colour. Measured on
  `fgm0658`: far terrain RGB 55,56,61 against sky 30,34,44 down to the horizon.
- **The draw-distance cull is blocky.** `VisibilityRange` is a horizontal
  cylinder cull at terrain-cell granularity
  (`reverse_engineering/notes/trn_key_liveness_audit_20260915.md` section 4), so the
  cut-out's outline steps and pops as cells enter and leave the range.

The stock fix for this, `BackdropTexture`, is parsed but never drawn in Redux
(same note, section 3). Per map, `[Color] FogColor` set to the sky's horizon
colour hides it without code; this key fixes every map at once.

## What it does

In the HDR tonemap composite, sky pixels (depth still at the cleared 1.0) are
blended by view elevation toward the colour fogged terrain resolves to:

- weight 1 at and below the horizon, falling smoothly to 0 at
  `SkyHorizonHazeHeight` degrees (default 12, clamped 2..45);
- with volumetric fog active, the target is the far froxel slice applied as if
  the sky were geometry (`hdr * transmittance + scatter`), the same formula the
  composite uses for terrain;
- without it, the target is the Ogre scene fog colour
  (`SceneManager::getFogColour`), with depth from the shared scene-depth copy.

It works for every sky material family because it never touches materials.
Planets and sky sprites low on the horizon are hazed too.

## Keys

```ini
[DX11Enhanced]
SkyHorizonHaze = 0          ; 1 = on (OPENSHIM_DX11_SKY_HAZE overrides)
SkyHorizonHazeHeight = 12   ; band height in degrees above the horizon
```

Read at startup and on the Options reload. The log line
`[HDR] SkyHorizonHaze active (band sin=... source=volumetric|fogColour)` prints
the first frame it applies.

## Live test

`reverse_engineering/capture_sky_haze.ps1 -Dll <dll> -Label on -Haze 1` (and
`-Haze 0`, and `-VolFog 0` for the fog-colour path) captures the `fgm0658`
start view on GOG.

## TerrainCullFade

`[DX11Enhanced] TerrainCullFade = 1` (env `OPENSHIM_DX11_TERRAIN_CULL_FADE`) rescales the map's own Enhanced fog curve f into f / f(R), where R is 15 m inside the live cull range (patches.json `TerrainVisibilityRange`, 0x02CE99C8), so everything reaches the fog colour just before the cell cull removes it. It runs in the HDR composite as an extra blend toward the fog colour, measured horizontally (the cull is a cylinder). Needs `HdrPipeline`.

Why: on `fgm0180` the TRN says VisibilityRange 250 but the live cull is 375 m and the engine fog runs 175..540 m. Enhanced fog is exponential, so terrain is only ~56% fogged where it is cut. That residue is the stepped cut-out.

Limits: units and terrain at the same distance get the same extra fog, so units past ~250 m are more fogged than stock; ridges near the cull fade out; 1-px silhouette lines can remain at the cut edge.
