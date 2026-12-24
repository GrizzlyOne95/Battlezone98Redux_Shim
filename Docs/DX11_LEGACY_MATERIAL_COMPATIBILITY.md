# DX11 legacy material compatibility proposal

Date: 2026-09-16

Status: implemented through the first bounded instantiation slice
(one-pass known-family and fixed-function techniques; entity-transparency
clones preserve technique-count parity; multi-pass true fixed-function
techniques convert pass by pass; the aggressive path still fails closed pending
qualification)

Branch: `codex/entity-transparency-technique-parity`

## Implementation notes (2026-09-19)

Phase 1 is implemented on this branch: classification helpers, material /
pass / program diagnostics, once-only `[DX11COMPAT]` logging, counters, and
the DX11 shaderless-draw guard policy live in the pure engine module
`include/dx11_legacy_material_compat.h` /
`src/engine/dx11_legacy_material_compat.cpp` (covered by
`tests/dx11_legacy_material_compat_tests.cpp`, wired into
`scripts/run_render_profile_tests.ps1` and `tests/CMakeLists.txt`).

The runtime probe is wired into `EnhancedSchemeFallbackListener::
handleSchemeNotFound` in `src/patches/ogre_render_profile.cpp`: after the
existing supported-technique ladder misses, it selects the best semantic
source technique, inspects the first pass through a narrow defensive Ogre
ABI, and classifies it (fixed-function vs known legacy family vs unknown
custom). For a one-pass known-family or supported fixed-function source it
now clones the source with Ogre's exported `Technique::operator=`, assigns
the requested scheme/LOD, swaps only the VS/PS references to
`OSE_Compat_*` / `OSE_FixedFunc_*`, then calls exported
`Resource::load(false)` on the parent material. That reload is intentional:
the retarget marks the material for recompilation, so Ogre rebuilds its
supported-technique scheme/LOD table and loads the SM4 programs before the
listener returns the generated technique. The cache key is reserved before
mutation so a failed conversion cannot synthesize one technique per draw.

## Crash repair (2026-11-09)

A full dump of `battlezone98redux.exe` (PID 4908) showed an access violation
inside Ogre's `Technique::getPass`: the technique pointer was null. The
faulting transparency update was processing a `BaseWhite` entity clone. Its
source material had one technique, while
`EntityTransparencyMaterial_BaseWhite0.926084` had two. These clones are made
by the game's own EntityTransparencyMaterial code, not by Ogre: it builds the
`EntityTransparencyMaterial_` name and calls `Material::clone` (GOG exe
`0x00661f20`). Its transparency update (`0x00661ac0`) walks the techniques and
passes and fetches the paired technique by the same index, then calls
`Technique::getPass` on it with no null check. The extra clone entry therefore
produced a null source technique at index 1, and that game code called
`Technique::getPass` on it.

The extra entry came from the DX11 fixed-function compatibility fallback:
the run log records that this generated transparency material was converted
and retargeted through the normal synthesis path, which appends a technique.
For material names beginning `EntityTransparencyMaterial_`, the fallback now
retargets the selected existing technique in place, reloads the material, and
returns that technique. It does not append or remove entries, preserving the
technique count and index pairing expected by Battlezone. The runtime log marks
this with `action=retarget-in-place preserve-technique-count=1`. Other
materials continue to use the existing deep-copy synthesis path.

The in-place retarget only runs when the selected technique already has the
scheme and LOD the fallback would set; otherwise the clone is left stock and
the log says `reason=retarget-scheme-lod-mismatch`. Each pass's programs and
parameter objects are snapshotted first, and any later failure puts them back
and reloads the material, so a failed retarget leaves the clone unpatched with
its cache key reserved, as a failed append does. This fixes the identified
clone/source mismatch; in-game reproduction has not been run, so native
gameplay qualification is still needed to confirm the rendering result.

The initial mutation slice refused multi-pass techniques and the aggressive
unknown-custom path. Multi-pass true fixed-function techniques now convert
pass by pass (see "Multi-pass fixed function" below); multi-pass programmable
techniques and the aggressive path still fail closed.

Phase 2/3 resources ship on this branch:
`resources/renderer/enhanced/openshim_dx11_fixedfunc.program` +
`openshim_dx11_fixedfunc-sm4.hlsl` (fixed-function textured/untextured SM4
entry points plus per-family `OSE_Compat_*` adapters sharing that
implementation). They are part of the mandatory set validated by
`render_profile_resources` (version bumped 2 -> 3), so a partial install
fails closed with one clear warning instead of a half-working path.

Settings (`[Fixes] DX11LegacyMaterialCompat` / `DX11ShaderlessDrawGuard` /
`DX11LegacyMaterialAggressive`) are parsed in `LoadConfigLocked` with
defaults ON/ON/OFF. The player preset ships Compat=0 (off until the live
DX11 corpus qualifies instantiation), Guard=1 (safety net, allowlisted in
`scripts/run_ini_tests.ps1`), Aggressive=0. RTSS (Level 3) remains an
investigation item: the shipped Ogre build's generator availability,
ownership, thread requirements, and interaction with the scheme takeover
are unproven, so the probe reports `rtss=generator-unavailable` and skips
rather than guessing.

## Problem statement

Battlezone 98 Redux can load legacy/custom Ogre material content that was authored for the D3D9-era fixed pipeline or references only Shader Model 2/3 programs. Under D3D9 that content is usually still renderable because the renderer either accepts the old programs or falls back to fixed-function state. D3D11 has no fixed-function fallback and rejects legacy shader profiles.

The failure is confirmed by the 2026-09-16 ISDF Chronicles run:

- `BZLogger.txt` contains 1,300 copies of:
  - `Attempted to render to a D3D11 device without both vertex and fragment shaders - there is no fixed pipeline in d3d11`
- `BZOgreLogfile.log` contains 264 `Invalid target for D3D11 shader` messages for `vs_3_0`, `ps_3_0`, and some older targets.
- Examples include stock/legacy families such as `Base*`, `Effect_*`, `Sky_*`, `Textured_*`, `Untextured_*`, `UI_*`, terrain programs, and simple one-texture programs.
- Some mod materials are true fixed-function definitions with no `vertex_program_ref` / `fragment_program_ref` at all.
- Other mod materials are programmable but reference only legacy program families such as `Effect_vertex/fragment`.

The user-visible result is a black scene plus exception spam even though the same content works under D3D9.

The goal of this work is **not** to require mod authors or users to edit every `.material` file. OpenShim should provide a compatibility layer so old content can render under DX11 automatically where practical.

## Existing OpenShim seam

`src/patches/ogre_render_profile.cpp` already owns the renderer-profile material scheme listener and the `EnhancedSchemeFallback` compatibility path.

The current resolver can inspect material techniques through a deliberately small reverse-resolved Ogre ABI surface (`getNumTechniques`, `getTechnique`, scheme name, LOD, `isSupported`). Today it only returns an already-supported technique. If no supported technique exists, it returns `nullptr` and Ogre can eventually reach the D3D11 render path without both shaders bound.

That is the natural first seam for a compatibility resolver, but implementation should keep ABI growth narrow and avoid per-draw mutation.

## Compatibility goals

1. No manual edits to third-party mod `.material`, texture, or shader files for common legacy cases.
2. Preserve the original material's render state as closely as possible:
   - scene blending
   - depth test/write
   - culling
   - alpha rejection
   - diffuse/ambient/specular/emissive colours
   - texture units
   - addressing/filtering
   - texture transforms and animation (`scroll_anim`, rotation, scale)
   - fog participation
3. Leave valid native DX11 techniques untouched.
4. Leave DX9 behaviour untouched.
5. Cache compatibility techniques/materials at load/first-use time; do not synthesize them per draw.
6. Unknown custom shaders must fail safely and diagnostically rather than producing hundreds of exceptions per frame.
7. Avoid silently replacing a genuinely custom programmable effect with a flat texture unless an explicit aggressive compatibility option is enabled.

## Recommended compatibility ladder

Use an ordered resolver. Each level is progressively less exact.

### Level 0 - existing native supported technique

Keep the current behaviour first:

1. exact requested scheme + requested LOD, supported
2. exact scheme + degraded/compatible LOD, supported
3. compatible base/default scheme, supported

If this succeeds, return it unchanged.

### Level 1 - known legacy shader-family remap

Some mod materials are not fixed-function; they reference BZR/legacy program names whose only available implementation is SM2/SM3.

Examples from the failing run include:

- `Effect_vertexHLSL` / `Effect_fragmentHLSL`
- `Textured_vertexHLSL` / `Textured_fragmentHLSL`
- `Untextured_vertexHLSL` / `Untextured_fragmentHLSL`
- `Sky_vertexHLSL` / `Sky_fragmentHLSL`
- `simple_one_tex*`
- selected UI/simple utility shader families

For known families, clone the source technique/pass state and replace only the incompatible program references with OpenShim-owned SM4 equivalents.

Example mapping concept:

```text
Effect_vertexHLSL      -> OSE_Compat_Effect_vertex
Effect_fragmentHLSL    -> OSE_Compat_Effect_fragment
Textured_vertexHLSL    -> OSE_Compat_Textured_vertex
Textured_fragmentHLSL  -> OSE_Compat_Textured_fragment
```

This should be table-driven and case-insensitive. Do not rewrite files on disk.

The mapping table should live in a pure/testable engine module rather than being scattered through the Ogre hook.

### Level 2 - true fixed-function emulation

If a pass has no usable VS/PS and its semantics are fixed-function, generate a DX11-compatible pass using OpenShim-owned shaders.

Suggested resources:

```text
resources/renderer/enhanced/openshim_dx11_fixedfunc.program
resources/renderer/enhanced/openshim_dx11_fixedfunc-sm4.hlsl
```

Suggested logical programs:

```text
OSE_FixedFunc_Textured_vertex
OSE_FixedFunc_Textured_fragment
OSE_FixedFunc_Untextured_vertex
OSE_FixedFunc_Untextured_fragment
```

Ship normal SM4 targets and feature-level-9.x compatible targets if required by the supported DX11 floor.

The first implementation should cover the overwhelmingly common legacy path:

```text
world/view/projection transform
vertex diffuse colour
material diffuse/ambient contribution
texture unit 0
texture matrix / UV animation
fog
alpha
```

The shader should consume Ogre automatic constants rather than reaching into Battlezone scene state directly.

Important: copying a `TextureUnitState` is not enough by itself once a programmable fragment shader is attached. Texture-stage combine operations that were previously executed by the fixed pipeline must be represented in the compatibility shader.

Start with a bounded support set and expand based on real mod telemetry:

```text
0 texture units
1 texture unit:
  modulate
  replace
  add
  alpha_blend / common alpha cases
```

Log unsupported combinations once per material/pass instead of guessing.

#### Vertex-input variants (2026-09-26)

Fixed function tolerated any vertex layout; D3D11 does not. `D3D11VertexDeclaration::getILayoutByShader` requires every element of the bound vertex shader's input signature to exist in the mesh's vertex declaration and throws `Unable to set D3D11 vertex declaration` on each draw otherwise. That exception escapes `Root::renderOneFrame`; the game's catch at `0x007C7340` asks `0x007AE480` to lower graphics quality and, when it cannot, logs `Closing application due to complete render failure` and exits.

ISDF Chronicles `isdfms10` hit this on load: `prop.mesh` (object #1) is a Blender export with `POSITION/NORMAL/TANGENT/TEXCOORD0` and no `DIFFUSE`, while `OSE_FixedFunc_Textured_vertex` read `COLOR0`. Its `foliage` and `water` materials took the fixed-function path and every draw threw. Native BZR geometry such as the mire foliage meshes carries `DIFFUSE` and was unaffected.

The vertex entry points therefore compile in input-reduced variants (`COMPAT_NO_VERTEX_COLOUR`, `COMPAT_NO_TEXCOORD`):

```text
OSE_FixedFunc_Textured_vertex_novc       POSITION, TEXCOORD0
OSE_FixedFunc_Textured_vertex_nouv       POSITION, COLOR0
OSE_FixedFunc_Textured_vertex_novc_nouv  POSITION
OSE_FixedFunc_Untextured_vertex_novc     POSITION
```

`handleSchemeNotFound` passes the requesting `Renderable`. The runtime reads its `RenderOperation` vertex declaration (vtable slot 3, SEH-guarded, re-entrancy-guarded) and `Dx11Compat::FitVertexProgramToInputs` swaps the resolved vertex program, OSE_Compat family adapters included, for the variant whose inputs the mesh supplies. Output signatures are unchanged, so the paired fragment program stays the same. The swap is logged once as `[DX11COMPAT] material=<m> vertex-inputs=<list> fit=adapted vs=<from> -> <to>`. A mesh without `POSITION` is declined with `reason=vertex-inputs` and falls back to stock. An unreadable declaration counts as "no vertex colour": dropping a tint is cosmetic, while requiring a missing `COLOR0` is fatal.

`BillboardSet` (every Ogre ParticleFX billboard renderer) is answered without calling it: its `getRenderOperation` writes `mVertexData->vertexStart`, and `mVertexData` is null until the set first builds its buffers, which happens after the scheme miss. The probe faulted on the first frame of every particle system (OgreMain `+0xE7D61`, write to `0x10`). When slot 3 is the exported `BillboardSet::getRenderOperation` (or the body its incremental-link thunk jumps to), the runtime reports the declaration `_createBuffers` always builds: `POSITION`, `DIFFUSE`, `TEXCOORD0`. (2026-10-11)

Limitation: the generated technique belongs to the material, so the first renderable to miss decides the variant. A material shared between a mesh with `DIFFUSE` and one without still works as long as the mesh without it is the one that decides, because the `_novc` variant binds on both. If the mesh with `DIFFUSE` decides first, the other mesh gets the `COLOR0`-reading program.

#### Stock `Glow/Null` input guard (2026-09-27)

The glow compositor draws non-glowing objects with the stock `Glow/Null` material. Its `Untextured_vertex` program reads `COLOR0`, although the pass's black diffuse value makes that input irrelevant. On meshes without `DIFFUSE`, including ISDF Chronicles' `prop.mesh`, D3D11 therefore throws `Unable to set D3D11 vertex declaration` during the glow pass.

On the render thread, after the OpenShim shader payload is available, the runtime looks up `Glow/Null` and verifies that it still has exactly one technique and one pass, still uses the stock `Untextured_vertex` / `Untextured_fragment` pair, and still has black diffuse RGB. Only when every invariant matches, it rebinds the vertex stage to `OSE_FixedFunc_Untextured_vertex_novc`. That variant reads `POSITION` only and preserves the outputs consumed by the stock fragment program, so the pass remains black without requiring `COLOR0`. Any changed shape, program, diffuse value, missing export, or missing replacement program leaves the material untouched and emits one diagnostic. The single returned material reference is retained for process lifetime rather than releasing through an assumed private Ogre `SharedPtrInfo` layout.

The guard runs when either `DX11LegacyMaterialCompat` or `DX11ShaderlessDrawGuard` is on (2026-10-11; before that it needed compat). It repairs a stock material rather than converting a mod's, and a mod that adds nothing but a `scheme glow` technique turns the glow pass on for the whole scene: ISDF Chronicles' SP-6 pump shotgun (laser and reflex-sight materials) threw about 100 `Unable to set D3D11 vertex declaration` per second with compat off.

#### Two texture units, suppression, and in-place conversion (2026-09-28)

On `isdfms10` under DX11, the ISDF Chronicles rain material `xrain` threw `Attempted to render to a D3D11 device without both vertex and fragment shaders` about 7,500 times in 56 seconds. Each throw aborted the rest of the frame and hid further faults behind it.

- **Two stages** (`CompatPath::FixedFuncTextured2`). The runtime reads each stage's combine state through the exported `TextureUnitState::getColourBlendMode`, `getAlphaBlendMode` and `getTextureCoordSet`, with `blendType` as a layout canary. `IsSupportedTwoStageCombo` accepts both stages on UV set 0 with default alpha, stage 0 `modulate`, and stage 1 `modulate`, `add` or `alpha_blend`. Programs: `OSE_FixedFunc_Textured2_vertex[_novc]`, which gives each stage its own `texture_matrix`, and `OSE_FixedFunc_Textured2_fragment_{modulate,add,alphablend}`. That covers the rain family (`xrain`, `xrainL`, `xrainR`, `acidrain`, `rainbox`) and the ported BZBase emissive overlays. The single-unit path reads its one stage the same way: with default alpha, `colour_op add` binds `OSE_FixedFunc_Textured_fragment_add[_lit]` (`saturate(lit + tex)`) and `colour_op replace` binds `OSE_FixedFunc_Textured_fragment_replace` (no lit twin). `alpha_blend`, an unread stage, a non-default alpha op or any other combine keep the modulate pair, so no single-pass material is newly declined.
- **Suppression** (`CompatPath::SuppressPass`). A fixed-function pass outside the support set, or a multi-pass fixed-function technique with any pass outside it (see "Multi-pass fixed function" below), is suppressed when every technique Ogre could fall back to still has a shaderless pass. The pass binds `OSE_FixedFunc_Suppress_vertex/fragment`, which reads `POSITION` only, clips everything and discards: nothing is drawn and nothing throws. It is logged once as `[DX11COMPAT] material=<m> path=suppress reason=<r> ... action=skip-draw`. When a programmable fallback exists, the historical decline is kept.
- **In-place conversion of sibling techniques.** A fixed-function technique whose scheme matches the active scheme never misses, so it never reaches the ladder. `water` is the live case: its only technique sits in `scheme glow`, so the main scene misses and gets a synthesized clone, but the glow compositor matched the original and drew it shaderless. Once a material has been synthesized on a miss, every other fully shaderless technique it owns is converted in place with the same policy and the same synthesis exclusions, logged as `[DX11COMPAT] material=<m> converted-in-place technique=<n> scheme=<s> path=<p> vs=<vs> ps=<ps>`. Passes this layer converted (untargeted `OSE_FixedFunc_*` / `OSE_Compat_*` pairs) classify as native on later misses.

Not covered: a fixed-function technique on a material that never misses a scheme is still drawn as-is.

#### Multi-pass fixed function (2026-11-11)

The Workshop mod BZP's setup-area door and dome (`startdor`: 3 passes, `startdom`: 2 passes; every pass `lighting off`, one scrolling texture unit, its own `scene_blend`) were suppressed as `reason=multi-pass-fixedfunc` and drew nothing on D3D11.

- `DecideMultiPassCompat` takes one `LegacyPassDesc` per pass. When every pass classifies `TrueFixedFunction` and maps to `FixedFuncUntextured`, `FixedFuncTextured` or `FixedFuncTextured2` by the single-pass rule (`FixedFuncPathForPass`, the same rule `DecideCompatPath` uses), the technique takes `CompatPath::FixedFuncMultiPass` (`fixedfunc-multipass`, counted as fixedfunc) and each pass binds its own pair from `ResolveCompatPrograms`. Otherwise, including a mix of programmable and shaderless passes or a pass only aggressive mode could take, the whole technique keeps its previous answer: suppressed when every fallback is shaderless, else declined. There is no partial conversion.
- The runtime fits vertex inputs, applies the stale-payload unlit fallback, checks program existence and the synthesis exclusions for every pass before any mutation. A refusal on any pass sends the technique to that previous answer, logged once with the failing pass index. Scene blend, depth, cull, fog and the texture units' `scroll_anim` survive because the clone deep-copies each pass; the fixed-function programs already apply `texture_matrix 0`.
- Sibling techniques converted in place follow the same rule.
- Logged once on success as `[DX11COMPAT] material=<m> path=fixedfunc-multipass passes=<n> pass-paths=<p0>,<p1>,...`, followed by the usual applied or `converted-in-place` line.
- Each one-unit pass binds the fragment for its own `colour_op` (see Two stages above), so `startdom` pass 2 (`colour_op add`) resolves `OSE_FixedFunc_Textured_fragment_add` and adds its texture as fixed function did.

#### Pass emissive / self-illumination (2026-10-05)

Under DX9 fixed function a `lighting on` pass is lit per vertex as `saturate(emissive + ambient * sceneAmbient + diffuse * sum(lights))`, and its texture stages combine against that colour. A `lighting off` pass skips lighting and feeds the vertex colour (white when absent) straight to the stages; its emissive is ignored. The `OSE_FixedFunc_*` programs used to drop the emissive term, so fixed-function glow never appeared under DX11. ISDF Chronicles' `ivptank_ck_*` cockpit lamps show it: they are `lighting on`, `ambient 0`, and their lit state is the pass emissive, animated at runtime with `exu.SetMaterialPassColors(clone, { emissive = c, diffuse = c }, -1, 0)`.

- The runtime reads the source pass's `Pass::getLightingEnabled()` (exported; SEH-guarded; unresolved reads as off) into `LegacyPassDesc::lightingEnabled`.
- For lit passes, `ResolveCompatPrograms` binds the `*_lit` fragment twin on the true fixed-function paths: `OSE_FixedFunc_Textured_fragment_lit`, `OSE_FixedFunc_Untextured_fragment_lit`, and `OSE_FixedFunc_Textured2_fragment_{modulate,add,alphablend}_lit`. Each twin uses its sibling's entry point and defines plus `COMPAT_LIGHTING_EMISSIVE`, and binds `param_named_auto emissiveColour surface_emissive_colour`. Ogre reads that auto constant from the pass on every draw, so runtime emissive changes take effect. Vertex programs are unchanged, so the `_novc` / `_nouv` input reductions and the native `.bgra` rule still apply.
- The shader computes `lit = min(vColor + emissive, max(vColor, 1))` before the stage combine (modulate: `lit * tex`; add: `lit + tex`; replace ignores it, so it has no twin). This clamps like fixed function, and a black emissive (the default) returns `vColor` exactly. Existing content therefore draws unchanged.
- Lighting-off passes keep the historical programs, so they ignore emissive as DX9 does. `FamilyRemap` and `AggressiveGeneric` also keep them: they stand in for programmable passes whose own shaders replaced fixed-function lighting, and the stock legacy families never read emissive.
- If a deployed payload predates the twins, the runtime falls back to the sibling (`[DX11COMPAT] material=<m> emissive twin absent ps=<lit> -> <unlit>`). The draw survives and only the glow is lost.

Still approximated: these programs do not evaluate dynamic lights, specular, or the pass ambient. `lit` remains vertex colour × surface diffuse plus the `0.25 × sceneAmbient` floor. For lighting-off passes, fixed function would also ignore surface diffuse, which these programs still multiply in. With the default white diffuse there is no difference.

### Level 3 - optional RTSS-generated fallback

Ogre's RT Shader System is designed to generate shaders for fixed-function material state. Redux already exposes evidence of `ShaderGeneratorDefaultScheme` in runtime behaviour, so RTSS may be available in some form.

Investigate whether the shipped Ogre build exposes enough RTSS functionality to ask the existing generator for a DX11-compatible technique for arbitrary fixed-function materials.

If this can be invoked safely from the game's existing Ogre runtime, it may provide broader fixed-function coverage than a hand-maintained shader for:

- multiple texture stages
- more blend operations
- lighting variants
- generated texture coordinates
- more complex legacy state

Do **not** make RTSS the only path until its availability, ownership, thread requirements, and interaction with OpenShim's scheme takeover are proven. Treat it as a possible higher-coverage backend behind the same resolver.

### Level 4 - aggressive generic compatibility mode

Optional and OFF by default.

For unknown legacy programmable shader families that have unusable SM2/SM3 programs, an `Aggressive` mode may substitute a generic textured/untextured compatibility shader based on pass state.

This will not preserve custom shader semantics, so it should be clearly marked as best-effort. Its purpose is to prefer visible-but-imperfect geometry over black geometry for abandoned mods.

Do not enable this by default until tested against a representative mod corpus.

### Level 5 - shaderless-draw guard

Add a final DX11 safety net so one unsupported material cannot spam exceptions or stall rendering.

Before the render system reaches the known D3D11 `_render` exception path, detect the absence of a usable vertex or fragment program and skip the draw.

The guard must:

- be DX11-only
- log once per unique material/technique/pass/program combination
- include material name when that context can be captured earlier in the pass-binding path
- increment counters for diagnostics
- never be the normal compatibility path

Suggested message:

```text
[DX11COMPAT] skipped shaderless draw material=xrain technique=0 pass=0 vs=<none> ps=<none>
```

This converts catastrophic black-screen exception spam into a bounded compatibility miss.

#### Draw-time guard (2026-11-11)

Implemented in `src/patches/ogre_render_profile.cpp` ("DX11 draw-time shaderless guard"), with its bookkeeping in `include/dx11_draw_guard_policy.h` (tests: `tests/dx11_draw_guard_policy_tests.cpp`). Gated by `[Fixes] DX11ShaderlessDrawGuard`, default ON. It does nothing on DX9.

- **Why.** The scheme-miss ladder only sees materials Ogre asks `handleSchemeNotFound` about. A shaderless technique that is the active scheme's own technique is drawn directly. `D3D11RenderSystem::_render` throws on it, and the exception unwinds the rest of that frame's render queue. The BZP menu broke in bursts this way.
- **Hook.** An inline detour of the exported `Ogre::SceneManager::renderSingleObject` (`?renderSingleObject@SceneManager@Ogre@@MAEXPAVRenderable@2@PBVPass@2@_N2PBV?$HashedVector@PAVLight@Ogre@@@2@@Z`). The detour follows the export's incremental-link `E9` thunk to the body, and the expected prologue is `55 8B EC 6A FF`.
  - If the pass lacks a vertex program or a fragment program (`Pass::hasVertexProgram` / `hasFragmentProgram`), the draw is skipped. Otherwise the original runs unchanged.
- **Logging.** Each material is keyed by `(Resource::getHandle, Resource::getStateCount)`, found through `Pass::getParent` -> `Technique::getParent`.
  - Each new key logs one line: `[DX11DRAWGUARD] skipped shaderless draw material=... state=... technique=... scheme=... pass=... missing=vs|ps|vs+ps`.
  - Lines are capped at 64 and keys at 256. One notice marks the cap.
  - A reloaded material gets a new state count, so it counts as a new key.
- **Conversion.** Nothing is changed inside the render queue. Each new key is queued once, and an Ogre `FrameListener::frameStarted` resolves it before any scene rendering.
  - Resolution checks that the material is still alive (`ResourceManager::resourceExists(handle)`, same state count, same name). It then runs the existing in-place converter with the material's effective compat config.
  - The converter applies the same `IsExcludedFromSynthesis` exclusions, fail-closed paths and program-existence checks. It also skips GPU-skinning clones and requires valid renderer resources.
  - The outcome is logged once: `converted techniques=N` or `declined reason=...`. Conversion needs `DX11LegacyMaterialCompat=1`; otherwise the reason is `compat-disabled`.
  - A pass missing only one program is never converted (`no-fully-shaderless-technique`).
  - A decline because the renderer is not ready yet (`renderer-resources-unavailable`, `abi-unavailable`) is retried on later frames, up to 600 attempts, before the outcome is logged. Other declines are final for that key.
  - Whatever is not converted stays skipped, without further log lines.
  - The first frameStarted drain logs `[DX11DRAWGUARD] frameStarted drain active` once, which confirms that the listener fires.
- **Coverage.** Only draws through `renderSingleObject` are guarded. `SceneManager::manualRender` (compositor `render_quad`) and the stencil shadow-volume path call `RenderSystem::_render` directly, so a shaderless pass there still throws.
- **Conflict.** The Ogre animation profiler (`ogre_animation_profiler/observer_install.inl`) detours the same entry while profiler collection or isolation is active. Whichever installs first wins. The other fails closed on the prologue check and logs that it was not installed.
- **Unverified.** These points have no live DX11 run yet: the guard's behaviour with the BZP menu, the frameStarted timing in BZR's loop, and whether D3D11 would have tolerated a missing pixel shader on a draw the guard skips (point lists, geometry-shader passes).

## Technique construction: clone state, do not reconstruct it field-by-field

Where possible, copy/clone the original technique and passes, then replace only unusable GPU program references.

Avoid a hand-written list such as:

```text
copy scene_blend
copy depth_write
copy cull
copy texture_unit
...
```

because legacy material scripts can contain state we did not anticipate. Ogre's own technique/pass copy semantics are preferable if the required ABI can be resolved safely.

If direct cloning cannot be reached safely through the current binary ABI, prefer creating an OpenShim-owned companion material/technique through a narrow set of resolved methods rather than mutating the source material in place.

Generated compatibility objects should be cached by something equivalent to:

```text
(material identity, requested scheme, lod, source technique, compatibility variant)
```

and invalidated only when the material is unloaded/reloaded.

## Source-technique selection

When no supported technique exists, the compatibility generator still needs the best semantic source.

Recommended search order:

1. exact requested scheme + requested LOD, even if unsupported
2. exact requested scheme + closest LOD, unsupported allowed
3. base/default/blank scheme + requested or closest LOD
4. first technique as last semantic template

Do not simply clone technique 0 unless all better matches fail.

## Fixed-function vs legacy-program classification

Treat these as separate cases.

### True fixed-function

```text
no vertex program
no fragment program
```

Use fixed-function emulation.

### Known legacy programmable family

```text
vertex/fragment program references exist
program target unsupported by DX11
program name matches known BZR/legacy family
```

Use the family-specific SM4 adapter.

### A mod's own program beside a stock family program

A pass that names a stock family on one stage and a program of its own on the
other keeps both, natively, when Ogre reports the source technique as supported
on D3D11 (`PairsCustomProgramWithFamily`, `path=native reason=custom-program`).
The family adapter would replace the mod's program: `ISDFC_FX/*` particles lost
the vertex program that leaves out the stock BGRA swizzle, and red drew blue
(#1809). On an unsupported technique the pair is still remapped.

### Unknown custom programmable family

```text
program references exist
program is unsupported
family is unknown
```

Default behaviour:

- log once
- do not pretend the custom effect is fixed-function
- allow shaderless guard to skip it safely if no better path exists

Aggressive mode may use the generic adapter.

## Proposed implementation structure

Keep policy/testable classification separate from Ogre binary hooks.

Suggested files:

```text
include/dx11_legacy_material_compat.h
src/engine/dx11_legacy_material_compat.cpp
src/patches/ogre_render_profile.cpp
src/patches/dx11_legacy_material_runtime.cpp   # if the runtime seam becomes large
resources/renderer/enhanced/openshim_dx11_fixedfunc.program
resources/renderer/enhanced/openshim_dx11_fixedfunc-sm4.hlsl
```

Pure engine module responsibilities:

- classify legacy program families
- choose fallback variant
- map program names
- decide safe/aggressive behaviour
- build cache keys
- expose reason codes for logging/tests

Runtime module responsibilities:

- resolve the minimum Ogre ABI needed to inspect/copy techniques and passes
- instantiate/cache compatibility techniques
- bind OpenShim GPU programs
- capture material/pass context for diagnostics
- install shaderless-draw guard if required

## Suggested settings

Names are proposals; do not ship them until the implementation exists.

```ini
[Fixes]
DX11LegacyMaterialCompat = 1
DX11ShaderlessDrawGuard = 1
DX11LegacyMaterialAggressive = 0
```

`DX11LegacyMaterialCompat` should default ON once qualified because there is no mod-side setting capable of fixing abandoned content automatically.

`DX11LegacyMaterialAggressive` should default OFF because it may intentionally replace unknown custom shader semantics with a generic approximation.

Keep this independent of `EnhancedSchemeFallback`:

- `EnhancedSchemeFallback` selects an existing usable base technique when an Enhanced scheme is missing.
- `DX11LegacyMaterialCompat` makes an otherwise DX9-only/fixed-function technique executable on DX11.

## Resource deployment

Extend the existing render-profile resource validation/deployment contract rather than creating a second resource loader.

Any new mandatory compatibility shader files should be included in `render_profile_resources` validation and its unit tests so a partial installation cannot silently enable the feature with missing shader assets.

If the feature is compiled in but resources are missing, fail closed to:

```text
compat feature unavailable + one clear startup warning
```

rather than enabling a half-working path.

## Diagnostics

Add bounded diagnostics that answer why a material failed or which path repaired it.

Examples:

```text
[DX11COMPAT] material=xrain source=default/0 path=fixedfunc-textured cached=1
[DX11COMPAT] material=White_Clouds path=family-remap family=Effect
[DX11COMPAT] material=FancyWater unsupported custom programs vs=ModWaterVS ps=ModWaterPS action=skip
```

Recommended counters for exit/summary logging:

```text
native supported techniques
legacy family remaps
fixed-function generated techniques
RTSS generated techniques (if implemented)
aggressive generic fallbacks
unsupported custom shader passes
shaderless draws skipped
```

Do not emit per-frame messages after the first unique occurrence.

## Validation plan

### Automated

Add engine-independent tests for:

- known shader-family mapping
- case-insensitive aliases
- fixed-function classification
- unknown custom family classification
- safe vs aggressive policy
- source-technique selection policy where it can be modeled independently
- stable cache-key generation
- config default/parse coverage once settings are implemented
- renderer resource validation for any new `.program` / `.hlsl` files

Run:

```text
scripts/run_ini_tests.ps1
scripts/run_render_profile_tests.ps1
ctest
scripts/verify_windows.ps1
```

Compile the HLSL targets as part of validation where tooling is available.

### Live DX11 corpus

At minimum test:

1. stock Redux map on DX11
2. Enhanced profile on DX11
3. ISDF Chronicles case that reproduced the black screen
4. a pure fixed-function material such as the observed `xrain` case
5. a legacy-program material such as the observed `Effect_*` / `White_Clouds` case
6. texture scrolling / animated texture state
7. alpha-blended particles/clouds
8. fogged geometry
9. untextured geometry
10. a deliberately unknown custom SM3 shader to verify safe degradation

Start live diagnosis windowed with FSAA disabled so material compatibility is isolated from unrelated driver/device issues. Then re-test at high resolution/FSAA after the material errors are eliminated.

Acceptance criteria:

- no recurring `Attempted to render to a D3D11 device without both vertex and fragment shaders` exceptions
- no black-screen failure caused by fixed-function-only mod materials
- known legacy shader families render through SM4 adapters
- unsupported custom shaders produce bounded diagnostics, not exception floods
- DX9 output/path is unchanged
- native DX11 materials are unchanged
- common fixed-function state visually matches DX9 closely enough for compatibility use

## Implementation phases

### Phase 1 - diagnostics and safety

- add classification helpers/tests
- capture material/pass/program names around the failing path
- add once-only diagnostics
- add DX11 shaderless-draw guard

This immediately prevents a single bad mod material from producing thousands of render exceptions.

### Phase 2 - fixed-function compatibility

- add OpenShim fixed-function SM4 shaders
- add the smallest Ogre ABI required to build/cache a compatibility technique
- preserve source pass/texture state through cloning/copy semantics
- support 0/1 texture unit common operations, texture matrix animation, fog, alpha

This should solve pure fixed-function materials without any mod edits.

### Phase 3 - known legacy shader-family adapters

- map stock/BZR SM2/3 families seen in real logs to SM4 equivalents
- reuse existing OpenShim Enhanced SM4 implementations where semantics match
- add dedicated adapters only where necessary

This should solve materials that reference old BZR shader families without editing those materials.

### Phase 4 - broader compatibility

- investigate existing RTSS integration as an automatic generator for complex fixed-function state
- expand multi-texture and blend-op coverage from real corpus telemetry
- optionally add aggressive generic fallback for abandoned custom shaders

## Recommendation

Implement the compatibility resolver rather than telling mod authors to add DX11 techniques manually.

The best long-term architecture is:

```text
legacy/custom material
        |
        v
existing supported technique? ---- yes ---> render unchanged
        |
        no
        v
known legacy shader family? ------ yes ---> cached SM4 family adapter
        |
        no
        v
true fixed-function pass? -------- yes ---> cached OSE fixed-function shader
        |
        no
        v
RTSS can safely generate it? ----- yes ---> cached generated technique
        |
        no
        v
aggressive compatibility enabled?  yes ---> generic best-effort shader
        |
        no
        v
log once + skip shaderless draw safely
```

That provides a global compatibility layer for old Workshop/community content while retaining native behaviour for correctly authored DX11 materials and keeping DX9 untouched.
