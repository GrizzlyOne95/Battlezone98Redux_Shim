# 1998 intro film cockpit

`Ctrl+\` swaps the cockpit of any craft, in any mod, for the dash in Battlezone's 1998 intro
film. `[Display] IntroFilmCockpit` (Display options: **1998 Intro Cockpit**, off by default) only
sets how a session starts. Visual only, so it also works in multiplayer.

| Film | Game |
| --- | --- |
| left bar, green to red | hull |
| right pale-blue bar | ammo |
| screen: "Scrap:" and a number | scrap |
| dish on the left | the stock radar, live |
| ball on the right | leans as the craft turns, as in the film |

## How it works

- `src/patches/intro_cockpit.cpp`, rules in `include/intro_cockpit_policy.h`.
- One shim-owned mesh at the camera. `osh_film_dash.hlsl` draws it in view space and with the
  film's own field of view, so no craft's POV, scale or player FOV matters.
- The craft's cockpit stays loaded. Objects on its first-person node get visibility flags 0 while
  the dash is up and their own flags back after. Only parts found attached right now are touched.
- Shown in the cockpit view only (`CurrentViewMode` 1), never on foot.
- The radar projection moves onto the dish after the stock layout builder ran
  (`radar_layout.cpp`); the builder lays it out afresh each frame, so nothing needs restoring.
- Stock hull, ammo and scrap readouts yield through `ContextualHud::SetDashOwnership`, separate from the
  mask EXU owns. Weapon list and pilots stay.
- Art: `resources/ui/custom_widgets/osh_film_*`, installed to `openshim\ui`, and parsed in its own
  resource group at first use. If a file is missing the stock cockpit stays and the log says which.

## Limits

- The film shows a 4:3 picture. The dash is extended to 16:9; at 21:9 its ends are visible.
- The model, its measurements against the film and the exporter are kept outside this repository, in
  `BZ_IntroCockpit`.
