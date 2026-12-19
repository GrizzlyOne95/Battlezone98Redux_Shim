# Live terrain paint (prototype)

Multi-map paint packs (CR's `cr_terrain_hd.json`) only paint missions with a
baked entry; any other map logs `paint pack has no map entry for this mission`
and keeps the stock atlas. Live paint generates the control images at load
from the map's own heights and MAT words, with the same recipe the offline
builder uses. It is a **fallback only**: a baked entry always wins.

Off by default. Turn it on with `[Terrain] TerrainPaintLive = 1` (Options >
OpenShim > Visual Effects > Live Terrain Paint; restart required). The environment variable
`OPENSHIM_TERRAIN_PAINT_LIVE`, when set, overrides the key: `1` is on and any
other value is off. It also needs HD Terrain Tiles on and a pack that carries a
live recipe:

The material's `paint` block carries a `live` autopaint recipe. The recipe
   must have one layer per paint layer, and the pack must use the multi-map
   form. `scripts/Add-LivePaintRecipe.py <manifest> <output>` adds them to a
   copy of a manifest, matching worlds by `diffuseResource` and preferring
   `scripts/terrain-packs/<world>-autopaint-<N>layer.json` (N = the pack's layer
   count) over `<world>-autopaint.json`. CR's 4-layer Mars pack uses
   `mars-autopaint-4layer.json`, the recipe it was baked with.
   The manifest loader test-runs each recipe on a tiny map. A recipe that fails
   (wrong layer count, short weight rows, out-of-range layer or type
   indices, bad JSON shape) logs
   `[TERRAIN-PAINT] live paint recipe ignored for <material>: ...` and is
   dropped. The material's baked entries still load.

`OPENSHIM_TERRAIN_PAINT_LIVE_DUMP=<dir>` also writes `live_<fingerprint>.bin`
(the generator's input) and `.rgba` (its output) for the offline check below.

## Hook

`InstallNativeTerrainHd()` in `src/patches/terrain_native_hd.inl`, at the
point where `TerrainPaint::SelectMap` finds no entry and `MapMayGrow` says the
map is complete (so the same retry/deferral rules still apply):

1. `ReadLivePaintInput` reads the file rectangle back from the engine:
   heights from `g_heightAt` (masked to 13 bits like the HG2 reader) and MAT
   words from `g_terrainWordAt` at every fourth sample. The engine holds one zone
   more per axis than the file, and file sample (0,0) sits at the centre of the
   lowest zone, `minZone * 256 + origin`. A rectangle that is not full, or
   smaller than 2x2 runtime zones, declines.
2. Decline if more than 1% of the MAT cells use a tile type the recipe does not
   map (the map is probably from another world that shares the atlas).
3. The binding takes the captured fingerprint and bounds, so the existing
   `map accepted` check and log run unchanged. The first baked entry's control
   PNGs stand in for slices 4 and 13 while the texture array is built.
4. After `BuildTerrainHdTextureArray`, `UploadLivePaint` overwrites slices 4
   (and 13 for eight layers) at every mip with `UpdateSubresource`, first with
   a flat placeholder from the recipe's `outsideWeights` so the other map's
   control never shows. A detached worker thread then runs
   `TerrainLivePaint::Generate` at the array's width and stores the result in
   the disk cache (below). On a cache hit the cached images are uploaded
   here instead, and no placeholder or worker is used. The upload requires an
   uncompressed 8-bit square array; B8G8R8A8 is swizzled, sRGB gets raw bytes
   like the PNG path.
5. `UpdateNativeTerrainHdProfile`, which the render tick calls under the proxy
   mutex, picks up the finished job (`FinishLivePaint`) and uploads it. A job
   from a mission that has since been torn down is dropped: the install owns it
   through a `shared_ptr`, and `RestoreNativeTerrainHd` resets that.

### Threads

`Generate` splits its per-row loops (both blur passes, the raster fill, the
weight packing and `Normalize`) across up to 8 threads, two fewer than the
hardware threads, with `ParallelRows`. Each thread writes only its own rows
and keeps each element's arithmetic order, so the output is bit-identical to
the serial code (the pinned digest and `terrain_live_paint_parity` still
pass). `ianmsn01` at 2048, eight layers: 4.9 s serial, 1.5 s offline and 1.7 s
in game on a 24-thread CPU.

### Disk cache

`include/terrain_live_paint_cache.h` keys each generation by an FNV-64 of
`kGeneratorVersion`, the recipe JSON, the array size and the whole
`TerrainLivePaint::Input` (zones, bounds, seed, MAT cells, heights). Files are
`openshim\cache\terrain_paint\live_<key>.bin`: a 16-byte header (magic,
version, size, image count), the raw control images, and an FNV-64 of the
rest. The worker writes `<key>.bin.tmp` and renames it, so a torn file never
loads, and a file that fails any check is regenerated. A hit logs
`[TERRAIN-PAINT] live paint cache hit live_<key> size=... images=...`.

Any change to `Generate`'s output must bump `kGeneratorVersion`.
`terrain_live_paint_tests` pins the output digest of its synthetic map and
fails until both are updated. Each file is size*size*4 bytes per image
(32 MiB for a 2048 eight-layer map); nothing prunes the folder.

A failure during install throws into the installer's existing catch, which
restores the stock material and logs `native tiles declined: ...`. A failure
in the worker logs `live paint declined: ...` and declines HD, as a failed
refresh does.

## Recipe and parity

`include/terrain_live_paint.h` is a C++ port of `scripts/Build-TerrainAutoPaint.py`
`rasterize()` plus the control step (bilinear upscale and joint normalise to
255): type weights and transitions, outside weights, blur, shape (ridge/hollow),
erosion (talus, channel, deposit, scour), slope and layer edges. The seed is the
builder's: the fingerprint's first 32 bits xor the first variation rule's seed.

`tests/terrain_live_paint_parity.py` compares the two on the same data, with the
noise terms stripped (variation and ragged edges):

| Map | Recipe | Size | max diff | mean diff |
| --- | --- | --- | --- | --- |
| synthetic 1x1 | 8 layers, every rule | 256 / 512 | 3 | 0.016 |
| stock multdm05 | Titan (4 layers) | 1024 | 0 | 0 |
| stock mult01 | Mars (8 layers, edge) | 1024 | 2 | 0.0001 |

The noise terms use a hash where Python uses numpy's PCG64, so they match only
statistically: per-layer shares with variation on agree within 0.005 on the
stock maps (within 0.015 on the 1x1 synthetic map). That is
why live output is not a replacement for a baked entry, only a fallback.

## Load-time cost

Generation runs once per mission, on a worker thread, after the texture array
is built; loading carries on meanwhile. Offline (CLI, including process start), 4x4 file zones at
1024 px take about 1.2 s. In game, 4x4 file zones at the 2048 px array width
took 1367 ms and 1425 ms on the loading thread (two runs), and 1346 ms on the
worker, logged as the `ms=` field of `[TERRAIN-PAINT] live paint generated`.
In the worker run the array was ready at 09:00.735, the worker finished at
02.210, and the upload landed at the first world frame at 03.271. In between,
the rest of the load ran (`terrain-tess` setup at 03.230).

With CR's own recipes (8 layers, two control images) turned on by the ini key
alone, `multdm05` logged `live paint generated fileZones=4x4 size=2048 images=2
ms=4811` on the worker.

## Live result

Stock Titan `multdm05` (no baked entry), CR's pack with the Titan recipe added
by `Add-LivePaintRecipe.py`, DX11, windowed:

```
[TERRAIN-PAINT] live paint selected fingerprint=2ce5b40ef5047c67 fileZones=4x4 undefined=0.0000
[TERRAIN-PAINT] map accepted fingerprint=2ce5b40ef5047c67 zones=25 bounds=(-3190.0,-3210.0,3210.0,3190.0)
[TERRAIN-PAINT] live paint generated fileZones=4x4 size=2048 images=1 ms=1425
```

`terrain_live_paint_parity.py --dump` on that run's dump: 0 of 1048576 height
samples and 0 of 65536 MAT words differ from `multdm05.hg2`/`.mat`, and the CLI
reproduces the in-game control image byte for byte, so the engine read and its
orientation are correct. A frame capture at 4 s shows the painted terrain with
no seams or stock-atlas tiles; that is a visual spot check, not a comparison
against a baked pack.

The worker build repeated that run on `multdm05`: worker generation on its own
thread, upload on the render thread, and the dump again 0/0 with a
byte-identical CLI image. That run captured no frame (only the listener
installed), so the frame check above is from the loading-thread build.

Mars: `mars-autopaint-4layer.json` against `Build-TerrainAutoPaint.py`, no
noise: `mult01` max 2, mean 0.0003; `misn04` max 0. With variation, layer
shares agree within 0.001.

Stock `mult01` resolves to the Venus material, not Mars. Venus's pack enables
liquid glow. Since #760, `TerrainPaint::Specialize` skips liquid glow (logging
`liquid skipped: no emissive anchor or entry point`) when the terrain program
lacks the anchor, instead of declining the map. An earlier build declined
`mult01` with `native paint shader specialization declined`; the baked Venus
mission `misn07` never did. `mult01` with live paint on the post-#760 build is
**live test pending**.

## Known gaps

- No TRN `typeNames` guard at runtime (the offline builder checks the TRN's
  tile names against the recipe); the 1% unmapped-cell check stands in for it.
- Noise is hash-based, not PCG64 (above).
- Single-map packs (`paint.maps` empty) are not supported: they already name
  one map.
- The first time a map is played (no cache file yet), it shows the flat
  placeholder paint until the worker finishes, about 1.7 s at 2048 on
  `ianmsn01` (5.5 s before the generator went multi-threaded). Later runs load
  the cached paint at install.
- Stock `mult01` (Venus material) with live paint is untested since liquid glow
  became skippable (above): live test pending.
- Memory caps for the 32-bit process: maps over 64 file zones and arrays wider
  than 2048 px decline (the slope fields and the upscale grow with both).
