# Graphics quality presets

Issue #1478. Options > Video gains a **Quality Preset** row and a **Quality
Presets** page with four presets: Low, Medium, High and Ultra. A preset sets a
fixed table of the costly graphics rows in one save. Nothing is written until
the player confirms a preset.

Status: implemented and unit tested; live test partly done (checklist below).
The table values come from each row's own cost notes. They have **not** been
chosen from benchmark runs yet.

## What the player sees

- **Video > Quality Preset** shows `Low`, `Medium`, `High`, `Ultra` or
  `Custom`. It is `Custom` whenever the owned rows match none of the four
  columns below. Clicking the row opens the Quality Presets page; the row
  itself changes nothing.
- **Quality Presets page**: one row per preset. The value cell reads `Apply`,
  or `Active` when the owned rows already match that preset.
  - First click: the cell reads `Confirm?` and the status line says how many
    settings would change and how many of those need a restart.
  - Second click: every owned row that differs is written in one atomic save,
    live rows are re-applied, and the status line reports the count and how
    many wait for a restart.
  - Clicking any other row, or leaving the page, cancels a pending confirm.
  - Clicking an `Active` preset changes nothing and says so.
- Changing any owned row by hand afterwards is allowed; the Video row then
  reads `Custom` (or another preset, if the rows happen to match it).

There is no ini key for the preset. The state is worked out from the owned
rows each time a page is drawn, so a hand-edited `openshim.ini`, Reset to
Stock and a preset can never disagree about what is active.

## The table

Source of truth: `src/patches/bzr_options_quality_presets.inc`. A row is named
by its ini key and each value by the row's value label on the Options screen.

| Row (Options label) | Key | Low | Medium | High | Ultra | Applies |
|---|---|---|---|---|---|---|
| DX11 FXAA | `[DX11Enhanced] FXAA` | Off | On | On | On | restart |
| DX11 Local Lights | `[DX11Enhanced] EnhancedLightSelectionV2` | Off | On | On | On | restart |
| DX11 Refraction | `[DX11Enhanced] SpecialRefraction` | Off | Off | On | On | restart |
| DX11 SSAO | `[DX11Enhanced] ScreenSpaceAO` | Off | Off | On | On | live |
| DX11 HDR & Bloom | `[DX11Enhanced] HdrPipeline` | Off | Off | Off | On | live |
| DX11 Cinematic Look | `[DX11Enhanced] CinematicLook` | Off | Off | Off | On | live |
| Shadow Distance | `[Graphics] ShadowFarDistance` | Stock (128 m) | Full (256 m) | Full (256 m) | Full (256 m) | restart |
| HD Terrain Tiles | `[Terrain] TerrainHdEnabled` | Off | On | On | On | restart |
| Ice Depth | `[Terrain] TerrainIceParallax` | Off | Off | On | On | restart |
| Terrain Cavity Shading | `[Terrain] TerrainPaintCavity` | Off | Off | On | On | restart |
| Terrain Self-Shadow | `[Terrain] TerrainPaintSelfShadow` | Off | Off | Off | On | restart |
| Hull Scorch | `[LocalDamage] HullScorch` | Off | On | On | On | live |
| Destruction Chunks | `[General] FractureOnePiece` (+ `ChunkMeshes`, `FracturePerPart`) | Stock | Whole Hull | Whole Hull | Per Part | restart |
| Shell Casings | `[General] ShellCasings` | Off | Off | On | On | restart |
| Skip Non-Glowing Bloom | `[Fixes] SkipNonEmissiveGlow` | On | Off | Off | Off | restart |
| Distant Animation LOD | `[Fixes] AnimationRateLod` | On | On | Off | Off | restart |
| Half-Rate Far Shadows | `[Fixes] HalfRateFarShadows` | On | On | Off | Off | restart |
| Skip Debris Shadows | `[Fixes] SkipDebrisShadows` | On | On | Off | Off | restart |
| Fog Culling | `[Fixes] FogDistanceCull` | On | On | Off | Off | restart |
| Scrap Shadows | `[Fixes] ScrapShadowDistance` | Past 50 m | Past 100 m | Past 150 m | Off | restart |
| Scrap Glow | `[Fixes] ScrapGlow` | Off | On | On | On | restart |

The rows under `[Fixes]` are draw-saving switches, so `On` is the cheaper
state for all of them except Scrap Glow.

Most of the `[DX11Enhanced]`, `[Terrain]` and `[LocalDamage]` rows only show
on DirectX 11 with the Enhanced render profile. A preset still saves them on
other renderers, as Reset to Stock does, so the choice is in place when the
player switches. On those renderers the presets still differ in the
`[General]`, `[Graphics]` and `[Fixes]` rows (a unit test holds this).

### Left out on purpose

A preset never writes these. Each is a call the player should make alone:

- **Renderer** and **Render Profile**: a preset does not switch DX9/DX11 or
  the Retro/Redux/Enhanced look. Ultra on the Redux profile therefore changes
  less than Ultra on Enhanced.
- **Terrain Tessellation** and every other Experimental row: a one-click
  preset should not turn on something still marked experimental.
- **Scrap Draw Distance**: it hides far scrap, which changes what the player
  can see of the battlefield, not only how it looks.
- **Person Gibs** and **Person Gore**: content taste, not cost.
- **Mesh-Accurate Impacts**: single player on GOG only.
- **Live Terrain Paint**: costs load time, not frame rate.
- Strength sliders (SSAO Strength, Look Strength, HDR Bloom and so on), Field
  of View, the monitor and resolution rows, headlights, flashes, Paint and
  faction effects.
- Thread Scheduling, Effect Batching, Effect Sort and Craft Culling: these
  cost nothing in picture quality, so no preset has a reason to turn them off.

### Adding a row

Add one line to `kShimQualityPresetRows`. `options_quality_preset_tests`
checks that the key is one registry row, that each of the four labels is one
of its value labels, that the row is not on the Experimental page, and that
the four presets still differ. New Video rows from other work (VSync, frame
limit and so on) join the presets this way once they exist; until then a
preset leaves them alone. A resolution scale row is not among them: it is not
planned (issue #1481, closed as not planned).

## Code

- `src/patches/bzr_options_quality_presets.inc`: the table and the pure
  helpers (`ReadShimQualityPresetState`, `DiffShimQualityPreset`,
  `DetectShimQualityPreset`).
- `src/patches/bzr_options_registry.inc`: the `Quality Preset` state row and
  the four `... Preset` action rows (no ini key, like Reset to Stock).
- `src/patches/bzr_options_categories.inc`: the `Quality` page and the Video
  row.
- `src/patches/bzr_options_ui.cpp`: state display, two-click confirm and
  `ApplyShimQualityPreset` (one lossless atomic save, as Reset to Stock).
- `tests/options_quality_preset_tests.cpp`: the checks above.

No hook, address or engine patch is involved; this is options-screen code and
`openshim.ini` writes only.

## Live checklist

Run 2026-12-16 (GOG, DX11, 1600x900, background): steps 1, 3-7, 9-11 and 13-15 pass (14 on DX9).
Open: 2, 8, 12.

Back up `openshim.ini` first. Run on DX11 with the Enhanced profile unless a
step says otherwise.

1. Options > OpenShim Options > Video. A **Quality Preset** row is first on
   the page and the page still shows every other Video row (16 rows, nothing
   cut off). On a fresh ini the row reads `Custom`.
2. Point at the row: the description reads cleanly in the info box.
3. Click the row. The **QUALITY PRESETS** page opens with four rows, each
   reading `Apply`. `openshim.ini` is unchanged so far (compare with the
   backup).
4. Click **High Preset** once. The cell reads `Confirm?` and the status line
   gives a "Settings that change" count and a "Need a restart" count.
   `openshim.ini` is still unchanged.
5. Click **Low Preset** instead. High goes back to `Apply`, Low reads
   `Confirm?`. Press Back, reopen the page: nothing is armed.
6. Click **High Preset** twice. The status line reads "High Preset applied."
   with the counts, the cell reads `Active`, and the other three read `Apply`.
7. Diff `openshim.ini` against the backup: only keys from the table changed,
   they hold the High column, comments and every other key are untouched, and
   the three Destruction Chunks keys were written together.
8. Without restarting, start a mission: SSAO is visible and hull hits leave
   scorch marks (the live rows). After a restart, FXAA, refraction and shell
   casings are on as well.
9. Back on Video, the Quality Preset row reads `High`. Open Screen FX and turn
   DX11 SSAO off: the Video row now reads `Custom`, and on the presets page no
   row reads `Active`.
10. Click **High Preset** twice again: the status line reports 1 setting
    changed and no restart.
11. Click **High Preset** once more while it is `Active`: the status line says
    it is already active and nothing is written.
12. Apply **Ultra**, restart, fly a busy mission; then **Low**, restart, same
    mission. Note the frame rates (Run Benchmark gives a number). This is the
    data the table still lacks: say which rows feel wrong for their level.
13. Apply **Low**, then use System > Reset to Stock (two clicks). The Video
    row reads `Custom` afterwards and no preset reads `Active`.
14. Switch the renderer to DX9, restart, open the presets page: it opens, a
    preset can still be applied, and the unavailable DX11 rows keep showing
    "Unavailable" on their own pages.
15. Change the game language (for example German): the new rows show English
    text, not blanks, until translations arrive.
    Passed 2026-12-16 in German for the Video page rows.

UNVERIFIED until this checklist is run: everything on screen (row placement,
text fit, the `Confirm?`/`Active` cells, the Back path refreshing the Video
row), and whether each level's cost matches its name.
