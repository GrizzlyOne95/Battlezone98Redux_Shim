# Automatic Ogre destruction pieces

`[General] ChunkMeshes` now generates render meshes from the dying object's
original Ogre mesh and skeleton. It no longer requires an external chunk
payload pack. Existing packs remain a fallback for unsupported source assets.

The legacy engine still creates the physical fragments and controls their
velocity, collision and lifetime. OpenShim reads the source entity's actual
resource name and group, extracts bone groups from serialized vertex/index
streams, and renders those groups on the existing physical fragments. A face
belongs to exactly one group, including faces crossing groups or carrying
multiple bone weights. The strongest aggregate weight wins, with stable ties.
Unweighted faces belong to the unique skeleton root when one exists.

Generated static meshes retain materials, normal/tangent/color/UV streams.
They are cached automatically under
`openshim/cache/chunks/native/v4/<content fingerprint>/<bone>.mesh`. The user
does not need an exporter or a separate asset pack. The fingerprint includes
both source resources, and the per-mission lookup is cleared at initialization.

## Piece frames and spin centre

`ChunkEffect::CreateChunk` (Redux `0x00492AA0`, 1.5 `0x004BE555`) gives each
fragment the source node's full world matrix, then `ChunkEffect::Simulate`
spins it about that origin at up to 5 rad/s. Two things follow:

- Each piece is stored in its bone's own frame: the derived bind translation
  *and rotation* are removed, with normals, binormals and tangents rotated to
  match. Storing model-axis offsets applied a rotated bone's rotation twice.
  In the installed GOG content, 3,783 of 10,187 non-root bones (344
  skeletons) have a bind rotation above one degree.
- Each piece is then centred on its own bounds, and the fragment's physical
  origin is moved onto that centre once, inside the CreateChunk hook. A bone
  pivot can sit far from its geometry; 53 installed skeletons have every bone
  at the model origin, which is typical of vertex-group exports. Without this
  the piece orbits empty space. Simulate uses only the origin for integration,
  spin, terrain contact, smoke and the final explosion, so all of them now
  follow the visible piece. The pose at the moment of separation is
  unchanged. `OPENSHIM_DISABLE_NATIVE_CHUNK_RECENTER=1` turns the move off.

Skeleton quaternions are decoded from Ogre's serialized `x,y,z,w` order before
deriving parent rotations, scales and translations (local 1.0.0.45). Cache
version 4 stores each piece centre as exact float bits and regenerates
automatically; v3 output (model-axis offsets) is ignored. This runs during
cached mesh preparation and once per created chunk, with no per-frame work.

Only the fragment's own geometry name can select a generated group. Unnamed
nodes and empty groups cannot borrow sibling geometry or another craft's mesh.
Exporters' numeric duplicate bone suffixes are accepted only when there is
one possible match. Stock explosion chunklets remain a separate engine effect.

If extraction or group lookup fails, small stock debris provides the final
render fallback. OpenShim emits the two canonical stock chunklet shapes already
embedded in its renderer into `openshim/cache/chunks/fallback/v1/`. They use
the game's `scarpmat2` material and need no skeleton or external asset pack.
Selection is deterministic; named `chunk1`/`chunk2` keep their matching shapes.
Supported model pieces take precedence, and unsupported models can still use
authored craft-specific payloads. Small static stock shapes take precedence
over arbitrary generic debris from packs; those remain a last resort if the
generated fallback cache cannot be written. This adds no physics
objects and does not change fragment count, velocity or lifetime. Cache-write
failures back off until the next mission and leave stock effects intact.

## Gameplay performance

Generated stock fallback shapes use the existing shared generic-debris batch,
after their exact resource names, sizes and content hashes have been verified.
This avoids a separate render Entity and shadow passes for each tiny fallback
bit. The batch retains the existing unit-scale guard and rehydrates Entities
when batching is unavailable. Custom vehicle pieces keep their own geometry
and materials; they are never classified as generic debris.

The world render queue owns proxy submission while its callback is active.
Flame submission stops adding the same pieces again, and resumes as a fallback
if the world driver stops running. Each camera/material traversal still gets
its own submission. Tracking reuses the payload captured at fragment creation,
after checking its live geometry identity, instead of rebuilding resource
candidate lists on every simulation update. Named stock chunklets take a direct
two-template lookup; anonymous fragments take the static stock batch.
Ordinary lifecycle logging is limited to 12 samples and fragment-tree logging
to 16 samples, avoiding thousands of synchronous writes during destruction.
Explicit diagnostic budgets and verbose capture remain available.

Native output has a versioned, content-validated index. Valid caches skip
extraction and file writes. Cache validation runs at startup before gameplay,
with limits of 128 models, 8,192 piece names and 64 MiB of payload reads. Only
names and triangle counts remain in memory across mission changes. Source
resource fingerprints still prevent one mod from borrowing another's pieces.
An incomplete or corrupt cache regenerates safely. Unsupported source meshes
and failed writes are remembered for the current mission instead of retried
for every fragment.

The cache is bounded. Once per process, before startup validation, the shim
prunes `openshim/cache/chunks` synchronously (a few hundred directory entries;
a background thread could delete a folder the first mission is about to read).
It deletes superseded version trees (anything under `native/`, `gibs/`,
`fallback/` or `casings/` other than the version the running build writes; the
current names come from `include/native_chunk_prune.h`), then per-model folders
unused for `ChunkCacheMaxAgeDays` (default 30), then least recently used
folders until the whole cache is under `ChunkCacheMaxMB` (default 256). Both
are `[General]` keys in `openshim.ini`; 0 disables that limit. Last use is the
folder's modification time, refreshed once per folder per process on a cache
hit or write (existing caches simply use their current modification time).
Current `fallback/` and `casings/` shapes, loose `.material` files, unknown
files, and any symlink or junction are never deleted. The result is one
`[CHUNKCACHE] prune removed=... freedMB=... kept=... sizeMB=... ms=...` log line.

On a genuinely new model, extraction remains a one-time first-use operation.
Faces are grouped in one pass rather than rescanned for every skeleton bone;
the skeleton-link lookup skips vertex-buffer parsing. Rendering remains bounded
by the existing 256-slot cap, with no additional simulation objects or changes
to fragment lifetimes. Extra visible geometry can still have a rendering cost;
this is not a promise of zero overhead for arbitrary assets and hardware.

## Compatibility and limits

- Reads little-endian Ogre mesh versions 1.41, 1.8 and 1.100, and skeleton
  versions 1.10 and 1.80. Like Ogre's own reader, meshes are parsed by chunk
  content and position rather than declared lengths: shipped stock and
  Resurgence exports mis-state them by 1 to 17 bytes in both directions.
  The parse must end at one of Ogre's trailing chunks (LOD, bounds, names,
  edges, poses, animations, extremes), so content cut short still fails.
  Offline, 1,210 of 1,211 installed skeleton-linked meshes extract; the
  remaining ISDFC `issold_cockpit-old` references a bone its skeleton lacks.
  Uses the shipped Ogre DLL's exported functions and
  its two-word SharedPtr / DataStream ABI; no replacement Ogre is loaded.
- Reads bytes directly into shim-owned buffers. Returning a large Ogre STL
  string to the newer shim CRT is unsafe because allocation alignment differs.
  Stream control blocks are released through the owning DLL's destructor and
  allocator.
- Requires triangle lists, float3 positions and a usable skeleton resource.
  On a rotated bone, normals/binormals/tangents must be float3 or float4.
  The engine also needs native fragment nodes whose geometry names correspond
  to skeleton groups. A monolithic ungrouped mesh cannot acquire an authored
  physical fracture hierarchy from rendering data alone.
- Pieces use bind geometry, not a snapshot of the animated pose at death.
  Unsupported or malformed input fails closed and can use existing payloads.
  A recognized model's absent group uses only the stock debris fallback.
- Cache paths use the game installation root and safe normalized bone names.
  The Ogre group preserves active-mod resource selection. GOG Windows runtime
  is validated here; Steam, Proton and Wine were not exercised in this pass.

## Runtime fracture of one-piece models (FractureOnePiece)

A craft or building whose part tree has no turret GEO (class 65) is cut as
one hull at death by `[General] FractureOnePiece` (default on): every GEO,
including rotors, fins, legs and gun mounts, is cut together in bind pose, in
the frame of the skeleton's single root bone (the heaviest-weighted bone when
there are several roots), so an animated leg or rotor never carries the hull.
Walkers (cvwalk, avslf)
therefore fracture. A model with a turret part (avtank, gun towers, howitzers,
svrecy) keeps stock GEO chunks only; the prewarm pass and
`SkinnedGibsBeginFullFragment` walk the object's part tree for that check, and
the death path logs `[FRACTURE] skip mesh=... reason=turret part` once per model.
A craft that already threw stock GEO chunks through `PartialFragmentObject`
(svfigh's wings, then its body) is cut at death with those geos left out:
the partial-fragment hook records each shed chunk's geo name, and
`FractureOptions::excludeBones` drops every triangle whose dominant bone is
one of them (exact name, else case-insensitive) or a descendant of one. That
path logs `[FRACTURE] cut mesh=... excluding N shed geos: a,b` once per model
and geo set. The names come from the CreateChunk hook, which is installed with
`[General] ChunkMeshes=1`, gibs, fracture or a chunk trace; when a thrown chunk
has no recordable geo name (or more than 32 are thrown) the craft keeps stock
chunks and logs
`[FRACTURE] skip mesh=... reason=partial fragment, shed geos unknown (stock chunks kept)`.
An exclude list with any name that matches no bone, or that leaves no face, gives no pieces
(stock chunks). The sorted, lower-cased exclude set joins the in-memory key and
the cache hash; an empty set leaves both unchanged.
`NativeChunks::ExtractFracture` bisects the mesh recursively
(4 pieces up to a 4 m bound radius, rising to 8 at 12 m; planes through 35-65 %
of the longest axis, tilted up to 30 degrees, all randomness hashed from the
mesh bytes), splits straddling triangles with every vertex element
interpolated, and closes each cut at once with an ear-clipped cap in an extra
`openshim_fracture_interior` submesh (dark scorched metal). Later cuts slice
earlier caps like any other face. Pieces are written in that bone's
bind frame (mesh space with no skeleton), centred, with `center` set, exactly
like the gib pieces, and cached under `openshim/cache/chunks/fracture/v1/<hash>/` (the hash includes the algorithm version, now 5).
After the cuts, each piece is split into its disconnected islands. Parts stay together when they touch
(triangles cross, or the gap is under 0.005x the radius) or when one sits wholly inside a closed shell.
Separated islands split into their own pieces; small ones merge into the nearest group by bounding-box gap,
and the total is capped at target + target/2.
A model under 1 m or with too few faces is cached
as a negative (`fracture.none`) and costs nothing on later deaths. The pieces
run in the SkinnedGibs pool (same slots, tick and render path) with a metal
ground response; each producer is gated by its own key. An open shell (abbarr,
which has no floor) cuts into chains rather than loops; the chains are joined
across the gap and capped, so its pieces are not hollow. Flat sheets stay open.

`[General] FracturePerPart` (default off, env `OPENSHIM_FRACTURE_PER_PART`,
always off in multiplayer) also replaces the stock chunks of a partial
fragment. Right after `CreateChunk` throws a part's stock chunk, the part is
cut on its own: `FractureOptions::includeBones` holds its geo name, which
keeps only the triangles of that bone and its descendants. The parts this walk
threw earlier go in `excludeBones`, and so do the parts earlier partial
walks of the same craft threw. The walk visits children before parents
(1.5 `004bef90_ChunkEffect_PartialFragmentObject.c` recurses into the child
at lines 31-32 before `CreateChunk` at line 40), so a parent's cut leaves out
the children already thrown. Only that one chunk
entry is withheld from drawing, and the hull is never hidden. A craft with a
turret part, a person, a part whose name (or an earlier part's name) matches
no bone, or a walk with an unnamed earlier chunk keeps its stock chunk. So
does a part under the size and face minimums, which is cached as a negative.
The include set joins the in-memory key (`base|<exclude key>|in=<include key>`)
and the cache hash behind its own separator. An empty set leaves both
unchanged, so whole-model caches are not touched. The shed name is still
recorded for the later FullFragment cut either way. A cut costs 20-105 ms
the first time (900-6000-triangle parts of `svfigh`) and is written to the
disk cache. The mission prewarm below therefore also cuts every part of each
live model in turn, so a kill's first throw of a part finds the cut ready.
A part whose excludes all lie outside its own subtree drops them, so it lands on
the same key as the prewarm's cut (a leaf part always does). A craft spends
at most `max(MaxGibs/4, 8)` per-part pieces within 1.5 s; a part past that
keeps its stock chunk (`skipped=cap`). One line per mesh and part, repeated only when the outcome
changes: `[FRACTURE] per-part geo=<geo> mesh=<mesh> pieces=<n>` or
`skipped=<mp|off|person|turret|nocapture|unknownshed|unmatched|small|nosuppress|spawn|cap>`.

The first fracture of each model type used to cost a 112-188 ms frame:
the mesh and gib-cache read, then the first `createEntity` of each piece,
whose material load probes every archive for its textures
(`reverse_engineering/notes/combat_hitch_and_sim_breakdown_20261021.md`). Each
mission now prewarms that 150 ms after its first sim tick, and again 2 s and
8 s after it for script-spawned craft, then with a light scan every 3 s for
craft built later. It walks the live GameObjects (a person gets its gib
payloads when SkinnedGibs is on; the rest below is for craft and buildings),
runs `PrepareFracturePayloads` in cache-only mode (it never runs the cutter:
a model with no fracture cache yet still pays that once, on its first death,
as before), and creates and at once destroys a
detached entity per piece. The entity has no scene node and is never
rendered. The mesh and materials stay loaded in Ogre's managers. With
`FracturePerPart` on, it then cuts each part (this does run the cutter, from
the disk cache when it can). A pass is spread over sim ticks, so it runs in
play, not behind the loading screen: a tick does at most 2 ms of work and two
piece entities (1 ms and one for the 3 s scans), and a pass ends after 240
ticks, leaving the rest to the next pass. The budget is only checked between
calls, so one call that runs long (a piece's `createEntity`, a model's cache
read, a part's cut) is a long tick whatever the budget (#1465).
It logs `[SKINNEDGIBS] fracture prewarm pass=... parts=... ms=... maxSliceMs=...`
when a pass ends. A single call of 50 ms or more is also logged by name, at most
16 per mission: `[SKINNEDGIBS] fracture prewarm slow call pass=...
kind=<piece|model|part|person> name=... part=... ok=... groupReadyBefore=... ms=...`
(`groupReadyBefore=0` on a piece: that call also registered the payload resource
group). Models first seen after the 8 s pass are picked up by the 3 s scans.
`OPENSHIM_DISABLE_FRACTURE_PREWARM=1` turns the prewarm off.

## Units that bring their own pieces

Chunk mods (the Workshop item "Explosion Chunks", and campaigns that bundle it)
point a unit's `[CraftClass] xplDetonate` or `[GameObjectClass] explosionName`
at a `quakeblast` explosion that throws authored wreck pieces. OpenShim's pieces
would be a second set on top, so for such a unit it draws none of its own: no
generated pieces, no fracture cut and no pilot gibs. The engine's fragments still
run; only their drawing is withheld. The choice is made per ODF at the first
death (`include/own_death_pieces_policy.h`), logged once as
`[CHUNKMESH] <odf>.odf throws its own death pieces`, and forgotten when the
mission ends. Units without such an explosion keep OpenShim's pieces.
`OPENSHIM_DISABLE_OWN_DEATH_PIECES=1` turns the check off.

Parts torn off just before the final blast are withheld the same way.

## Validation

Piece frames and recentring (local 1.0.0.46): all 67 CTest checks pass,
including rotated-bone positions and normals, the origin shift, bit-exact
cache centres and mis-sized chunk lengths. Each recentred chunk logs a frame
check against the fragment's node-local legacy geometry. Redux stores those
arrays turned 180 degrees about Y relative to the rendered mesh, while chunk
rendering matches Redux's own object placement (`FUN_006802b0`, quaternion via
row-major `FUN_0081f1e0`). The pivot probe (Sabre, recycler, two buildings,
skeletonless vehicle) generated fresh v4 pieces on GOG DX9 and DX11. All 86
recentred pieces agreed with the engine geometry on both renderers, including
the recycler's 24 rotated bones; no piece disagreed. DX9 exited with code 0.
DX11 reproduced the existing driver-thread shutdown fault, and the full set of
first-chance entries matched the 1.0.0.44 and 1.0.0.45 runs exactly. Motion
was not inspected visually.

The pivot correction (local 1.0.0.45) passed all 67 CTest checks, including
serialized Ogre identity/rotated quaternions and translated/scaled parent
hierarchies. The current ISDFC audit extracted 528 meshes; 27 lacked a usable
skeleton resource, and the existing old cockpit failed its bone-assignment
check. Offline Sabre wing pivots moved by 3.28 units and a recycler piece by
13.43 units. Corrected wing bounds agree with the engine's fragment-local
geometry, rather than retaining the displaced model-space centers.

A GOG DX9 probe destroyed a Sabre, recycler, ISDF/Scion buildings and a
skeletonless vehicle, assigned 86 native model pieces plus stock fallback
debris, and exited with code 0. DX11 completed the same five events and
assigned the same native pieces, but faulted during graphics shutdown. The
same exit fault and driver-thread stack reproduced with the previous
1.0.0.44 binaries; it remains a separate unresolved issue. This pass verifies
geometry and runtime binding; visual motion was not inspected. All temporary
mission files, mod selection and Ogre configuration were restored.

The pure extractor tests cover pivot rebasing, materials, rigid/soft/seam face
ownership, missing skeletons, endianness and every truncation of the fixture.
The full CTest suite passed (66 tests). An installed ISDF Chronicles asset
audit extracted 527 meshes, found 24 without an available skeleton link, and
rejected one old cockpit with invalid bone assignments. Live GOG DX11 tests
loaded generated stock and custom pieces, including a run with external
payload directories temporarily removed. Raw logs and the asset audit are
local evidence outside the public repository.

The stock-fallback regression passed with external payload directories removed:
the generated fallback shapes and native fvtank pieces both reached the live
Ogre render callbacks. The same bounded run destroyed a skeletonless zvtnk
vehicle and completed all four destruction events. The 66-test suite and
Windows deployment verification passed again for the fallback update.

The performance update (local 1.0.0.42) passed all 66 tests and live GOG
DX11/DX9 destruction probes. Each probe spawned 24 craft, then destroyed eight
at once in three waves. At 3840x2160, DX11 with 8x MSAA averaged 10.58 ms per
frame over the destruction interval with chunk meshes enabled, versus 7.63 ms
disabled; the enabled 95th percentile was 12.68 ms. DX9 without MSAA averaged
11.60 ms enabled versus 8.49 ms disabled. These are CPU presentation intervals,
not isolated GPU timings or a guarantee for other machines and missions.
The first burst still produced a 453 ms DX11 frame (196 ms with the feature
disabled), and a 403 ms DX9 frame. Cached preparation itself measured below
2 ms, so further investigation is required to attribute the remaining hitch.

Forced batch failure restored every logged eligible slot to an Entity, and
both generated stock shapes and native pieces reached actual Ogre/D3D draw
callbacks. This test deliberately enables diagnostics and is excluded from
timing comparisons. Captures with missing presentation events, incorrect
effective feature settings or incomplete mission startup are also excluded.

The mission 14 follow-up (local 1.0.0.44) attributed the first-death stall to
recursive Ogre resource discovery. Resource-group initialization now runs once
in the existing world callback before debris becomes active, retaining the
original first-use path if warming fails. A profiler-free 4K DX9 mission capture
reduced the largest measured gameplay frame from roughly 300 ms to 38 ms;
initialization itself took 265 ms during loading. This moves that work rather
than eliminating it. Shader/GPU uploads and cold extraction can still stall.

A cold-cache regression temporarily moved the entire generated native/v3 cache
aside. New fvtank, fvhsent and fvsentry pieces were generated after startup and
reached indexed Ogre/D3D draws through the already initialized resource group.
The original cache was restored afterwards. All 67 tests and the complete
Windows deployment check pass. See [mission 14 performance](ISDF14_PERFORMANCE.md)
for attribution, the separate reticle optimization and qualification limits.
