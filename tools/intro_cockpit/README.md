# The 1998 intro dash: model and art source

Source of `resources/ui/custom_widgets/osh_film_*`, the cockpit OpenShim shows with `[Display] IntroFilmCockpit` (Ctrl+\). How the game side works is in `Docs/INTRO_COCKPIT.md`.

The dash is measured from the game's own intro movie (12-54 s and 84-94 s). Everything is in film pixels (u right, v down, a 900 x 700 picture), pushed out from the pilot's eye through a 64 degree lens: eye = origin.

## Needs

- Windows with Git Bash, Python with numpy, scipy and Pillow, ffmpeg on PATH.
- Blender 5.2 (`BLENDER=path` if it is somewhere else).
- Your own copy of the game, for `intro.ogv`. No film picture is kept here, because the film belongs to the game.
- [BZ98RBlenderToolKit](https://github.com/GrizzlyOne95/BZ98RBlenderToolKit) and [Battlezone98_Modding_Toolbox](https://github.com/GrizzlyOne95/Battlezone98_Modding_Toolbox) beside this repository, or named in `BZ98R_BLENDER_TOOLKIT` and `BZ98_MODDING_TOOLBOX`. `pack.py` uses their mesh and texture writers.
- Substance 3D Painter (Steam) for the bake and paint steps. `sp.py launch` opens it with its remote port on.

## Build

Run everything from this folder, in this order. `blender` stands for Blender 5.2.

| Step | Command | Makes |
|---|---|---|
| Film pictures | `python extract_film.py [intro.ogv]` | `ref/` |
| Model | `blender -b --factory-startup -P dash.py`, and again with `-- hi` | `dash.blend`, `dash_hi.blend` |
| Screen lettering, readout still | `python glyphs.py`, `python live_still.py` | `tex/osh_film_glyphs.png`, `tex/live.png` |
| Atlas, part map | `blender -b dash.blend -P charts.py`, then `-P ids.py` | `out/atlas.json`, `out/ids.npy`, `sp/dash_*.fbx` |
| Drawn detail | `python masks.py` | `sp/m_*.png`, `sp/height.npy` |
| Painter | `bash dash.sh bake`, `bash dash.sh paint` | `sp/bake/`, `sp/ex/` (refuses to run over another project; closes its own) |
| Console foot | `python extend.py` | the console's bottom rows in `sp/`, copied from its hidden metal. Only for a Painter output older than the longer console; a fresh bake does not need it |
| Normals and gloss | `blender -b -P rd16.py`, `python nrm.py` | `tex/dash_n*.png` |
| Light, film colours, export, pack | `bash art.sh` | `game/osh_film_*`, `out/vs_a.png` and `vs_b.png` (film above, dash below) |

Then copy the mesh, textures, `.material` and `.program` from `game/` to `resources/ui/custom_widgets/`. The shader, `osh_film_dash.hlsl`, is written by hand and lives only there.

Colour rule (`paint.py`): final colour = the film's colour, smoothed, times the relief (the lit render over its own surroundings). So the film sets the light and the model adds the detail.

## Checks

- `python plates3.py`: the compass plates' circle, from the film.
- `python bakecheck.py`: does the Painter bake line up with the atlas. Good: median about 0.4 film pixels. `ball_pivot`, `bulkhead` and `knee` always read high.
- `blender -b dash.blend -P gauge.py`: does the ball or a ring show over the brow at any allowed turn. `-P shade.py -- OUT`: clay close-ups of the joins. Run both after any brow, ball or ledge edit.
- `blender -b dash.blend -P proof.py -- out.png 1 wide ultra`: the painted dash at 21:9.
- `bash live.sh LABEL FRAMES KEYS INISET [FIXTURE] [GAMEARGS]`: one background run of the GOG game with a scene from `game/film_*.lua`; sheet in `%TEMP%\bzr-hudplate\LABEL`. INISET is `IntroFilmCockpit=1`, with no `[Display]` in front. `ballpose.py` and `cmp.py` measure its frames.

`light.py`, `lightbank.py`, `solve.py`, `film.py` and `halo.py` are how the lamps and the ball's glow curve were first fitted to the film. A normal rebuild does not need them.

## Good to know

- The dish is 135 x 84 at (147, 554); the film's is 126 x 78. The same numbers are in `dash.py`, `masks.py`, `include/intro_cockpit_policy.h` (the radar mesh is cut to them) and the static in `osh_film_dash.hlsl`. Change them together.
- The bars' mesh carries the distance from their edge (`export.py`, u = film pixels / 8), and the shader fades the edge with it, so it stays smooth without anti-aliasing.
- A rebuild gives the shipped mesh, glow, normals and lettering byte for byte (from the same Painter output). The colour texture differs by 0.06 of 255 on average: the first averaged film picture (`ref/dash_median.png`) used a frame list that was not kept, and Blender's render noise changes a few pixels each time.
- Not in the film, invented: everything outside u 20..870, the console below v 660, the bulkhead, all backs, screws and panel seams.
