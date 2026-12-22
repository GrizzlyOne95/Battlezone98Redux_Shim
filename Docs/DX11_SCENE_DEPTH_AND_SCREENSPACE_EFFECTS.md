# DX11 scene depth and screenspace-effects investigation

Status: research/design anchor; no renderer implementation in this change.

Target: GOG Battlezone 98 Redux 2.2.301, D3D11 backend, OpenShim DX11 Enhanced.

## Purpose

Investigate one reusable **OpenShim scene-depth service** rather than solving depth access separately for SSAO, weather soft particles, depth haze, interactive fog, water intersections, and future contact/depth-aware effects.

OpenShim owns renderer capability and generic rendering implementation. ExtraUtilities (EXU) may later express mission-scoped intent through a narrow request/status bridge, but EXU must not own D3D11 resources, hook the render system, or manage scene-depth/compositor lifetime.

This investigation is motivated by two external reference packages supplied for analysis. They are **behavior/algorithm references only**. No file, shader, texture, DLL, or code from either package is committed here.

## Reference archives and provenance

Keep the original archives byte-for-byte unchanged outside this repository.

| Archive | SHA-256 | Relevant contents |
| --- | --- | --- |
| `ShaderSSAO-215-3-0-1549132333.zip` | `4cb66a9c59e4308838dae916abbcb0a9f36900e664f5b533a51d69c2c7d8dbe3` | Native Ogre SSAO compositor/material/HLSL reference |
| `KENSHI ENHANCED 1.0-945-1-1-1777749127.zip` | `a27a3a3a61849d7d76a191c2734c9ee15d663774c93765cea8a848d1a1d00080` | ReShade AO/SSDO, depth haze, bloom, depth helpers, effect toggling |

### `ShaderSSAO` files inspected

- `ShaderSSAO/materials/compositors/SSSAO.compositor`
- `ShaderSSAO/materials/post/SSSAO.hlsl`
- `ShaderSSAO/materials/post/SSAOB.hlsl`
- `ShaderSSAO/materials/post/SSAOF.hlsl`
- `ShaderSSAO/materials/post/SSSAO.material`
- `ShaderSSAO/materials/random.png`

Observed design:

- Ogre 2.x-style `compositor_node` integration, so the script itself is **not** a BZR/Ogre 1.10 drop-in.
- Inputs are a normal buffer plus depth (`global_gbuffer` slots in the reference).
- AO runs at half resolution.
- AO kernel uses 16 sample vectors and a random/noise texture to rotate the sample pattern.
- AO includes configurable radius/range, strength, near/far cutoff, and distance falloff.
- The included blur is an expensive geometry-unaware radial filter (`12` angular steps x `10` radial steps, roughly 120 taps per pixel). Treat this as something to improve, not copy.

### Kenshi Enhanced files inspected

Priority references:

- `reshade-shaders/Shaders/PPFX_SSDO.fx`
- `reshade-shaders/Shaders/AstrayFX/GloomAO.fx`
- `reshade-shaders/Shaders/MXAO.fx`
- `reshade-shaders/Shaders/OtisFX/DepthHaze.fx`
- `reshade-shaders/Shaders/PD80/PD80_02_Bloom.fx`
- `reshade-shaders/Shaders/ReShade.fxh`
- `ReshadeEffectShaderToggler.ini`

Useful observed patterns:

1. **Normal reconstruction from depth.** `PPFX_SSDO.fx` samples neighboring linear depths and builds an approximate view-space normal with a cross product. `GloomAO.fx` contains a more elaborate depth/normal reconstruction path. This suggests BZR should first prototype AO from depth alone before adding a persistent normal MRT/G-buffer.
2. **Depth-bilateral filtering.** `PPFX_SSDO.fx` rejects/attenuates blur samples across depth discontinuities. This is a better model for BZR AO filtering than the reference ShaderSSAO radial blur.
3. **Depth-aware haze filtering.** `OtisFX/DepthHaze.fx` uses separable horizontal/vertical filtering and weights neighboring samples by depth difference to avoid bleeding across strong geometry edges.
4. **Multi-stage post processing.** The prod80 bloom reference is useful as architecture inspiration for staged post-processing, but OpenShim's existing Enhanced roadmap remains authoritative for bloom/HDR design.
5. **Scene/UI separation.** The ReShade effect-toggler configuration is evidence of the practical need to keep world post effects away from UI/HUD draws. BZR should solve that in its own renderer ordering rather than depend on shader-signature toggling.

## Licensing rule

Do **not** port these shader files mechanically.

The Kenshi package is a mixed-license collection. Examples observed in the archive include:

- `MXAO.fx`: CC BY-NC-ND 3.0;
- `AstrayFX/GloomAO.fx`: Attribution-NoDerivatives 4.0 for portions identified by its header;
- `PD80_02_Bloom.fx`: MIT for the identified prod80 portions;
- other effects have their own authorship/license provenance.

Therefore:

- use these packages to identify techniques, data flow, tuning categories, and failure modes;
- implement OpenShim code independently from first principles, papers, Microsoft/D3D11 documentation, Ogre 1.10 APIs, or clearly compatible permissive references;
- do not copy shader source, kernels, constants, comments, textures, binaries, or packaged assets unless a later change performs a specific license/provenance review.

## Existing BZR evidence that constrains the design

This investigation builds directly on:

- `Docs/Archive/2026/FOG_COMPOSITOR_QUALIFICATION_20260908.md`
- `Docs/DX11_ENHANCED_RENDERING_ROADMAP.md`
- `Docs/DX11_ENHANCED_FXAA.md`
- `src/patches/dx11_enhanced_fxaa.cpp`
- PR #165 (`wip(fog): interactive fog wake renderer`) as a potential future depth-service consumer, not as the depth-service implementation.

The fog qualification established the important current constraints:

1. BZR's shipped Ogre D3D11 path creates an `R32_TYPELESS` main depth resource, but with the normal BZR `FSAA=8` configuration Ogre does **not** add `D3D11_BIND_SHADER_RESOURCE`.
2. At FSAA=0 Ogre can create a depth SRV, but its render-system member is not a reliable per-main-view depth handle: other render targets can overwrite it.
3. Sampling a depth resource while it remains bound as a writable DSV is invalid; the sampling pass must establish a safe read state.
4. The ordinary Ogre render queue is not a reliable "world complete, HUD not yet drawn" boundary in Redux. Vehicles pass through it, while terrain/cockpit/HUD have different ordering paths.
5. The existing Enhanced FXAA hook is a useful state-save/fullscreen-pass reference but is terminal and therefore too late for world-only SSAO/haze if HUD/cockpit are already present.

This means **depth resource access and effect insertion/order are separate problems**. Do not conflate them.

## Core architectural proposal

Build one internal OpenShim facility that can eventually expose:

```text
main-scene depth resource discovery
        |
        v
MSAA depth shader access / extraction
        |
        v
OpenShim-owned linear depth texture
        |
        +--> normal reconstruction
        +--> SSAO / SSDO-style obscurance
        +--> depth-aware haze
        +--> soft particles
        +--> interactive fog depth tests
        +--> water/intersection fades
        `--> later depth-aware effects
```

The first implementation should **not** require a normal G-buffer.

## Phase A - qualify the actual main-scene D3D11 depth resource

Before implementing AO, add diagnostic-only instrumentation that identifies depth resources unambiguously.

Record at minimum:

- `ID3D11Texture2D*` identity;
- width/height;
- `DXGI_FORMAT`;
- `SampleDesc.Count` and quality;
- bind flags;
- DSV format and view dimension;
- when the resource is bound/unbound as the active main DSV;
- render target/view dimensions active alongside it;
- whether the draw belongs to main gameplay, shadow/RTT, satellite, scope, shell/UI, etc. where this can be classified safely;
- resource creation/destruction across mission change, resize, fullscreen/window changes, and shutdown.

Acceptance for Phase A:

- prove which depth texture is the main gameplay depth surface under normal `FSAA=8`;
- distinguish it from shadow maps, satellite/secondary viewports, and temporary RTTs;
- prove its lifetime and resize behavior;
- do not mutate resource creation yet.

## Phase B - prototype shader-readable MSAA depth

The key experiment is whether OpenShim can make the main multisampled depth resource shader-readable without disabling BZR MSAA.

### Creation-time experiment

For the **qualified main scene depth texture only**, investigate augmenting the resource bind flags at creation time:

```cpp
D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE
```

The resource remains typeless (`R32_TYPELESS` is already expected from the shipped path), with appropriate typed views, e.g.:

```text
DSV: D32_FLOAT
SRV: R32_FLOAT + TEXTURE2DMS view dimension
```

Do not globally rewrite all depth resources. Shadow/RTT depth creation must remain untouched unless separately proven safe.

### Important D3D11 rule

D3D11 does not provide the ordinary color-style `ResolveSubresource` path for depth that we can assume here. The proposed experiment is instead:

1. expose the qualified MSAA depth texture as a `Texture2DMS<float>` SRV;
2. temporarily unbind the writable DSV before the sampling pass;
3. sample the individual MSAA depth samples in OpenShim HLSL;
4. reduce them manually into an OpenShim-owned single-sample depth texture;
5. restore the exact prior D3D11 state.

The reduction policy (`min`, `max`, representative sample, conservative rule, etc.) must be selected from BZR's actual depth convention and validated on geometry edges. Do not guess it from API convention.

### Required safety

Copy the state-preservation discipline of `dx11_enhanced_fxaa.cpp`: every mutated render target, DSV, SRV, viewport, shader, sampler, blend/depth/raster state, and binding must be restored on all paths.

Acceptance for Phase B:

- FSAA 8 remains enabled;
- extracted depth visually matches scene geometry and has stable edge behavior;
- no D3D11 debug-layer binding hazards;
- no corruption of shadows/RTTs/satellite view;
- clean resource teardown and recreation.

If augmenting the shipped depth texture is unsafe or impossible, document the failure precisely and fall back to evaluating an OpenShim-owned depth prepass. A prepass is a fallback, not the first choice, because it duplicates scene geometry work.

## Phase C - canonical OpenShim linear-depth product

Create an OpenShim-owned texture representing main-view linear depth with a documented contract.

Questions to settle explicitly:

- full versus half resolution;
- precision/format (`R32_FLOAT` initially unless evidence supports a smaller format);
- near/far/projection parameters and exact linearization formula;
- sky/background sentinel behavior;
- MSAA edge reduction policy;
- whether consumers access raw device depth as well as linear depth;
- frame validity and camera/view identity;
- alternate-camera behavior.

The service must expose state as **requested / supported / effective** rather than silently returning an invalid texture.

Suggested internal shape (names illustrative, not ABI):

```cpp
struct SceneDepthStatus {
    bool supported;
    bool effective;
    uint32_t width;
    uint32_t height;
    uint32_t sampleCount;
    const char* reason;
};

const SceneDepthStatus& GetSceneDepthStatus();
ID3D11ShaderResourceView* GetLinearSceneDepthSRV();
```

Raw COM pointers should remain internal to OpenShim. Any public/EXU bridge should expose capability/state and high-level effect parameters, not D3D11 objects.

## Phase D - reconstruct normals from depth before adding a normal MRT

Prototype view-space normals from neighboring linear-depth samples.

Start with a simple finite-difference/cross-product reconstruction, then improve edge selection if necessary by choosing the lower-depth-discontinuity neighbor on each axis.

Qualification scenes must include:

- flat terrain;
- steep terrain silhouettes;
- thin antenna/weapon geometry;
- vehicles against sky;
- overlapping units;
- building corners;
- grazing camera angles;
- MSAA edges.

Only add a dedicated normal target if captures demonstrate that depth-derived normals cannot meet the visual quality target.

Reason: BZR is a 32-bit process. Avoiding another persistent full-screen target saves both renderer complexity and address-space/VRAM pressure.

## Phase E - first AO prototype

Use the references only for high-level structure:

- half-resolution AO target;
- 8-16 sample quality tiers initially;
- per-pixel noise/rotation to suppress directional banding;
- linear depth + reconstructed view normal;
- radius/range rejection to avoid long-distance halos;
- near/far fade so AO does not fight atmospheric fog;
- physically conservative strength; AO should ground contact and creases, not globally dirty the image.

Do **not** copy the ShaderSSAO 120-tap radial blur.

Instead, use a separable depth-aware filter inspired by the general bilateral principle demonstrated by the references:

```text
AO half-res
  -> horizontal depth/normal-aware filter
  -> vertical depth/normal-aware filter
  -> composite
```

Keep an AO-only debug view and depth/normal debug views during development.

## Phase F - insertion/order integration

Do not ship SSAO by simply running it at today's terminal FXAA point.

The desired long-term ordering remains consistent with `DX11_ENHANCED_RENDERING_ROADMAP.md`:

```text
world / opaque scene
  -> world transparency / particles as defined by the HDR contract
  -> depth-aware world effects (AO/haze/etc.) at their qualified point
  -> bloom / tone mapping / grading
  -> presentation AA
  -> HUD / PDA / overlays at the intended display-space boundary
```

The exact order of AO relative to transparent effects must be chosen from the final linear/HDR scene contract, not from the reference packages.

The current render-order problem found by the fog qualification still requires one of:

- a qualified Redux render-path hook at the correct world/UI boundary; or
- the future OpenShim-owned scene-color/HDR target architecture, which can provide an explicit composition boundary.

Scene depth can be developed and debugged before that boundary exists; world-only post effects should not be considered release-ready until it does.

## Consumers and ownership

### OpenShim owns

- D3D11 depth-resource discovery/hooks;
- MSAA depth access/extraction;
- linear depth product;
- optional normal reconstruction;
- AO implementation and filtering;
- world post-effect render targets/compositor ordering;
- capability/fallback diagnostics;
- resize/device/mission lifecycle;
- quality/performance tiers.

### EXU may own

- mission-scoped requests such as enable/disable, AO strength/radius preset, haze/weather intent;
- Lua API and mission-facing status queries;
- weather/particle systems that consume OpenShim soft-particle capability indirectly.

EXU must **not** receive D3D11 SRVs, depth textures, or compositor instances.

### Campaign Reimagined may later own

- planet/mission tuning;
- artistic default intensity/radius/fade;
- exposure/fog interaction calibration;
- screenshots/visual acceptance for campaign environments.

No CR implementation should be required to qualify the generic depth service.

## Proposed narrow EXU/OpenShim bridge

Do not bind this ABI until OpenShim proves a useful renderer capability. When ready, prefer a versioned, renderer-agnostic surface such as:

```text
SetRenderEffectEnabled(name, enabled)
SetRenderEffectFloat(name, parameter, value)
GetRenderEffectStatus(name)
```

or a small versioned struct/enumeration equivalent.

Status must distinguish:

```text
requested = true
supported = false
effective = false
reason = "scene depth unavailable"
```

from a user-disabled effect.

The public bridge must not expose implementation details like `Texture2DMS`, SRVs, Ogre compositor handles, or shader program names.

## Diagnostics

Add a compact renderer diagnostic block before enabling effects by default. Suggested fields:

```text
SceneDepth requested=1 supported=1 effective=1
source=main-dsv format=R32_TYPELESS samples=8
linearDepth=1920x1080 R32_FLOAT
normalSource=reconstructed
AO requested=1 supported=1 effective=1 quality=medium halfRes=1
```

Failure examples should be equally explicit:

```text
SceneDepth requested=1 supported=0 effective=0 reason=main-depth-not-qualified
AO requested=1 supported=0 effective=0 reason=scene-depth-unavailable
```

## Test matrix

### Render modes

- Enhanced, Redux, Retro fallback behavior;
- FSAA 0/2/4/8 where supported;
- fullscreen/windowed;
- resize and Alt+Tab;
- mission -> shell -> mission;
- repeated mission transitions in one process.

### Cameras/passes

- normal gameplay camera;
- cockpit/interior view;
- sniper/scope where applicable;
- satellite/alternate viewport;
- shadow passes;
- loading/shell/UI-only states.

### Visual AO scenes

- terrain contact under vehicles;
- base buildings and corners;
- clustered units;
- sky silhouettes;
- foggy/distant terrain;
- explosions/particles/transparency crossing AO geometry;
- Moon/Mars/Venus/Titan benchmark saves from the Enhanced roadmap.

### Performance

Capture median/P95 GPU time and persistent render-target memory delta for:

- depth extraction only;
- depth + normal reconstruction;
- low/medium/high AO tiers;
- AO filter/composite;
- effect off baseline.

No effect should remain enabled by default until the cost is known at 1080p, 1440p, and 4K on the benchmark machine(s).

## Relationship to current work

- **PR #165 / interactive fog:** candidate consumer of scene depth if/when its renderer work resumes. Do not couple the depth service specifically to fog wakes.
- **EXU PR #24 / Kenshi-inspired weather:** baseline weather remains EXU/Ogre ParticleFX. The only dependency on this work is optional renderer-level soft-particle/depth-aware enhancement.
- **DX11 Enhanced HDR roadmap:** scene depth may be qualified earlier, but release integration of world post effects should follow the controlled scene-color/HUD ordering established by the renderer roadmap.

## Last-frame AO (implemented, off by default)

`[DX11Enhanced] ScreenSpaceAO = 1` (`src/patches/dx11_ssao.cpp`) is the first
depth consumer. It sidesteps the Phase F ordering problem by never compositing
AO into a finished frame:

0. **Scene pass.** The world is drawn by the first pass of a frame that
   renders the main viewport's camera. With the compositor chain (bloom/glow)
   that is an RTT viewport and the main viewport only composites a quad
   (measured 2026-12-06: 2.7 M pixel-shader invocations in the RTT pass, 3
   primitives in the main one), so keying on the main viewport binds AO to
   the composite and reads a cleared depth buffer. Without the chain the main
   viewport is the scene pass.
1. **Capture (frame N).** At the first render queue group >= 60 of the scene
   pass (its `postRenderQueues` if no such group is queued) the bound DSV texture is
   copied into an owned typeless twin with an SRV. D24S8/D32 at 1/2/4/8
   samples are accepted; MSAA is read as sample 0 (no depth resolve exists).
   The main camera's absolute view and `WithRSDepth` projection are read with
   `FrameBridge::ObserveViewportCamera`, the frame bridge's source.
2. **AO.** Compute only: half-resolution, 8 directions x 3 steps, normals from
   the smaller-step neighbour per axis, 2.5 m radius, a ~27 degree horizon bias (shallow creases between terrain triangles do not occlude), fades out by 400 m, then a
   separable depth-aware 9-tap blur. Output is R16G16F: AO and clip w.
3. **Apply (frame N+1).** The scene pass's `preRenderQueues` binds the AO
   to PS t34 and a 7-texel parameter texture to t35 (magic, strength, debug,
   tolerance, current-view -> frame-N-clip matrix, AO and full size). The Enhanced SM4
   base and terrain shaders (`OSE_SSAO_BLOCK`, gated on `ENHANCED_MODE &&
   !VERTEX_LIGHTING`) reproject `vViewPosition`, keep AO texels whose stored
   clip w is within 2% of the pixel's, and multiply ambient, IBL diffuse and
   specular occlusion, plus `lerp(1, AO, ScreenSpaceAODirect)` (default 0.3,
   texel 6) on the sun's (light 0, directional) direct diffuse. Direct specular and local
   lights are untouched. The direct share exists because on sunlit maps with
   `Ambient=0` (the Mars test map) ambient/IBL is so small that AO on it alone
   changed AO < 0.8 pixels by 0.3% (measured 2026-12-06). Other viewports, the seam itself, a moved render
   origin, a mission change or a device change unbind the slots (AO = 1).

GPU cost is measured with timestamp queries and logged as
`[SSAO] gpu avg over N frames: depth copy X ms + AO/blur Y ms`. A missing
prerequisite logs one `[SSAO] ScreenSpaceAO requested but does nothing: <why>`.
`OPENSHIM_SSAO_DEBUG=1` shows raw AO (grey) and rejected history (pale blue).

Known limits, to qualify live: the depth bound at the seam is assumed to be
the world depth (cockpit/HUD depth or a cockpit depth clear before the seam
would show in the debug view); particles that write depth occlude AO; moving
units lose AO where they moved (rejected, not ghosted); an 8x MSAA depth copy
at 4K moves about 265 MB per frame and dominates the cost.

## Cinematic look (implemented, off by default)

`[DX11Enhanced] CinematicLook = 1` (env `OPENSHIM_DX11_CINEMATIC_LOOK`) adds one LDR grade at the same world/HUD seam FXAA uses: the first render queue group >= 60 on the main viewport, or that viewport's `postRenderQueues` when no screen-space group is queued. When the FXAA scene pass is armed, the FXAA listener calls it right after FXAA; otherwise its own listener does. UI, text and the HUD are drawn afterwards and are not graded.

Per frame: copy (or resolve) the bound 8-bit UNORM target, an 8x8-block scene-luminance downsample to 1/8 size (R16F), a separable Gaussian blur (sigma 1.2% of the width) for the clarity mean, then one full-resolution draw: CAS (sharpness `CinematicSharpen`, default 0.35) on the five source taps, inverse tonemap `l/(1-0.7l)`, exposure 0.82, midtone clarity (0.28), ACES (Narkowicz), a shadow toe that blends back toward the original below mid grey (strength 0.6, so blacks keep about 2/3 of their value instead of under 1/4), the world grade, and a lerp toward the original by `CinematicLookStrength` (default 1.0).

The world grade is a table in `include/dx11_cinematic_look_policy.h`, keyed by the terrain atlas prefix (`LastTerrainWorldCode()`, as the planet environment swap uses): Moon `mn`, Mars `ma`, Venus `ve`, Europa `eu`. Every other world gets the neutral grade (curve, clarity and sharpen only). Other target formats (sRGB views, 10-bit, float) fail closed with one log line. All touched D3D state is saved and restored; size resources follow resize, and a new or removed device drops everything. GPU cost: `[CinematicLook] gpu avg ...` in openshim.log. Test aid: `OPENSHIM_CINEMATIC_LOOK_DEBUG_ALTERNATE=1` grades every other frame, so two consecutive `OPENSHIM_FRAME_CAPTURE` frames make an off/on pair.
## Brightness (implemented, 1.0 = off by default)

`[Graphics] Brightness` (issue #1473; Options > Video > Brightness, 70% to 150%, live) is a gamma curve on the finished world image: `out = in ^ (1 / Brightness)`, accepted 0.5 to 2.0. Black and white stay where they are, so nothing clips. It runs last at the same world/HUD seam, after FXAA, the HDR resolve and the cinematic look: the FXAA listener calls it when the FXAA scene pass is armed, otherwise its own listener runs special refraction, the HDR resolve and the cinematic look first, then the curve. If a HUD group has already started when the pass would run, it is skipped for that frame so the HUD is never brightened. The HUD, menus and text are drawn afterwards and keep their colours. Unlike the passes above it is not tied to the Enhanced profile: it works on DX11 in Retro, Redux and Enhanced. DX9 has no such pass and no display gamma ramp is used (a ramp changes the whole desktop and has to be put back on exit and after a crash), so the row is greyed out there.

At 1.0 (the default, and what Reset to Stock writes) the pass does not run, and until the setting first leaves 1.0 in a session no listener is registered and no D3D resource is created. Otherwise, per frame: copy (or resolve) the bound 8-bit UNORM target into an owned texture and draw it back through the curve. Other target formats (sRGB views, 10-bit, float) fail closed with one log line. All touched D3D state is saved and restored; the copy texture follows resize, and a new or removed device drops everything. Only the main viewport is adjusted. Because the adjusted image is what is in the back buffer, screenshots and captures include it. The parser and curve are in `include/dx11_brightness_policy.h` (`tests/dx11_brightness_policy_tests.cpp`); log lines are tagged `[Brightness]`.

## Initial implementation checklist

- [ ] Add read-only D3D11 depth-resource diagnostics; identify main FSAA=8 DSV.
- [ ] Prove depth resource lifetime and distinguish main view from shadow/RTT/secondary views.
- [ ] Prototype creation-time `D3D11_BIND_SHADER_RESOURCE` augmentation for the qualified main depth texture only.
- [ ] Create and validate `Texture2DMS<float>` SRV on the multisampled depth surface.
- [ ] Implement a state-safe MSAA depth extraction pass into an OpenShim-owned single-sample texture.
- [ ] Document/validate BZR depth convention and linearization.
- [ ] Add depth debug visualization.
- [ ] Prototype depth-derived normals; add normal debug visualization.
- [ ] Prototype half-resolution AO with depth/range rejection.
- [ ] Add separable bilateral AO filtering.
- [ ] Measure GPU cost and render-target memory.
- [ ] Qualify the world/UI composition boundary before enabling AO/haze in production.
- [ ] Define the narrow EXU request/status ABI only after the OpenShim capability exists.

## Non-goals for this PR

- no third-party shader/assets import;
- no ReShade dependency;
- no Ogre fork;
- no DX9 depth implementation;
- no default-on SSAO;
- no normal G-buffer commitment;
- no public ABI commitment before the renderer experiment succeeds;
- no claim that a reference algorithm is suitable without BZR-specific visual/performance qualification.

## Soft particles (implemented, off by default)

`[DX11Enhanced] SoftParticles = 1` (`src/patches/dx11_soft_particles.cpp`,
policy and shader patch in `include/dx11_soft_particles_policy.h`). World
sprites (render queue group 50: smoke, dust, fire, explosions) fade out over
the last 2 m before the opaque surface behind them, instead of ending in a
hard line where they cut into terrain, buildings or units.

- **Depth.** In the scene pass, when group 50 starts, the bound DSV's texture
  is copied into an owned typeless twin (sky, opaque meshes and terrain are in
  it by then). MSAA depth is reduced to sample 0 in an R32F texture by one
  compute pass. The view goes to PS t37 and a 2x1 RGBA32F parameter texture to
  t38: P22, P23, P32, 1 / fade distance; clear depth, magic 7.25. Both are
  unbound when group 60 starts, at the end of the pass and at the start of
  every other pass (shadows, reflections, glow, composite). This copy is
  separate from the last-frame AO copy, which is taken at group 60.
- **Shaders.** The sprite materials (`BZSprite/AlphaBlend`, `BZSprite/Additive`
  and their children; CR's `CR_Effect_*` copies) all use one pixel shader,
  `effect_fragment`. At frame start, outside any render traversal, the HLSL4
  delegates `Effect_fragmentHLSL4` and `CR_Effect_fragmentHLSL4` get a text
  patch (three anchors, each required exactly once) and are reloaded: an
  `SV_POSITION` input after the stock inputs (the input signature stays
  register-for-register with `effect_vertex`'s output), and
  `oColor.a *= OseSoftParticleFade(...)` after the colour line. Alpha only:
  the sprites blend `alpha_blend` or `src_alpha one`, so scaling alpha fades
  both without darkening. Both depths are linearized with the same projection
  terms, so the fade does not depend on what `SV_Position.w` holds.
- **Mod sprites use another shader.** The DX11 material compat layer
  (`ogre_render_profile.cpp`, log line `[DX11COMPAT] ... path=family-remap`)
  moves every material that uses `Effect_vertex`/`Effect_fragment` to
  `OSE_Compat_Effect_*`, unless its name contains an excluded word such as
  `sprite` or `hud`. Stock `sprite_a` stays; a mod's own explosion material
  does not. `openshim_dx11_fixedfunc-sm4.hlsl` therefore holds the same input
  and calls under `OSE_COMPAT_SPRITE_HOOKS`, and the patch for
  `OSE_Compat_Effect_fragment` only puts that define and the helper block in
  front of the source. It loads when the first mod sprite is drawn, so while a
  declared shader is not loaded the check runs every 30 frames, not every 300.
  Check the log for `OSE_Compat_Effect_fragment patched` before judging a mod
  effect.
- **Volumetric fog.** The composite fogs each pixel once, at the opaque depth
  behind the sprite. With `VolumetricFog = 1` the patched shader therefore ends
  with `oColor.rgb = OseSoftFog(...)`, which cancels that and leaves the fog at
  the sprite's own depth: `(c * Ts + (Ss - Sb) * I) / Tb` for alpha-blended
  sprites (#1754), `c * Ts / Tb` for additive ones (#1707). T is transmittance
  and S in-scatter, at the sprite (s) and at the surface behind it (b), from
  the previous frame's froxels. It is the last statement so that it works on
  linear colour in CR's shader too. A render object listener reads each
  pass's blend factors and depth write: `alpha_blend` gets the parameter
  texture at t40 as well, additive gets t38 only, and a pass that writes depth
  or has another blend gets neither and draws like stock (so it has no soft
  depth fade either), because the composite already fogs it at its own depth.
  Tb is limited to 1/16 when the result is positive, because bloom reads the
  scene before the fog and would flare; a negative result (haze to remove) is
  limited to 1/1024 only, or smoke stays hidden in front of dense fog.
- **What the composite does for this.** Alpha-blended colours may be negative,
  so it clamps after the fog, not before. `HdrHeatHaze` moves the scene lookup
  by whole pixels while fog is on, and the fog depth moves with it. An
  antialiased edge pixel of a near object over such smoke would still go
  negative; it is fogged like its farthest neighbour instead.
- **Not corrected.** `TerrainCullFade` and `SkyHorizonHaze` still follow the
  surface behind the sprite, and the stock distance fog in `effect_fragment`
  still runs, so far smoke gets both fogs.
- **Unbound means stock.** With t37/t38 unbound, `Load` returns 0, the magic
  does not match and the fade is exactly 1. Sky backdrops (`ACHILLES.MAP` and
  the rest, which also use `Effect_fragment`), the glow scheme and HUD-group
  draws therefore render as before.
- **Microcode cache.** Ogre 1.10 keys its microcode cache by name
  (`Direct3D11 Rendering Subsystem_<program>_<target>`), so the entry is
  dropped before the reload (or the stock microcode would come back) and again
  after it (so the patched microcode is never saved under the stock name). A
  compile error (or a throw) restores the stock source. Only a loaded program
  is patched: `Resource::reload` does nothing on an unloaded one, whose later
  first load would cache the patched microcode under the stock name. Under
  Campaign Reimagined only `CR_Effect_fragmentHLSL4` is loaded and patched.
- **Re-checks.** A mod's programs are re-parsed on mission load, so the patch
  is re-checked on each mission edge and every 300 frames; an already patched
  source is left alone.
