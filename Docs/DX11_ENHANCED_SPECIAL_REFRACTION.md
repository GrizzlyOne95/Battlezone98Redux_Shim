# DX11 Enhanced special refraction

Issue #1111. A render-only, screen-space effect for two specials on the DX11 Enhanced pipeline:

- **Phantom VIR** (ODF class `imagerefract`). Stock hides the unit with no effect at all. With this option, a cloaked unit gets a faint, untinted "predator" shimmer: a soft ellipse over its bounding sphere where the scene behind is pushed around by scrolling noise. The shimmer is strongest just inside the rim and almost zero in the middle.
- **RED Field** (class `radardamper`, radar jamming; the unit stays visible). A wider bubble (1.6x the bounding radius) with rising heat haze, a warm red rim, a ring that ripples outward, and a short scanline/static tear about once every 1.6 s on average.
- **Own craft.** When the player's own unit runs either special, external views draw the same ellipse as on any other unit; cockpit view draws a screen-edge cue instead (see "Own craft" below).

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
- Debug aid: the environment variable `OPENSHIM_DX11_ENHANCED_REFRACTION_DEBUG_FORCE=cloak|red` (no ini key) draws every non-player unit as that kind and ignores the flags and all of these rules (the own craft keeps its real flags and its cue). `selfcloak|selfred` instead forces only the own craft, to capture its cue in cockpit and external views. It only takes effect when the option is on, and it logs one warning at startup. Use it for frame captures only.

## Own craft

`RefractionPolicy::OwnCraftCue` decides how the local player's own unit shows an active special, using `CurrentViewMode` (engine row; the same int EXU `GetCameraView` reads):

| View | Cue |
| --- | --- |
| Cockpit (view mode 1), or the view mode can't be read | screen-edge cue |
| Any other view (external/third person) | the normal ellipse, like any other unit |

The screen-edge cue is one full-screen quad (shader kinds 3 and 4), drawn after the unit ellipses with no depth test. Its strength is zero over the middle half of the screen and rises along a soft rounded-rectangle vignette to the edges (`EdgeMask` in the shader), so the reticle and the centre are never touched. HUD and cockpit draw after the pass.

- Phantom VIR (kind 3): a subtle untinted shimmer at the edges.
- RED Field (kind 4): the same, plus a faint red tint at the edges and the occasional scanline flicker of the unit bubble.

In an external view the camera can sit inside or within 0.5 m of a RED Field bubble (1.6x the radius); the projection culls it then, and nothing is drawn for that frame.

## Where it runs

`src/patches/dx11_enhanced_refraction.cpp` registers its own `Ogre::RenderQueueListener` on the current SceneManager. It does this from the world render-queue hook (`Dx11EnhancedRefractionRenderFrameTick` in `bzr_hooks.cpp`). The listener also re-registers at each mission run-state edge (`Dx11EnhancedRefractionNotifyMissionRunStateChanged`), because a new world's SceneManager can reuse the old address. It first calls `removeRenderQueueListener`, so the listener is never registered twice. The FXAA listener registers only when the SceneManager pointer changes, so it has the same address-reuse gap. The pass runs at the first render queue group >= 60 of the main viewport, the world/UI seam the FXAA scene pass also uses, so cUI widgets, text and the HUD are drawn after it and are not distorted.

Per frame:

1. `preRenderQueues` on the main viewport opens the frame.
2. At the seam, the GameObject arena (`CollectLiveGameObjectsFromArena`, liveness from the non-zero sequence at +0x15C) is scanned for decoded specials. Units that fail the visibility rule are dropped. The rest are projected with the main camera's view and render-system projection (`FrameBridge::ObserveViewportCamera`) and culled: behind the camera, camera within 0.5 m of the bubble, off screen, under 2 px, or beyond 400 m. Strength fades from 240 m to 400 m, and also fades as the bubble fills more of the screen. At most 32 units are drawn.
3. With no unit left, the frame ends here: no copy, no draw.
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

- **Screen-space ellipse, not a silhouette.** The effect covers the unit's projected bounding sphere. It does not follow the hull outline, so a long or flat unit gets a round shimmer.
- **Cockpit/HUD overlap needs a live check.** Anything drawn before render queue group 60 can be distorted, and the 3D cockpit may be among it. The near-point depth test hides the effect behind cockpit geometry that writes depth, but cockpit parts that do not write depth may still refract. Check this in cockpit view next to a friendly VIR.
- Overlapping bubbles each sample the scene from before any quad was drawn, so they do not refract each other.
- The effect is only as accurate as the camera matrices. A viewport whose projection is not the main camera's (a render-to-texture preview) never reaches the pass, because the pass checks the main viewport.

## Validation

- `tests/dx11_enhanced_refraction_policy_tests.cpp` (CTest `dx11_enhanced_refraction_policy_tests`) covers the flag decode, the visibility rule, the own-craft cue and the projection/cull.
- `fxc /T vs_5_0 /E VSMain` and `/T ps_5_0 /E PSMain` of `shaders/dx11_enhanced_refraction.hlsl` run in `.github/actions/build-win32/action.yml`.
- `scripts/run_ini_tests.ps1` pins `DX11Enhanced/SpecialRefraction = 0` in the shipped `openshim.ini`.
- Live checks, still open: the flag trace, a friendly and an enemy VIR in single player (shimmer visible, centre almost clean, no tint), an enemy VIR in multiplayer without the gate lift (nothing), a RED Field in SP and MP, the own-craft cue in cockpit view (edges only, reticle clean) and in an external view, FXAA on and off, MSAA on and off.
