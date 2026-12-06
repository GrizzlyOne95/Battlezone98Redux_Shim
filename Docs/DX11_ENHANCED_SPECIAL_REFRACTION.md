# DX11 Enhanced special refraction

Issue #1111. A render-only refraction effect for two specials on the DX11 Enhanced pipeline:

- **Phantom VIR** (ODF class `imagerefract`). Stock hides the unit with no effect at all. With this option, a cloaked unit becomes a ghost of its own hull (see "Mesh method"): the scene behind is bent through the hull with a red/blue fringe, under a pale cool fill, a bright flickering rim (Fresnel), scan bands climbing the hull, and a waver that now and then drops the ghost out for a beat.
- **RED Field** (class `radardamper`, radar jamming; the unit stays visible). A red energy shield: a shell of the unit's own mesh, pushed out by 3% of its bounding radius (more tears a hard-edged hull apart along its split normals), with a red-tinted refracted body, a hexagon lattice fixed to the hull with cells that light up, a hot orange Fresnel rim, a slow pulse, a bright band sweeping up, and a short scanline/static tear about once every 1.6 s on average.
- **Fallback.** A unit the mesh method cannot take (no provable Entity, a cloak in the middle of the stock alpha fade, the materials or scene texture unavailable) gets the screen-space ellipse instead: a soft ellipse over its bounding sphere (1.6x for RED Field) with the same look. A unit is never drawn both ways.
- **Own craft.** When the player's own unit runs either special, external views draw it like any other unit; cockpit view draws a screen-edge cue instead (see "Own craft" below).

Nothing in the simulation, network or save state is read for writing or changed.

## Enabling

```ini
[DX11Enhanced]
SpecialRefraction = 1
```

`OPENSHIM_DX11_ENHANCED_REFRACTION` overrides the key (`DiagnosticSwitch::Requested`). The option is called **DX11 Refraction** on the OpenShim Settings page (Video category). It is off by default and needs a restart.

It only runs when all of these hold:

- the key or variable is on;
- `RenderProfiles::IdentifyActiveRenderSystem()` reports Direct3D 11 (the D3D11 renderer DLL is also loaded in DX9 processes, so the module's presence does not count);
- the effective render profile is Enhanced, checked every frame, so switching to Redux or Retro turns it off at once;
- the D3D device is feature level 11_0 or higher, and the shaders compiled.

FXAA only checks the switch and the D3D11 renderer. The profile check here is stricter, which matches the `[DX11Enhanced]` comment in `openshim.ini` ("inert under RenderProfile = Redux or Retro").

## Who sees what

All of these rules are in `include/dx11_enhanced_refraction_policy.h` and tested in `tests/dx11_enhanced_refraction_policy_tests.cpp`.

The point is that players learn what the effects look like, so they are not limited to friendly units.

| Unit | Single player | Multiplayer, gates lifted | Multiplayer otherwise |
| --- | --- | --- | --- |
| Own team and allies | yes | yes | yes |
| Everyone else | yes | yes | no |

- "Gates lifted" is `OsVersionHandshake::MpGateLiftActive()`: every peer announced the same OpenShim build and the host set `[Multiplayer] LiftGatesWhenAllOpenShim = 1`. It is host-authoritative, so all peers agree. Without it, non-friendly units show no effect, as in stock.
- "Ally" means same team, or `GameObject::IsAlly(localPlayer, unit)` (engine row `RtsPowerIsAlly`, 0x004DB510). Team 0 is never friendly.
- A non-friendly unit is drawn only when the scene depth test is available (a depth target matching the colour target). Without that test, an enemy bubble would show through terrain.
- The decoder still needs both bits of a pair, so the 0x400 hide bit on its own (set for other reasons, e.g. multiplayer flags) never lights a unit up.
- Debug aid: the environment variable `OPENSHIM_DX11_ENHANCED_REFRACTION_DEBUG_FORCE=cloak|red` (no ini key) draws every non-player unit as that kind and ignores the flags and all of these rules (the own craft keeps its real flags and its cue). `selfcloak|selfred` instead forces only the own craft, to capture its cue in cockpit and external views. Forced units go through the mesh method like real ones: a forced cloak swaps a normally visible unit's materials and forces it into group 59 every frame (the unit then shows only as the refraction), a forced RED gets a shell. It only takes effect when the option is on, and it logs one warning at startup. Use it for frame captures only.

## Own craft

`RefractionPolicy::OwnCraftCue` decides how the local player's own unit shows an active special, using `CurrentViewMode` (engine row; the same int EXU `GetCameraView` reads):

| View | Cue |
| --- | --- |
| Cockpit (view mode 1), or the view mode can't be read | screen-edge cue |
| Any other view (external/third person) | the unit's mesh (or ellipse fallback), like any other unit |

The screen-edge cue is one full-screen quad (shader kinds 3 and 4), drawn after the unit ellipses with no depth test. Its strength is zero over the middle half of the screen and rises along a soft rounded-rectangle vignette to the edges (`EdgeMask` in the shader), so the reticle and the centre are never touched. HUD and cockpit draw after the pass.

- Phantom VIR (kind 3): a subtle untinted shimmer at the edges.
- RED Field (kind 4): the same, plus a faint red tint at the edges and the occasional scanline flicker of the unit bubble.

In an external view the camera can sit inside or within 0.5 m of a RED Field bubble (1.6x the radius); the projection culls it then, and nothing is drawn for that frame.

## Mesh method

`src/patches/dx11_enhanced_refraction_mesh.cpp`, driven from an Ogre `FrameListener::frameStarted` the refraction file registers on Root (`EnsureMeshFrameListener`). frameStarted runs after the sim frame and before Ogre walks the scene, so a render queue group set there is the one the frame renders with; it is also where the scene mutation drain creates and destroys scene objects. Every frame it classifies the arena with the same rules as the ellipse pass (`ClassifyUnits`: decode, visibility rule, own-craft cue, `DEBUG_FORCE`) and hands the survivors to `RefractionMesh::Update`.

### Engine facts (GOG Redux 2.2.301)

| Fact | Evidence |
| --- | --- |
| Bridge root = `*(GameObject+0xF0)`; the GameObject per-frame calls the bridge update with it | FUN_004db100 `0x004DB491 mov eax,[edx+0F0h]` / `0x004DB498 call 00680BD0` |
| root+0x00 = obj76 (the bridge reads its matrix at +0x20) | FUN_00680bd0 `0x00680C75`..`0x00680C7A` |
| root+0x94 = the unit's `Ogre::Entity*` | `0x00680C06`; `setRenderQueueGroup` through vtable +0xC8 at `0x00680DA3`, `0x00680DBA`, `0x00680ED0` |
| root+0x98 = its `SceneNode*` | `0x00680BFA`; `setOrientation` (vtable +0x24) `0x00680D0A`, `setPosition` (+0x2C) `0x00680D69` |
| Group every sim frame: 6 own craft, 7 otherwise; 0 when obj76+0x14 & 0x50000000 | `0x00680D99 push 6`, `0x00680DB0 push 7`, `0x00680EBE and edx,50000000h` / `0x00680EC6 push 0` |
| Alpha fade: obj76+0xD0; between the two thresholds a wrapper at root+0x9C (FUN_006616a0) edits the SubEntity materials; above the upper one the group is 0 | `0x00680EA9`, `0x00680EF9`..`0x00680F49`, `0x00680FB4` |
| RED Field (0x20000001) does not hide the mesh | not part of the 0x50000000 test above |

The unit is resolved fresh every frame: root[0] must be the GameObject's obj76, the Entity must pass the RTTI check and the SceneManager name proof (`OgreEntityLiveness`), and root+0x98 must be the Entity's parent node. Otherwise the unit keeps the ellipse.

### Phantom VIR: the unit's own Entity

1. Records each SubEntity's material name, `getCastShadows()`, the group the game set this frame and its visibility flags.
2. Assigns `OpenShim/Refraction/Cloak` to every SubEntity, `setCastShadows(false)`, `setRenderQueueGroup(59)`, and the unit's visible flags (`setVisibilityFlags`).
3. Every following frame: the group is forced back to 59 (the sim re-set it to 0), the visibility flags back to the visible value, shadows stay off, and a SubEntity the game re-assigned is recorded as its new original and swapped again (a name with the `OpenShim/Refraction/` prefix is never recorded as an original).
4. At Ogre `frameEnded`, every SubEntity still on a refraction material is set back to its original, and the visibility flags to the game's value, so the sim frame between two renders sees stock material names and its own flags; step 3 swaps again at the next `frameStarted`. A record whose unit is no longer provably the same (arena sequence, root+0x94 Entity, root+0x98 node, Entity's parent node) is forgotten instead.

**How the game hides a cloaked unit.** Live trace (`lcbmars`, a Grizzly with `gphantom` switched on through `exu.FireSpecialWeapon`): the Entity stays visible, in the scene graph and in group 50, but its visibility flags go from 0x7 to 0, so every viewport mask skips it. A swap that only changes material and group therefore draws nothing on a real cloak (the debug force sets no flags, so it never showed this). The visible value is the one the unit wore before (0x7 when first seen hidden).

A cloak whose alpha-fade wrapper (root+0x9C) exists keeps the ellipse: the wrapper is editing those materials. Step 4 is what makes this safe. The wrapper (`FUN_006616a0`, built by the bridge update on a fade) makes one part per SubEntity (`FUN_00662210` -> `FUN_006623e0`) that captures `getByName(getMaterialName(sub))`, clones it once (`FUN_00661f20`, `Material::clone`) to edit alpha, diffuse, ambient, blend and depth write, and sets the clone or, at alpha <= 0.001 (`FUN_00662340`) and in its destructor (`FUN_006622b0`), the captured name back. Had it been built while our material was on, it would have faded a clone of ours and put ours back at the end of the fade.

Ending a record restores only when the unit is the same one (above); otherwise it forgets the record and leaves the Entity alone. Mission end runs the refraction restore before GPU skinning releases its clones.

### RED Field: a shim-owned shell

`SceneManager::createEntity(unit Entity's MeshPtr)`, `shareSkeletonInstanceWith(unit Entity)` when both have a skeleton, `OpenShim/Refraction/RedField` on every SubEntity, no shadows, group 59, visibility copied from the unit Entity every frame, attached to the unit's SceneNode (root+0x98). The unit's Entity is not modified (beyond Ogre's shared-skeleton bookkeeping, which `destroyEntity` of the shell undoes).

### Render queue group 59

Stock uses nothing between 50 (world sprites) and 60 (screen-space cUI widgets and text, `reverse_engineering/notes/redux_scene_ui_boundary_20260921.md` section 3), so group 59 holds only refraction meshes. The seam pass now runs at the first group >= 59 (`RefractionPolicy::kSceneSeamGroup`). Ogre keeps a render queue group once it has been created, so after the first refraction mesh of the session group 59 exists (empty or not) and the seam is 59 every frame; before that it is 60, as before. Seaming at an empty 59 instead of 60 is harmless: nothing draws between them. With a mesh queued, the scene copy happens at the start of 59, before the meshes in it draw. Group 59 is after every world group except 95 (transparent and fading world meshes, which draw over the refraction and are not in the copy) and before every screen-space group, so the mesh never draws over UI text (a group above 60 would have overwritten group-60 text with the pre-text copy). FXAA still runs at 60, after the meshes, and anti-aliases them. 59 lies inside the Glow mask's `render_scene 10..90`, so both materials carry a `scheme glow` technique with `colour_write off`: a cloaked unit adds nothing to the Glow mask, as stock (group 0) did.

### Scene texture and materials

The seam pass copies (or resolves, under MSAA) the scene target into an Ogre manual texture (`TextureManager::createManual`, `OpenShim/Refraction/SceneCopy/<n>`, `TU_STATIC`, no mips) through its `ID3D11Texture2D` (`D3D11Texture::GetTex2D`), and the materials' `sceneCopy` texture unit points at it (`TextureUnitState::setTexture`). The texture follows the size and format the seam last saw; it is (re)created at frameStarted, and accepted only when its D3D texture is single-sample `D3D11_USAGE_DEFAULT` in the target's typeless family and its SRV has exactly the target's view format (so sRGB matches). Until it matches, the pixel shaders discard. They also discard when the texture's size differs from `viewport_size`, so the sniper and target-camera viewports draw nothing for a cloaked unit, as stock.

The material script and SM4 shader (`include/dx11_enhanced_refraction_mesh_assets.h`) are written into the chunk cache root (`openshim_refraction_mesh.material`, `openshim_refraction_mesh-sm4.hlsl`) by `EnsureDx11EnhancedRefractionMeshAssets` next to the LaserSight assets; a payload pack's file of the same name wins. Materials are loaded (shaders compiled) at the first frame of each mission. The program names carry a hash of the shader text (`MeshVP_<hash>`, `CloakFP_<hash>`, `RedFieldFP_<hash>`): Ogre's microcode cache is keyed by program name and its fingerprint covers only the mod's shader files, so a program that kept its name kept its old bytecode after every edit of this generated shader. Per-unit values travel as Renderable custom parameter 1420 (inflate, strength, seed); LocalDamage owns 1400..1410.

**Skinning: Ogre CPU skinning.** The vertex program has no `includes_skeletal_animation`, so Ogre blends a skinned Entity on the CPU while it carries a refraction material. That is the stock path: no stock craft material has a skinned program, so stock Redux CPU-skins every craft anyway. With `[DX11Enhanced] GpuSkinning` on, a converted unit drops to CPU skinning while it is cloaked and goes back to its GPU-skinning clones on restore (the recorded names are the clones); GPU skinning skips any Entity on a refraction material instead of reconverting it. The shell shares the unit's skeleton instance and blends its own vertices from it.

### Lifetime and restore

`RefractionPolicy::DecideMeshRecord` decides, for each record that is not drawn this frame (decloak, RED off, view change to cockpit, slot reused, now mid-fade, option or profile off):

- the SceneManager is gone or another, the Entity no longer passes the liveness proof, or the unit is not the same one (arena sequence changed, root+0x94/+0x98 no longer the recorded Entity/node, or the Entity's parent node is another): **forget** (nothing is written);
- otherwise **restore**: the original material names go back on every SubEntity still on a refraction material, cast-shadows goes back, and the group goes back to the value the game last set (`NextGameGroup`). A shell is destroyed whenever its record ends and the shell itself still passes the proof and still has the name Ogre gave it at creation.

| Edge | What happens |
| --- | --- |
| Decloak / RED off / own craft to cockpit | restore at the next frameStarted |
| Death, slot free or reuse | the Entity is proven first; a dead one is forgotten. A shell left on a destroyed node is detached by Ogre; one the game destroyed fails the proof and is forgotten |
| Mission end (`NotifyMissionRunStateChanged(false)`) | restore everything (the debrief still renders the world) |
| Mission start | forget everything; materials re-checked |
| World `destroyAllEntities` (`lifecycle_seams.cpp`) | shells destroyed before the world's Entities, swaps forgotten |
| Profile no longer Enhanced, pass faulted, target unsupported | restore everything; the method latches off for the session on a fault or unusable texture/target, and units keep the ellipse |
| Plugin shutdown | forget only (Ogre may be gone) |

Any fault inside the method is caught (SEH and C++), logged with its stage, latches the method off and runs one restore attempt.

## Where it runs

`src/patches/dx11_enhanced_refraction.cpp` registers its own `Ogre::RenderQueueListener` on the current SceneManager. It does this from the world render-queue hook (`Dx11EnhancedRefractionRenderFrameTick` in `bzr_hooks.cpp`). The listener also re-registers at each mission run-state edge (`Dx11EnhancedRefractionNotifyMissionRunStateChanged`), because a new world's SceneManager can reuse the old address. It first calls `removeRenderQueueListener`, so the listener is never registered twice. The FXAA listener registers only when the SceneManager pointer changes, so it has the same address-reuse gap. The pass runs at the first render queue group >= 60 of the main viewport, the world/UI seam the FXAA scene pass also uses, so cUI widgets, text and the HUD are drawn after it and are not distorted.

Per frame:

1. `preRenderQueues` on the main viewport opens the frame.
2. At the seam (the first group >= 59, see "Render queue group 59"), the GameObject arena (`CollectLiveGameObjectsFromArena`, liveness from the non-zero sequence at +0x15C) is scanned for decoded specials. Units that fail the visibility rule are dropped. The rest are projected with the main camera's view and render-system projection (`FrameBridge::ObserveViewportCamera`) and culled: behind the camera, camera within 0.5 m of the bubble, off screen, under 2 px, or beyond 400 m. Strength fades from 240 m to 400 m, and also fades as the bubble fills more of the screen. At most 32 units are drawn.
   Units the mesh method covers this frame are skipped (`RefractionPolicy::DrawEllipse`).
3. With no unit left and no mesh queued, the frame ends here: no copy, no draw. With a mesh queued the scene is copied into its Ogre texture (see "Scene texture and materials").
4. Otherwise the bound scene target is copied once into an owned texture. A multisampled target is resolved with `ResolveSubresource` instead. Then one screen-aligned quad (6 vertices, no vertex buffer) is drawn per unit, sampling the copy at displaced UVs. The quads are alpha-blended, write RGB only, and are depth-tested (`LESS_EQUAL`, no write) at the sphere's near point when the bound depth target matches the colour target. Terrain or craft in front of the unit therefore hide the effect.
5. Every context state the pass touches is captured and restored by a `SavedContextState`: the FXAA one, plus VS constant buffer 0.

The accepted target formats are 8-bit RGBA/BGRA/BGRX UNORM and their `_SRGB` forms, R10G10B10A2_UNORM, and R16G16B16A16_FLOAT. Any other format logs one warning and is skipped.

### Order with FXAA

When both are on, the refraction always runs first. The FXAA scene listener calls `RunDx11EnhancedRefractionAtSceneBoundary` just before its own pass, and the refraction runs at most once per frame. It does not matter which listener Ogre registered first: FXAA registers from Present, refraction from the world render-queue hook, and after a SceneManager swap either one can come first. FXAA then anti-aliases the refraction along with the scene.

## Engine facts (GOG Redux 2.2.301)

| Fact | Evidence |
| --- | --- |
| Phantom VIR active bits `0x40000400` on the owner's +0x14 word | `ImageRefract::Activate` FUN_004f2d20 ORs them; `ImageRefract::IsActive` FUN_004f2ce0 tests 0x40000000 |
| RED Field active bits `0x20000001` on the owner's +0x14 word | `RadarDamper::Activate` FUN_005b1d30 |
| Owner = `*(special+0x18)`, the unit's obj76 (`GameObject+0xF4`) | `multiplayer_vehicle_flags.cpp` hides flag billboards when obj76+0x14 & 0x600, which covers cloaked units. Confirmed statically: the BZ 1.5 PDB types the field as `_OBJ76*` (`ImageRefract::Activate` 0x005306FA calls `obj_set_flag(_OBJ76*)` on it and ORs `0x400` into its +0x14). Not yet confirmed with a live activation; the trace below does that. |
| Position = obj76 matrix posit (+0x20 matrix, doubles) | `TryGetGameObjectWorldPosition` (`path_block.cpp`, `mru_class.cpp`) |
| Sim to render space: `(x-o.x, y-o.y, -z-o.z)` | `WorldRenderOrigin` row 0x025F8E4C |
| Bounding radius = `GameObject::GetSphere()+0x0C` | engine row `GameObjectGetSphere` 0x00462400 |

The decoder requires **both** bits of a pair, so a single stray bit never lights a unit up. The flag word sits behind one constant, `kSpecialFlagsOnObj76`, in `dx11_enhanced_refraction.cpp`. If the trace shows that the GameObject word is the one that changes, flipping that constant is the whole fix.

### Flag verification trace

Set `OPENSHIM_DX11_ENHANCED_REFRACTION_FLAG_TRACE=1`. It works on its own and does not need the option on. About every 250 ms, the world render-queue hook compares GameObject+0x14 and obj76+0x14 for every live arena slot. Whenever either word gains or loses one of the tracked bits, it logs one line:

```
[REFRACT-FLAGS] slot=… object=0x… team=… GameObject+0x14 0x…->0x… obj76+0x14 0x…->0x… decode(obj76)=1|2
```

`decode` 1 means cloak and 2 means RED Field. The trace stops after 200 lines. To read the result: activate a VIR and then a RED Field, and confirm that the obj76 word gains `0x40000400` or `0x20000001` and the GameObject word does not.

## Known limits

- **The ellipse fallback is not a silhouette.** It covers the unit's projected bounding sphere, so a long or flat unit falling back to it gets a round ghost or shield bubble (shaded as a sphere: rim, and for RED a lattice bent toward the edge).
- **Mesh method limits.** The vertex shader needs POSITION and NORMAL in the mesh; a mesh without them is refused at setup and keeps the ellipse. Overlapping hull parts of one cloaked unit each blend once (no depth write), so they show a little more ghost. Group-95 transparent world meshes behind a refracting unit are not in the copy and draw over it. A unit beyond 400 m keeps its swap with zero strength (the shader fades from 240 to 400 m). The own craft's `[SinglePlayer] PlayerPaint` re-paint and GPU skinning surface variants queued while a unit is cloaked are not merged with the swap. A frame that changes the target size or creates the texture draws no mesh pixels.
- **Cockpit/HUD overlap needs a live check.** Anything drawn before render queue group 60 can be distorted, and the 3D cockpit may be among it. The near-point depth test hides the effect behind cockpit geometry that writes depth, but cockpit parts that do not write depth may still refract. Check this in cockpit view next to a friendly VIR.
- Overlapping bubbles each sample the scene from before any quad was drawn, so they do not refract each other.
- The effect is only as accurate as the camera matrices. A viewport whose projection is not the main camera's (a render-to-texture preview) never reaches the pass, because the pass checks the main viewport.

## Validation

- `tests/dx11_enhanced_refraction_policy_tests.cpp` (CTest `dx11_enhanced_refraction_policy_tests`) covers the flag decode, the visibility rule, the own-craft cue, the projection/cull, and the mesh method's choice (mesh, ellipse, nothing), restore/forget decision, ellipse exclusion and remembered game group.
- `fxc /T vs_5_0 /E VSMain` and `/T ps_5_0 /E PSMain` of `shaders/dx11_enhanced_refraction.hlsl` run in `.github/actions/build-win32/action.yml`.
- `scripts/run_ini_tests.ps1` pins `DX11Enhanced/SpecialRefraction = 0` in the shipped `openshim.ini`.
- Mesh method live checks, first: the log shows `mesh materials ready`, `mesh scene texture`, `first unit on the mesh method` and no `mesh ... fault`; a friendly VIR shows its hull as a translucent ghost (not black, not white, not opaque) and no ellipse; decloak gives the normal unit back with its own materials and shadow; a RED shell follows the unit's turret and animation; UI text and the HUD stay on top; Glow on and off; sniper view shows nothing for the cloaked unit.
- Live fixture: `reverse_engineering/test_missions/refraction_specials/refraction_cam.lua` over `addon\lcbworld\lcbmars.lua` (install the maps with `scripts/Install-RenderWorldMaps.ps1`) spawns a VIR and a RED Grizzly next to the player, switches both specials on with EXU and frames each with the cinematic camera (stations hang off the player; the camera does not orbit a cloaked unit). Run with `OPENSHIM_FRAME_CAPTURE_STEP_MS=50` so frame numbers map to game time.
- Live checks, still open: the flag trace, a friendly and an enemy VIR in single player (ghost visible, scene readable through it), an enemy VIR in multiplayer without the gate lift (nothing), a RED Field in SP and MP, the own-craft cue in cockpit view (edges only, reticle clean) and in an external view, FXAA on and off, MSAA on and off.
