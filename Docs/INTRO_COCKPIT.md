# 1998 intro film cockpit

`Ctrl+\` swaps the cockpit of any craft, in any mod, for the dash in Battlezone's 1998 intro
film. `[Display] IntroFilmCockpit` (Display options: **1998 Intro Cockpit**, off by default) only
sets how a session starts. Visual only, so it also works in multiplayer.

| Film | Game |
| --- | --- |
| left bar, green to red | hull |
| right pale-blue bar | ammo |
| screen: "Scrap:" and a number | scrap; pilots in the same style on its right half (not in the film) |
| dish on the left | the stock radar, live |
| ball on the right | rolls a little the way the craft goes: ahead, sideways, into a turn |

## How it works

- `src/patches/intro_cockpit.cpp`, rules in `include/intro_cockpit_policy.h`.
- One shim-owned mesh at the camera. `osh_film_dash.hlsl` draws it in view space and with the
  film's own field of view, so no craft's POV, scale or player FOV matters.
- The craft's cockpit stays loaded. The submeshes on its first-person node are switched off
  while the dash is up and on again after (the engine rewrites the object's own visibility flags every
  frame). Only submeshes found attached right now are touched.
- Shown in the cockpit view only (`CurrentViewMode` 1), never on foot.
- The radar projection moves onto the dish after the stock layout builder ran
  (`radar_layout.cpp`); the builder lays it out afresh each frame, so nothing needs restoring.
- Stock hull, ammo, scrap and pilot readouts yield through `ContextualHud::SetDashOwnership`, separate from the
  mask EXU owns. The weapon list stays. The black plate behind the bars goes too, in both HUDs that
  draw one (`contextual_hud.cpp` stock, `legacy_hud.cpp` 1.5 style); it would cover the ball.
- With `HdrPipeline` on, the shader runs that pipeline's tone curve backwards, so the picture keeps the
  film's colours. If the curve in `dx11_hdr_pipeline.cpp` changes, change `tone` in the shader with it.
  It also divides by the exposure the pipeline is about to apply: the fixed part from a texel of the flag
  texture (t30), the automatic part from last frame's exposure texture (t29). `dx11_hdr_pipeline.cpp`
  binds both.
- The ball's directions are pinned by `intro_cockpit_policy_tests.cpp`. The craft's node has x right and z
  behind; the mesh has x left and z ahead.
- Art: `resources/ui/custom_widgets/osh_film_*`, installed to `openshim\ui`, and parsed in its own
  resource group at first use. If a file is missing the stock cockpit stays and the log says which.
- `osh_film_dash_d` holds the film's own colours and light on the modelled relief, `_e` what lights itself, `_n` the baked
  normals and gloss (DXT5: alpha = slope right, green = slope down, red = gloss). The shader uses `_n` only for what the
  mission's sun changes: its glint, and the shading of the relief against the smooth form.
- The bars' outlines are curved as in the film, and the fill line follows the curved top (`sag` in the shader).
- The lights along the top are animated in the shader (steady in the film): a pulse runs along the green lamps, the
  yellow ones blink, the red ones swell. `lights` in `osh_film_dash.program` sets seconds per run, resting level, peak
  level and seconds per swell; both times must divide 60. Resting = peak = 1 keeps the green lamps steady.
- The dash is drawn for the main view only (`kMainViewFlags`), so the target camera's inset does not show it, and Photo
  Mode puts it away.

## Limits

- The film shows a 4:3 picture. The dash is extended to 16:9; at 21:9 its ends are visible.
- The model, its measurements against the film and the exporter are kept outside this repository, in
  `BZ_IntroCockpit`.
