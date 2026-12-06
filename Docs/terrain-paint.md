# Four-material terrain painting prototype

This experimental DX11 path blends four independent, repeating diffuse
materials across native terrain using a saved RGBA weight map. Painting is
continuous across stock tile boundaries and uses actual native vertex X/Z
positions plus cluster translation. Camera position, native tile orientation
and atlas rectangles do not determine the new diffuse coordinates.

Enable the existing **HD Terrain Tiles** option, select the generated manifest
through `[Terrain] TerrainHdManifest`, and restart. **Terrain Tessellation**
works alongside it. The original tile-array mode remains supported.
There are no new INI keys. Stock heights, collision, indices, AI and gameplay
terrain files are unchanged. Native packed UVs are still independently audited
before installation and retained for auxiliary maps and shadow-only passes.

Paint weights can be drawn by hand (below) or **generated from each map's own
MAT tile layout** (see [Automatic paint](#automatic-paint-from-the-maps-mat-layout)),
and one manifest can carry many maps (see [Multi-map manifests](#multi-map-manifests)).

## Build and paint

1. Capture the target mission using `OPENSHIM_TERRAIN_HD_EXPORT` as described
   in [terrain-hd-tiles.md](terrain-hd-tiles.md). The updated exporter includes
   `paintMap`: native world bounds in metres, row order and a terrain fingerprint.
   Older captures without this field cannot author a paint pack.
2. Build a pack using Python and Pillow:

```powershell
python scripts/Build-TerrainPaintPack.py `
  --capture build/terrain-paint/misn04-capture.json `
  --recipe scripts/terrain-packs/mars-paint.json `
  --source-root '<your ground texture directory>' `
  --output build/terrain-paint/mars --size 2048 --weight-size 1024
```

3. Open the generated `openshim_mars_paint_editor.html` in a current browser.
   It is self-contained and works offline. Pick sand, soil, gravel or rock;
   set brush radius in metres and strength; drag to paint. The coloured view
   is a top-down weight preview with material thumbnail swatches, not a
   rendered view of the game or a heightmap. Minimum Z is the top row, and
   maximum X is the right edge. Undo/redo retains twelve strokes.
4. **Save weights PNG**, then rebuild with `--weights '<saved PNG>' --force`
   added to the command. This uses the edited weights instead of the example
   recipe strokes. The exporter normalizes all pixels to a total weight of 255.
5. Copy only the four `*_layer0..3.png` files and `*_control.png` to a registered
   Ogre resource directory, and the main manifest beside the game executable.
   Set `TerrainHdManifest = openshim_mars_paint.json`, enable HD Terrain Tiles,
   and restart the target mission. The weight source, project JSON and editor
   are authoring files and need not be installed as game resources.

The provided Mars recipe references the user's local 4K albedo ZIP members;
it contains no artwork. It starts from rocky soil and adds several broad soft
patches to demonstrate blending. It does **not** convert the mission's existing
tile layout to weights; `Build-TerrainAutoPaint.py` does. Preserve original gameplay MAT/HG2/TRN files. Artwork,
game captures and generated packages remain local and are never committed.

The adjacent project JSON records material sources/hashes, repeats, dimensions
and map identity. Repeats are independently specified for the four layers in
the recipe (`repeatMeters`). The material textures and editable paint map
have independent authoring resolutions. The browser's PNG codec stores raw
RGBA bytes: PNG alpha represents the fourth layer's weight, so ordinary canvas
export or image compositing would lose the first three channels wherever that
weight is zero. Save/load preserves those transparent RGB pixels.

## Automatic paint from the map's MAT layout

`scripts/Build-TerrainAutoPaint.py` generates the RGBA control map, the terrain
fingerprint and the bounds from the map files alone: no hand painting and no live
capture. It only reads `<map>.hg2`, `<map>.mat` and `<map>.trn`.

```powershell
python scripts/Build-TerrainAutoPaint.py `
  --recipe scripts/terrain-packs/mars-autopaint.json --source-root '<ground texture directory>' `
  --output build/terrain-paint/mars-auto --prefix openshim_mars_auto `
  --map misn04='<CR>/Missions/misn04' `
  --map misn05='<CR>/Missions/misn05.hg2,<stock>/misn05.mat,<stock>/misn05.trn' `
  --map misn06='<CR>/Missions/misn06' `
  --map misn04_stock='<stock>/misn04' --map misn05_stock='<stock>/misn05' --map misn06_stock='<stock>/misn06'
```

`--map NAME=STEM` reads `STEM.hg2/.mat/.trn`; `--map NAME=HG2,MAT,TRN` names the
three files, which is needed when a mission overrides only some of them (Campaign
Reimagined overrides `misn05.hg2` but not its MAT or TRN). `--capture NAME=FILE`
cross-checks that map against an `OPENSHIM_TERRAIN_HD_EXPORT` capture and
declines on any disagreement. The output is one multi-map manifest
(`<prefix>.json`), four layer PNGs (plus four normal+height PNGs in the material form) shared by every map, one control PNG per
distinct layout (maps with identical MAT layouts share one) and, for touch-up, one
standalone editor per map preloaded with the generated weights. Install the
manifest beside the executable and the PNGs next to it, as for a hand-painted pack.
The recipe's layer art can be the same ZIP members as `mars-paint.json` or plain
`file` entries.

**Tile index to layer.** A MAT cell word holds base type (bits 15-12), next type
(11-8) and a cap/diagonal bit (7); the TRN maps `(type, kind, next, variant)` to the
atlas tile, so the atlas tile index carries no information beyond that key. The
recipe therefore maps the TRN's texture *types* to the four layers
(`typeWeights`, with `typeNames` as a guard that the TRN still means what the recipe
assumes) and blends a transition cell between its two types (`transition.cap` and
`transition.diagonal` give the next type's share). Mars: Sandy -> dune sand, Rocky ->
rocky soil, Geyser and Base -> gravel, Rock mountain -> cracked rock. Cells naming a
type the TRN never defines (stock `misn04` has nine, in its last column) take
`undefinedTypeWeights`; a layout with more than 1% such cells is declined. The
per-cell weights are rasterized into the map's world bounds and blurred with a
Gaussian (`blurMeters`, default 12 m, about half a cell) for soft transitions.
Skirt cells outside the file take `outsideWeights`.

![Generated weights (misn04, misn05, CR misn06) beside the hand-painted misn04 set](images/terrain_autopaint/weights_overview.png)

### Native terrain frame (measured)

These facts were measured on stock `misn04` and are what the generator uses:

- File sample `(sx, sz)` sits at world `X = 5 * (sx - 128 * zonesX)` and
  `Z = -5 * (sz - 128 * zonesZ)` metres. **Rows run toward -Z**: HG2/MAT row 0 is the
  most positive Z of the file. An `OPENSHIM_TERRAIN_GEOMETRY_EXPORT` snapshot of one
  zone matched the HG2 heights at all 66,049 of its vertices for exactly this
  mapping, and for no sign or offset variant around it. The first auto-paint draft
  assumed rows ran toward +Z; the snapshot caught it.
- The engine builds a `(zonesX + 1) x (zonesZ + 1)` grid of 256-sample zones. Zone
  `i` starts at file sample `256 * i - 128` and its mesh vertices begin two samples
  (10 m) later, so a MAT cell `c` covers mesh samples `4c + 2 .. 4c + 6`. Samples
  outside the file read as zero. Stock `misn04` therefore has 20 zones and bounds
  `-3190, -2570, 3210, 2550`; the general bounds are `5 * (-126 - 128 zx)`,
  `-5 * (130 + 128 zz)`, `5 * (130 + 128 zx)`, `5 * (126 + 128 zz)`.
- MAT cells align with the HG2 sample grid (cell `c` is sample `4c`): the correlation
  between MAT rock cells and height slope is 0.69 at zero offset and 0.31 if the rows
  are flipped.
- Mission files are looked up by the name inside the BZN (`TerrainName` in a text
  BZN, the embedded mission name in a 1.5-era binary one), not by the launch
  argument. A test mission with its own terrain files needs a text BZN naming them.

### Offline fingerprint

`terrain_fingerprint()` reproduces `CaptureTerrainPaintMap()` from the HG2: FNV-1a
over the zone count, then for each zone in `(x, z)` order its coordinates and its
256 x 256 height samples masked to 12 bits (row-major). Samples outside the file
read the TRN pad height, `(int)([Size] Height / 0.1)` (0 when absent): the engine
fills unloaded zones with a default zone of that height (Titan and `misn05` use
`Height=50`, a pad of 500). It matches the
in-game value for stock `misn04` (`73f9729303821983`, the hand-painted pack's
fingerprint), confirmed again by a live capture (`zoneCount` 20, same bounds). No
game launch is needed to author a pack for a map whose HG2 is at hand. The sample
storage origin is still excluded, as in the runtime.

The hash covers every height, so **Campaign Reimagined's own HG2s have different
fingerprints from stock** even though their MAT/TRN may be identical. A pack built
for stock `misn04` declines on the CR campaign mission (the guard working); list
both versions as separate map entries.

| Map | Zones | Stock fingerprint (live) | CR fingerprint (live) |
|---|---|---|---|
| `misn04` | 4x3 | `73f9729303821983` (matches offline) | `cd7f44e80ffb7fc1` (matches offline) |
| `misn05` | 3x3 | `04e39ffb0e80a25e` (matches offline) | `5e4ef40b581c2c36` (matches offline) |
| `misn06` | 4x4 | `9c77ccbdec3593fe` (matches offline) | `47910f1f7563463d` (matches offline) |

`misn05` and every Titan map disagreed until the pad height was modelled; all
listed maps now reproduce offline. `--capture NAME=FILE --trust-capture` remains
for a map the offline model cannot reproduce: read the live fingerprint and
bounds from the decline message or capture once with `OPENSHIM_TERRAIN_HD_EXPORT`.

## Full material form (9 slices)

The auto-paint builder emits the full material by default (`"diffuseOnly": true`
in a recipe keeps the five-slice form):

| Slice | RGB | A |
|---|---|---|
| 0-3 | layer colour (sRGB) | specular mask, `(1 - roughness) * specularScale` |
| 4 | control weights (RGBA) | |
| 5-8 | tangent normal, `rgb * 2 - 1`, +x along world X, +y along world Z | height, median 0.5, 1st..99th percentile stretched to 0..1 |

`paint.heightBlend` (default 0.5, range 0..4) lifts each weight by its layer
height, keeps only layers within 0.2 of the tallest and renormalizes, so rock
crests poke through dust inside transitions instead of cross-fading. The same
blend drives the pixel shader and the tessellation domain shader.
`paint.heightMeters` (per layer, 0..32) is the peak-to-peak displacement. With
`[Terrain] TerrainMicroRelief = 1`, the domain shader reads the height slices
from the same array (bound to DS `t127`), blends them like the pixel shader and
displaces by `(h - 0.5) * heightMeters`, scaled by `microReliefAmplitude / 0.25`.
Each layer reads one fixed mip, chosen from the tessellated vertex spacing and
repeat length, so shared patch edges always agree and no cracks open.

In the material form the paint replaces the stock normal and specular atlas
samples, and the cotangent frame follows the paint UVs.

### Triplanar slopes

In Enhanced passes with IBL (which declare the view normal and the inverse
view), every layer is projected three ways and blended by `|n|^4` of the world
normal, with slivers under 3% dropped. Ground flatter than about 30 degrees
keeps the single top projection, which is the original world-XZ mapping, so
flat terrain looks and costs the same. Cliffs get side projections, (z, y)
and (x, y), instead of stretched XZ streaks; u is mirrored on far faces.
Colour, specular and the height-blend heights use all three; normals are
combined per projection with the whiteout blend and returned in a frame around
the geometry normal that matches the original +X/+Z frame on flat ground.
Native world Y reaches the pixel shader through the atlas rect's x and the
slice index, both unused in paint mode, so camera-relative rendering does not
matter. The control weights and the domain-shader displacement stay in world
XZ. Glow, vertex-lit and retro passes keep the top projection.

Layer recipe fields:

- `normal`, `height`, `roughness`: an archive member name, or a full source
  entry. When omitted, members are found by suffix swap (`_BaseColor` to
  `_Normal`, `_Displacement`, `_Roughness`; Poly Haven `diff` to `nor_gl`,
  `disp`, `rough`, also next to a loose `file`, as in `_diff_2k.png`).
- Normal X and Y are each checked against the height gradient and flipped when
  they disagree, so DirectX- and OpenGL-convention maps both work.
- `craters` (`count`, `minMeters`, `maxMeters`, `seed`, `detail`) stamps a
  tileable field of rimmed impact bowls, power-law sized with depth a fifth of
  the diameter, into the height; the source height stays as `detail`. The
  normal is derived from that height, with the source normal's detail on top.
- Missing maps are derived: height from the colour's high-passed luminance, the
  normal from that height (`derivedReliefMeters`, default 0.25), and specular as
  0.5.
- `saturation` (0 to 2) scales colour saturation before `matchMean`, to mute
  off-world tints such as rust or moss in a scanned source.
- `heightShade` (0 to 4) multiplies the colour by the height's high-passed
  relief, normalised to mean 1, as cavity shading. Use it for de-lit scans
  (Poly Haven's lunar sets) whose albedo is nearly flat and keeps its detail
  in height and normal. The Moon dust layers use 2 and 3.
- `seamless` wrap-blends the normal, height and specular too.
- `detile` (true or false) breaks up the repeat: low-frequency noise over the
  tile grid picks one of nine whole-tile offsets per region, about three tiles
  across, and cross-fades to the next (Quilez texture variation). The colour,
  normal, specular, height-aware blend and tessellated displacement all use the
  same offsets. Only the fade bands take a second tap; offsets are translations,
  so normals stay valid. It is written as `paint.detile`, one 0 or 1 per layer.
- `gain` (three factors, 0.25 to 4) trims the colour per channel after
  `matchMean`; `contrast` (0.25 to 4) then stretches it about its mean.
  Photographic art downsampled to a layer is much flatter than the stock tile
  it replaces (Mars sand: luminance spread 3.6 against the tile's 13), so the
  mean match alone reads as smooth, uniform ground.
- `cellAligned` (true or false) puts the tile on the MAT cell grid: the art is
  rolled half a tile so its edges fall on cell edges (world 20c + 10 on both
  axes), and the layer skips the `far` copy at every range (`paint.nearOnly`,
  one 0 or 1 per layer). It needs `repeatMeters` 20 and no detile. Use it for
  stock tiles with a 20 m layout, such as base pads.
- `edge` (`meters` 1 to 60, `ragged` 0 to 0.5, `raggedMeters` 2 to 200) gives
  the layer its own sharp border instead of the recipe's `blurMeters`; see
  Base pads.

Three recipe-level settings vary the ground past what one tile can show:

- `far` (`scale`, `startMeters`, `endMeters`, `amount`) samples every layer a
  second time at `scale` times its repeat (2 to 16) and cross-fades toward it
  with view depth, from nothing at `startMeters` to `amount` at `endMeters`.
  The repeat stops reading as a grid at range, and only the fade band and
  beyond pay for the second set of taps. The height-aware blend and the
  displacement stay at the normal scale. Passes without view depth (the
  glow pass) keep the normal scale. Written as `paint.far`, four numbers.
  Layers marked in `paint.nearOnly` skip the far copy.
- `macro` (`meters`, `brightness`, `saturation`, optional `hue`) multiplies the
  final colour by soft two-octave noise about `meters` across: brightness swings
  by up to `brightness` (0 to 0.5) and saturation by up to `saturation` (0 to 1).
  `hue` (-1 to 1 radians) turns the chroma in YIQ inside separate noise patches
  covering about half the ground; positive turns green toward yellow, for dry
  meadow next to lush. Written as `paint.macro`, three numbers, or four with hue.
- `craters` (`cellMeters`, `depth`, `coverage`, `octaves`) adds a procedural
  impact field in world space, so it never repeats with the layer tile. Each
  jittered cell holds at most one crater (`coverage` is the share that do),
  with a bowl that eases into a low, wide rim and a flat floor; `depth` is depth over
  diameter. Each octave (1 to 3) triples the cell and is shallower. The domain
  shader displaces the bowls and the pixel shader tilts the normal by the same
  analytic slopes; an octave whose cell spans fewer than about 12 pixels (or
  tessellated vertex spacings) fades out rather than aliasing. Layers opt in with `proceduralCraters`
  (true or a 0..1 strength). Needs the full material form. Written as
  `paint.craters` plus `paint.craterLayers`. The displacement clamp grows by
  the deepest possible crater stack.
- `detail` (`waveMeters`, `heightMeters`, `octaves`, optional `damping`) adds
  procedural erosion height in world space: fbm whose octaves (1 to 5, each
  halving the wavelength) are damped where the octaves above are steep, so
  smooth valleys run between sharper ridges (`damping` 0 is plain fbm, up to 4).
  The domain shader displaces it and the pixel shader tilts the normal by its
  slopes; octaves too fine for the pixel or vertex spacing fade out like the
  crater octaves. Layers opt in with `proceduralDetail` (true or 0..1). Needs the
  full material form. Written as `paint.detail` plus `paint.detailLayers`.
- `parallax` (`scale`, optional `fadeMeters` 40, optional `steps` 12) adds
  close-up parallax occlusion. The ray is marched through each layer's fine
  height minus the coarse height the domain shader already displaced (the mip of
  the 1.25 m vertex spacing), so geometry carries the large shapes and parallax
  only the relief between vertices. `scale` (0 to 2) multiplies `heightMeters`;
  the depth fades to zero at `fadeMeters` (2 to 300) and on walls; `steps`
  (4 to 32) is the march length, refined by one secant step. One march per pixel
  serves the diffuse, normal and specular reads. It runs only in the lit
  triplanar pass, which has the view position. Needs the full material form.
  Written as `paint.parallax`, three numbers.
- `iceLayers` (eight numbers, 0..1 each) names how much of each layer is ice.
  Any nonzero entry makes parallax ice-only: each layer marches `heightMeters`
  times its ice share, so rock and dust stay crisp (no doubled pebbles), and
  pixels with no ice skip the march. In the enhanced HD shader the same shares
  mask the ice reaction and sample the ice layers once more along the ray
  refracted into the ice (n = 1.31, depth = the reaction's ice depth), so the
  floor under the surface slides against it. Needs the full material form.
  A pack with ice layers is gated by the `TerrainIceParallax` setting (Visual Effects,
  "Ice Depth", on by default) and is always off in multiplayer; when gated off
  it loses all parallax, not just the ice part (the pixel shader is built from
  the gated pack since the near-shading change; before it, only the domain
  shader saw the gate). Packs without `iceLayers` keep
  the old behaviour. The log says `[TERRAIN-PAINT] ice parallax on|off reason=`.
  Written as `paint.iceLayers`; in a live recipe each layer sets it with `ice` (0..1).
  Europa A/B (setting off left, on right; CR misn12, `iceLayers` 1,0,0,1,0,0.5,0,0):
  ![ice](images/terrain_ice_parallax/europa_ice_off_vs_on.jpg)
  ![rock](images/terrain_ice_parallax/europa_rock_off_vs_on.jpg)

The baked per-layer `craters` above repeat with the tile; the procedural field
replaces them where detile is wanted (the Moon dust layers).

### Near shading

Two player settings (Options > OpenShim > Visual Effects; `[Terrain]`, off by
default, restart required) shade the paint's fine relief close to the camera.
They are not pack data: any full-material pack gets them, from the same
per-layer height and `heightMeters`. Both run in the lit triplanar pass only, on
the top projection, at full strength to 20 m view depth and gone by 30 m.

- `TerrainPaintSelfShadow` (Terrain Self-Shadow): from the pixel (after
  parallax) a ray climbs toward light 0 when it is directional (the sun) over
  1 m of ground in 8 steps bunched near the start. It reads every present
  layer's fine height minus its 1.25 m mip, the part the displaced vertices do
  not carry, and the narrowest clearance angle gives a soft factor on the sun's
  diffuse and specular (`OpenShimPaintSunShadow`). Unlike parallax it is never
  ice-only. That relief is only centimetres (Ganymede's ice layer: 1.4 cm
  standard deviation at `heightMeters` 0.5), which shades about 1 % of the
  ground under a 35-degree sun, so the march sees it 4x taller: about 15 % at
  35 degrees and 6 % at 50 (offline, on the pack's own height).
- `TerrainPaintCavity` (Terrain Cavity Shading): ground below its own 0.5 m mip
  darkens the paint colour by up to 30 %, reached 6 % of the layer height down,
  so most hollows take a few percent and the deepest tenth over 10 %
  (`OpenShimPaintCavity`).

Cost (RTX-class GPU, 3840x2160, Ganymede cockpit view, VSync off): both on
adds about 0.2-0.3 ms per frame (4.3-4.5 ms to 4.4-4.8 ms), up to about 1 ms
with the camera low over the ground. The 8-layer terrain pixel shader grows from
156 KB to 175 KB and compiles about 0.6 s slower cold; the relief sum is a
`[loop]` because unrolling it cost another 2.5 s.

The log says `[TERRAIN-PAINT] near shading self-shadow=on|off cavity=on|off`.
`OPENSHIM_TERRAIN_PAINT_SELF_SHADOW` and `OPENSHIM_TERRAIN_PAINT_CAVITY`, when
set, override the keys.

### Far path

`TerrainPaintFarPath` (Terrain Far Path; `[Terrain]`, off by default, restart
required) makes distant paint cheaper. It fades in by view depth from 60 m and
is complete at 90 m (`openShimPaintFarPathBand`), so no line shows where it
starts. Past the band:

- detile takes one plain, unoffset tap instead of the two-tap cross-fade (the
  noise is not evaluated either);
- the layer weights skip the per-layer height taps: the height-aware blend runs
  on zero heights, which still keeps only the layers within 0.2 of the
  strongest, so fewer layers pay for colour and normal taps than with plain
  control weights;
- triplanar drops projection slivers under 15 % instead of 3 %, so fewer slope
  pixels pay for two projections. Flat ground was already top-only.

Inside the band the full and cheap results cross-fade (detile taps both ways,
heights scaled by the remaining share), so the band pays a little more than
either side. Self-shadow, cavity and parallax are near-only (gone by 30 m) and
unchanged. The domain shader still displaces with detile and the height-aware
blend, so with Micro Detail on, far displacement and far shading can disagree
slightly; at that range the displacement reads coarse mips. Passes without view
depth keep the full path. The log line `[TERRAIN-PAINT] near shading ...` ends
with `far-path=on|off`; `OPENSHIM_TERRAIN_PAINT_FAR_PATH`, when set, overrides
the key.

Measured saving is small, because little of the ground is far. Offline GPU
timestamps of the shipped paint shader (Moon-like eight-layer pack, BC3 2048
slices, 3840x2160 ground plane, RTX 5080; noise about 0.05 ms): from a tank (3 m,
5 degrees down) only about 5 % of ground pixels lie past 90 m, and the far path
saves 0.00-0.11 ms of a 0.75 ms paint pass; 10 m up, 0.05-0.07 ms of 0.95 ms;
60 m up (76 % of ground past 90 m), 0.36 ms of 1.44 ms. The same bench puts
detile at about half of the paint pass even close up (0.39-0.47 ms), the far
copy at 0.05-0.13 ms and the height-aware blend at 0.07-0.1 ms.

### Erosion masks

A recipe's `erosion` block routes water and sediment over the HG2 cell grid,
highest cell first, and blends cells toward a rule's `weights` (`amount` 0..1,
optional `types` to limit the MAT types it touches):

- `channel` (`startHectares`, `fullHectares`): drainage area, on a log scale,
  fading out across filled pits and dead-flat ground.
- `deposit` and `scour` (`coverage` up to 0.5): the share of cells where routed
  sediment settles or is cut away.
- `talus` (`coverage`, `radiusMeters` 20..1000, default 60): the foot of slopes
  steeper than about 30 degrees, not their rims.

Every world recipe uses it.

### Eight layers

A recipe with eight layers builds 18 slices: two banks of nine, each with four
colours, a control map and four normal+height slices. Layer i's colour is slice
`(i / 4) * 9 + i % 4`, bank b's control is `b * 9 + 4` and layer i's
normal+height is `(i / 4) * 9 + 5 + i % 4`. The builder writes a pair of control
PNGs per map; per-layer arrays (`repeatMeters`, `heightMeters`, `detailLayers`
and the rest) take eight entries. The weights are normalised across both banks.
The domain shader binding accepts either size. Eight layers need the full
material form.

### Adaptive tessellation

With micro-relief on, the hull shader tessellates adaptively by default: each
edge asks for about one vertex per 12 screen pixels, scaled by the paint relief
under it (0.4 on flat paint up to 1 where layer heights span 1.5 m or more),
floored at 2 and capped at the factor. Each edge takes the larger relief of its
two endpoints, so shared edges agree and no cracks open. The hull reads the same
height array as the domain shader (HS `t127`, bound and restored in step).
`OPENSHIM_TERRAIN_TESSELLATION_ADAPTIVE=0` restores fixed subdivision; with
adaptive on, `OPENSHIM_TERRAIN_TESSELLATION_FACTOR=8` raises the cap.

`OPENSHIM_TERRAIN_TESSELLATION_RELIEF_BAKE=1` (off by default) bakes the paint
relief and the hull's relief scale once into an RGBA16F texture on the finest
tessellated vertex lattice (texel i at the bounds origin + i x 5 m / max
segments, so integer-partitioned vertices read their own texel; past 4096
texels per axis the spacing coarsens and the log says so), and the DS/HS read
it bilinearly at `t125` instead of
evaluating every layer per vertex. A compute pass re-bakes lazily on the next
owned domain bind after the paint arrays are prepared or live paint uploads a
new control map. Off the lattice, slope is interpolated separately from
height, so normals approximate the displaced surface. A compile or resource
failure declines tessellation, as any other install failure does.

Nine 2048-pixel RGBA8 slices with full mips cost about 192 MiB of video memory;
eighteen cost about 384 MiB. The separate control array keeps level 0
only: every control read is `SampleLevel` or
`Load` at level 0. Paint materials also free the tile textures each upload
loaded once they are copied into the arrays (`"releaseSourceTextures": false`
on the material keeps them, at the cost of VRAM). Each mission load then
decodes the tile images from disk again instead of reusing Ogre's cache. The `[TERRAIN-HD] array ready` line reports
`mips`, `bytes` and `sourcesReleased` per array.

### Base pads

Stock atlases have a Base type whose tiles (`ma44sa0` on Mars) are a 3 x 3 grid
of plates per 20 m cell, with cap and diagonal tiles for the pad's border. A
paint layer can reproduce it from the MAT alone. Map the Base type to its own
layer, give that layer the stock tile as `cellAligned` art and add an `edge`:

- The variation, shape, erosion and slope rules do not touch an edge layer: each
  cell keeps its MAT share (1 on solid cells, the transition share on cap and
  diagonal cells) and the rules move only the other layers' weight.
- At raster time the share is blurred by `edge.meters` and cut at one half
  (a smoothstep from 0.45 to 0.55). The pad therefore reaches into its
  transition cells, as the stock edge tiles do, with a sharp border.
  `ragged` moves the border with two octaves of noise about `raggedMeters`
  across, so it is not a blurred rectangle. The other layers are blurred as
  usual and fill what the pad leaves.
- Pad edges need finer weights than the 6.25 m pixels of a 1024 map over a
  6.4 km world, so the recipe sets `weightSize` 2048 (powers of two from 64 to
  2048; `--weight-size` overrides it).

## World packs

Each stock world (Moon, Mars, Ganymede, Elysium, Venus, Io, Europa, Titan, Achilles) has one recipe,
`scripts/terrain-packs/<world>-autopaint.json`, and one pack that covers every
mission on it. `mars-paint.json` and `mars-pilot.json` are the earlier
hand-painted and tile-array prototypes.

**Recipe.** A world recipe holds:

- `material` and `diffuseResource`: the stock atlas the pack replaces (the
  identity guard).
- `typeNames` and `typeWeights`: the TRN-type-to-layer mapping, plus
  `transition`, `blurMeters` and `outsideWeights`.
- `variation`: low-frequency noise that swaps a type's weight to its partner
  layer, so a world-sized patch of one type is not one layer. A list of rules
  applies each in turn with its own noise. A later rule moves weight out of
  whatever the earlier ones left, scaled by its types' share of each cell, so
  it adds its patches without undoing theirs. The first rule keeps the
  single-rule formula and seed, so a one-rule recipe builds the same bytes.
- `weightSize`: the weight map size when `--weight-size` is not given
  (default 1024).
- `slope`: steep cells go to a rock layer.
- `shape` (`radiusMeters`, `rangeMeters`, `amount`, optional `types`, `hollow`,
  `ridge`): each cell's height against its surroundings, about `radiusMeters`
  across, blends cells of the listed types toward `hollow` where the ground
  sits lower and `ridge` where it stands higher, reaching `amount` at
  `rangeMeters` of difference. Applied after `variation` and before `slope`.
  A list of shape rules applies each in turn, for example a wide one for
  valleys and a narrow one (about 40 m) for crevices and worn crests.
  Optional `from` (layer indices) moves weight only out of those layers, so
  the rule adds a layer on top of the base and never overwrites the others
  (flows, pools, slope rock). The world recipes use it to bring layers a map
  otherwise barely shows onto its high ground.
- `erosion`: masks from one water and sediment routing pass over the HG2 at
  MAT-cell size (20 m). Pits are filled so water drains to the map edge.
  Water then spreads downhill to every lower neighbour, weighted toward the
  steepest. Each cell carries sediment up to its stream power (the square root
  of upstream area times its slope); it scours below that and deposits above
  it. Each rule has `weights`, `amount` and optional `types`:
  - `talus`: scree at the foot of slopes steeper than about 30 degrees, within
    `radiusMeters` (default 60), on ground lower than its surroundings.
  - `deposit`: where sediment settles (slope feet, valley floors, filled pits).
  - `channel`: upstream area from `startHectares` to `fullHectares` (log
    ramp), faded out on dead-flat ground and across filled pits, where the
    routed path is a straight line rather than a stream bed.
  - `scour`: where water picks sediment up (upper slopes, steep gullies).

  `talus`, `deposit` and `scour` take `coverage`, the fraction of the map's
  cells that get the full effect, ramping over the next `coverage`. Using a
  fraction keeps one setting usable across maps of very different relief.
  Cells below 5% of the map's strongest signal stay untouched. Applied after
  `shape` and before `slope`. The stock maps were not built with drainage in
  mind, so channels are rare (under 1% of cells). Talus, deposit and scour do
  most of the work, following every hill.
- `layers`: four or eight layers with art, `repeatMeters`, `matchMean` (the
  stock tile whose mean colour the layer is matched to), height and specular.
- `heightBlend`, `far`, `macro` and (Moon only) `craters`.

All nine worlds use detile on every layer, plus `far` {5, 40, 250, 0.6} and
`macro` {260, 0.12, 0.15}. The Moon dust layers drop the baked craters for
`proceduralCraters` (0.6 on Dust, 1 on Cratered dust), with `craters` set to
cell 8 m, depth 0.2, coverage 0.35 and three octaves. The first setting
(cell 6 m, coverage 0.5) was too busy and the rims too sharp.

Achilles (Earth-like) adds the shape rule and hue. Grass that sits above
its surroundings by 6 m within about 120 m turns half to bare earth and a
little rock. Grass in hollows stays grass rather than becoming forest floor.
Slopes start turning to mossy rock with some earth at 22 degrees. `macro.hue`
is 0.35, which gives straw-coloured patches in the green. The fourth layer is
bare earth (fine dirt matched to the stock river tile) rather than river gravel:
the CR Achilles maps paint almost no river cells, so the layer now serves the
crests, banks and variation patches. A first try with `amount` 0.7, shape on
forest too and 40% earth on slopes turned misn18's hillsides tan; the control
map preview (each channel tinted) catches that before a game run.

Achilles also uses erosion:

- talus goes to mossy rock and earth, at 6% coverage and 0.6.
- deposits on grass go to forest floor, at 8% coverage and 0.45, which gives
  lush bands at the foot of the hills.
- channels go to earth and rock, from 3 to 30 ha.
- scour on grass goes to earth, at 6% coverage and 0.35.

A second, 40 m shape rule darkens crevices toward forest floor and wears small
crests toward earth.

Mars has eight layers. The first four are fine dune sand (Sandy), coarse sand
with stones (Rocky), arid gravel (Geyser) and cracked boulder rock (Rock
mountain). The three ground layers are Megascans desert scans no other world
uses; the rock is the Poly Haven boulder Venus also uses. Layer 4 is the base
pad: the CR HD `ma44sa0` tile and its normal, `cellAligned`, with an `edge` of
8 m, ragged 0.12 over 12 m (see Base pads). No Mars MAT has Geyser cells (the
geysers are objects), so Base no longer borrows the gravel layer. The last three
bring back the stock atlas's mid-scale variety:

- dark rock streaks (Megascans sandy beach rock, darkened);
- pale ochre crust (Megascans lava stone ripple, desaturated and warmed);
- dark scree (Megascans Icelandic rocky ground).

Every layer but the pad is matched to a CR Mars tile and given `contrast`
(2.5 on sand, 1.8 on rocky soil and streaks, 1.1 to 1.6 on the rest). Four
variation rules apply: the original 200 m sand/rocky swap, pale crust on sand
(90 m), streaks on rocky ground and rock mountain (130 m) and scree on rocky
ground (60 m). Slopes from 24 degrees turn to rock with some streaks.
Two shape rules apply. A wide one (400 m) sends sand into hollows and rocky soil
onto high ground. A narrow one (40 m) puts sand in crevices and gravel and
scree on small crests. Erosion puts talus on scree, gravel and rocky soil
(6%, 0.6), deposits sand on Rocky ground (8%, 0.5) and scours sand and soil to
gravel and crust (6%, 0.35). The weight maps are 2048 for the pad edges. CR
overrides only `misn05.hg2`, so `build-world-packs.sh` takes each of a map's
HG2, MAT and TRN from CR when present and from the stock folder otherwise.

Ganymede and Elysium follow the Mars layout: eight layers, with the base pad
(`ga44sa0` and `el04sa0`, `cellAligned`) at layer 4 and the same variation,
shape, erosion and slope rules, matched to CR's crhd tiles. Ganymede's types are
Dark rock, light rock, Ice (cream), Geyser and Base: Icelandic sand with
pebbles, rocky ground and glacier ice, with Icelandic rocky ground as the Geyser
floor, plus jagged rock (slopes), dust drift and rubble. Elysium's are Packed
Dirt, Rocky Sand, Weathered Rock, Geyser and Base Grid-iron: rocky steppe, arid
gravel, cracked boulder rock and dark rock detail, plus dark streaks, lava stone
crust and scree. The base pads have no art normal; it is derived from their
height.

Moon, Venus, Io, Europa and Titan have the same eight layers: their four
original layers, the base pad at layer 4 and three variety layers (5 to 7),
each matched to a CR tile of the world, with weight maps of 2048. Only the
Base type moves to the pad (Moon types 4, 5 and 6; Venus 2; Io 5; Europa 4;
Titan 1). Venus Hardened Sulphur and Geyser, and Io Hardened Lava, keep their
layers. The pads are `mn44sa0`, `ve22sa0`, `eu44sa0` and `ti11sa0`, picked to
match the style of each world's stock base tile. No CR Io tile matches stock
Io's dark tech grid, so Io's pad is FreePBR `futuristic-panels1` (colour,
normal and height, from the Substance Painter asset library, copied into the
art folder as `freepbr_futuristic_panels1_*.png`), darkened to near black.
Each world adds three variation rules (90, 130 and
60 m) and sends 30% of steep slopes to the last variety layer. Variety art:

- Moon: regolith (Poly Haven moon dusted), meteor rubble (moon meteor) and dark basalt;
- Venus: ochre sulphur rock, dark crust (rocks ground) and dark scree;
- Io: dark lava rock, pale sulphur crust (cracked boulder, warmed) and ash scree;
- Europa: frost crust (marble rock), dark ice rock and icy scree (jagged rock);
- Titan: dark shore mud, dark basalt (dark rock detail) and rock rubble.

Titan's `typeNames` now also lists type 1 as Base (or unnamed, as some maps
leave it). Europa's layers 0 and 3 still share the glacier art.

Map lists. Ganymede: evolve_3, evolve_4, bdmisn01-06, 08, 12-15 and chmisn01-04,
08. Elysium: evolve_1, evolve_2, evolve_5, bdmisn07, 09, 10, 11 and chmisn05,
06. CR does not override any of them. The Black Dog and Chinese maps exist only
in `tro_cam.zfs`: extract their hg2, mat and trn files (Modding Toolbox
`ZFSArchive`) into `TRO_DIR` (default `<out dir>/zfsmaps/tro_cam`) and the build
takes them as plain map names. The fingerprint comes from the HG2 content, so
maps with identical files (bdmisn10 with evolve_2) share an entry (chmisn08 only
resembles evolve_3 and gets its own), and the co-op copies (`bdmisnNNcr`, `chmisn0Ncr`) match through the
stock files they reuse. chmisn07 is built in the Europa pack. `sammy__1`
(CR's Evolve co-op map) has no HG2 in `tro_cam.zfs`, so only the CR copy gets an
entry. The Soviet maps are built in their own worlds: misns1-2 on Venus, misns3
on Io, misns5-8 on Titan. They get a stock-file and a CR-file entry wherever
their files differ.

A Ganymede or Elysium map with no entry in the pack (a user map, or one whose
HG2 differs) is declined at load: the shim logs `paint pack has no map entry
for this mission` and `stock atlas retained`, and the world renders its stock
atlas with no paint. The crhd DDS tiles are not involved in that path, so
removing them from CR loses nothing there.

**Build.**

```bash
scripts/terrain-packs/build-world-packs.sh '<art dir>' '<out dir>' venus europa titan
```

The script passes each world's missions to `Build-TerrainAutoPaint.py`: every
Campaign Reimagined map, plus `<map>_stock` wherever CR changes the stock HG2 or
MAT, so the pack serves both. `GAME_DIR` and `CR_DIR` override the GOG install
and the CR Workshop folder; both are only read. The art directory holds the
recipes' Megascans/Poly Haven archives and the `crhd_*` matchMean tiles, which
stay out of the repository. A map whose fingerprint, bounds or layout the
builder cannot reproduce is declined, not guessed. Copy the new `<prefix>.json`
into `scripts/terrain-packs/generated/<world>-auto/` so the manifest diff shows
in review; the PNGs are not committed.

**In-game check.** Install the manifest and PNGs beside the executable and set:

- `[Terrain] TerrainHdEnabled = 1`
- `[Terrain] TerrainHdManifest = openshim_<world>_auto.json`
- `[Terrain] TerrainMicroRelief = 1`
- `OPENSHIM_ENABLE_ENHANCED_STOCK_TERRAIN=1`

If the tessellation shader changed, deploy the repo's
`openshim_terrain_tessellation_test.hlsl` too. The checks so far used small
addon test missions, one per world. Each one copies a world map and runs a Lua
driver that moves the player through three fixed spots, seven seconds each, with
the camera parked above. The run uses the harness (`BZRHarness.ps1`, windowed)
and takes screenshots on a timer. Loading time varies, so use a dense
screenshot schedule (for example every 6 to 8 seconds from 28 s) and pair
before/after frames by viewpoint, not by index. Look for:

- the repeat grid at mid range
- seams in fade bands
- cracks or popping in the displacement
- crater aliasing at grazing angles

The log should show the manifest bound for that map, not declined.

## Runtime format and guards

Paint extends `bzr-openshim-terrain-hd-v1` material bindings with:

```json
"paint": {
  "schema": "bzr-openshim-terrain-paint-v1",
  "terrainFingerprint": "0123456789abcdef",
  "boundsMeters": [-3200, -2560, 3200, 2560],
  "rowZero": "minZ",
  "repeatMeters": [24, 16, 12, 24]
}
```

The illustration's fingerprint/bounds are placeholders; use the live capture.
A `bzr-openshim-terrain-hd-v2` manifest may carry paint materials too. They keep
this explicit-slice form while the other materials use compact v2 arrays, so a
single manifest (such as Campaign Reimagined's `cr_terrain_hd.json`) can paint some
worlds and keep DDS tile packs on the rest.
Exactly five or nine explicit slices are required: four material images, one
RGBA control image and, in the material form, four normal+height images. The diffuse-resource identity guard is mandatory. Canonical
zone coordinates and every native height sample contribute to a 64-bit FNV
map fingerprint. This is an accidental
misapplication guard, not a security hash. Native sample-storage origins are
excluded because the engine can relocate them between launches. World bounds
must also match exactly.
A mismatched mission, incompatible layout/resource or unknown shader declines
before binding the replacement. Editing terrain heights requires a fresh
capture and regenerated manifest. Runtime dirty mesh rebuilds refresh position
streams; painting requires rebuilding the pack and restarting the game.

## Current limits

The five-slice form is diffuse-only: normal, detail and specular keep their stock
atlas coordinates. The nine-slice form (above) replaces normal and specular;
the detail map still uses stock coordinates. Materials are blended before the
stock colour-space processing. Diffuse repetition is
explicit, with
UV gradients taken before wrapping so repeat boundaries do not select
incorrect mip levels. When the material form has non-zero `heightMeters`, the
paint heights replace the procedural micro relief.

The initial implementation packs control weights into slice 4 of the same
texture array to reuse the validated native binding/upload/lifetime path.
All five uploaded slices therefore share resolution and mip count. A
1024-pixel source weight map is upscaled for a 2048-pixel material pack; this
does not add painting detail. Control sampling uses level zero and a half-texel
edge clamp to prevent wraparound with the shared repeating sampler. Separate
control textures, mip-aware control sampling and streamed map pages remain
future improvements. Five 2048-pixel RGBA8 slices with full mips cost about
107 MiB, plus source caches and the existing native semantic streams.

The editor is a standalone authoring prototype. It has no game camera view,
terrain contours, WorldBuilder integration, in-game brush or live reload.
It supports four layers at a time and square 64..2048-pixel weight maps.
It renders rectangular world bounds stretched into its square top-down view;
brush distance is still calculated in world metres. A single-map pack targets one
terrain shape; a multi-map pack selects among listed shapes. Steam, Proton/Wine, broad editor/mission lifecycle,
artistic acceptance and performance qualification remain unverified.

Automated checks cover the pack contract, soft brushes, normalized weights,
source boundaries, raw PNG channels, map/coordinate contracts, preserved
auxiliary UVs, native `ps_4_0` compilation and WARP readback of four-layer
blending, zero-weight fallback, opaque output and map-edge clamping.

For the optional offline browser qualification, install Node.js and Playwright,
then run `node tests/terrain_paint_editor_browser_tests.js <editor.html>
<ignored-output-directory> [browser.exe]`. It verifies an actual brush stroke,
PNG download, exact undo/redo and PNG reload through a headless browser. The
regular CTest suite does not require a browser or proprietary textures.

Local GOG DX11 qualification on 2026-10-04 installed the 2048-pixel five-slice
paint array on all 320 `misn04` meshes and 27 diffuse passes (PID 34616).
A factor-4 micro-relief run recorded 243,200 domain invocations and 1,638,013
pixel invocations on an observed terrain draw, then restored all 320 streams,
27 passes and 320 padded bounds. The independently launched `misn05` editor
(PID 23928, 256 meshes) rejected the pack's geometry fingerprint before array
creation; stock terrain remained and exit was clean. The positive-only harness
reported failure for this deliberate rejection, as expected. An earlier
`misn05` launch stayed in briefing and did not qualify.

All 80 CTest entries passed, including seven paint-pack authoring cases,
the raw PNG codec, portable coordinate/configuration checks and GPU blending.
An offline headless Edge run exercised real brush input, PNG downloads,
exact undo/redo and reload; Pillow independently confirmed that RGB weights
survived zero PNG alpha. Desktop game screenshots could not be captured
because the Windows capture API reported desktop composition disabled;
broad in-game artistic/seam and camera-motion acceptance remains open.

During development, a live dump identified inconsistent JSON serializer
argument code in an incremental LTCG binary. A clean rebuild/full link removed
the crash; final runs used a full link. Keep this evidence separate from the
Windows commit-limit failure during an earlier startup. The shape fingerprint
excludes stock material words, which varied across fresh launches despite
identical height data, as well as the engine's sample-storage relocation bias.

The browser-edited PNG was rebuilt into a second 2048-pixel pack and submitted
on `misn04` in a fresh process (PID 52140), with flat factor-2 tessellation and
micro relief disabled. All 320 streams and 27 passes installed and restored,
the geometry fingerprint matched again, and an observed draw recorded 89,600
domain invocations with rasterized pixels. This qualifies the saved-brush-PNG
to rebuilt resources to native game submission path; it is not visual artistic
acceptance.
