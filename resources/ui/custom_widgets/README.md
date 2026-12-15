# OpenShim options-page tile kit

Four flat tiles that the injected Settings and Keybind pages
(`src/patches/bzr_options_ui.cpp`) apply to widgets they create at runtime.
This is **not** a replacement screen background.

Regenerate with `python mkui.py`. `scripts/Deploy-OpenShim.ps1` copies every
shipped file in this folder (the `*.png` files and `odyssey.ogv`) into the game's
`openshim/ui/` and hash-verifies them, so a clean install cannot fall back to
missing-texture panels. OpenShim registers `openshim/ui` with Ogre at startup,
so the engine finds these files by bare name. Older releases put them in
`BZ_ASSETS_CORE/common/ui/CustomWidgets/`; deploy, the installers and the asset
sync remove OpenShim's copies from there and leave the game's and the
player's files alone.

| Asset | Colour | Used by |
|---|---|---|
| `uiline.png` | `(0,127,0)` | the four border bars of a panel outline |
| `uiplate.png` | `(0,43,0)` | the row label field |
| `uibtn.png` | `(0,84,0)` | value buttons and toolbar buttons, idle |
| `uibtnhv.png` | `(0,127,0)` | the same buttons, hovered or pressed |

## Why they are flat

The engine stretches a widget texture to the widget rect. Any border or motif
baked into the art is distorted by that stretch, in proportion to how far the
rect's aspect is from the source's. The stock `mpcron.png` plate is 578x68 with
a diagonal highlight down its left edge; drawn into a 210x36 value button that
highlight lands squashed underneath the value text, which is what made the row
values look crowded. A flat fill cannot distort.

So the tiles carry no border and no corner treatment. Separation comes from
tonal value -- the label field is darker than the button next to it -- and from
the gaps in `BuildUiOptionsPageLayout`. Panel frames are drawn as four separate
1-colour bars rather than as a stretched frame texture, for the same reason.

Every colour above is sampled from the shipped Redux UI art (`common/ui`:
`newon.png`, `mp1on.png`, `mpcron.png`, `mpcrclk.png`, and
`Options/keyOptions_center.png`), so the pages stay inside the stock palette
without copying stock pixels.

## Two things that cost a test cycle

**Sample what you crop.** The first version of this kit was eleven crops of the
stock border art. They loaded and drew correctly and were still invisible: the
crops came from the dark side of the source, so `uibg.png` peaked at RGB 3 and
the border tiles at 45, against a black backdrop. Check the pixels you shipped,
not just that the file loaded.

**Frames go on the control parent, not on an overlay.** Overlay views take a
different coordinate path on this screen. The full-bleed backdrop, the stock
frame and the two masks are overlays parented to `screen`, and they work --
but they are all full-width, where a wrong coordinate space is invisible. The
panel frames were overlays too, and a 2026-08-30 capture had all eleven of
their textures load and then rasterize nothing: the panel edges sampled pure
`(0,0,0)`. They are now built from the same button-backed plate the row
backdrops use, parented to `Middle_Overlay`, which lands exactly on its layout
rect. `CreateInputBindingUiPageDecor` logs `pieces=created/requested` so an
empty frame can be told apart from one the renderer dropped.

## Input safety

Decoration stays passive and stays out from under the controls. Panels are
outlines -- four bars, no fill -- so nothing decorative covers a rect that has
to take a click, and they are created before every label and button on the page
so they sit behind them. Do not add a filled panel over the row grid.

## Screen panels

`osh_*_center.png` are the painted 1440x1080 centre panels of OpenShim's own
shell screens (see the shell screens section of `Docs/NATIVE_UI_FRAMEWORK.md`).
Unlike the tiles they are shown at exactly their own size, so they can carry
frames and boxes. Regenerate with `python mkscreens.py`; the box rectangles in
it are the layout contract with each screen's code.

| File | Used by |
|---|---|
| `osh_career_center.png` | Career screen |
| `osh_prelobby_center.png` | Multiplayer pre-lobby screen |
| `osh_lan_center.png` | LAN (no sign-in) / local host tools screen |
| `osh_bans_center.png` | Banned Players screen |
| `osh_database_center.png` | Database screen |
| `osh_skirmish_center.png` | Skirmish screen |
| `osh_campaign_reset_center.png` | Campaign Reset Progress confirmation screen |
| `osh_options_center.png` | stock Options screen, five-slot column |
| `osh_hub_center.png` | OpenShim Options hub |
| `osh_category_center.png` | every OpenShim Options category screen |
| `osh_preview_white.png` | 2x2 white source for owned, tinted live reticle-preview quads |
| `osh_reticle_center.png` | twelve reticle/feedback controls and a dedicated preview card |
| `osh_tile_hv.png`, `osh_tile_ck.png` | hub tiles, hover / pressed (300x100) |
| `osh_value_hv.png`, `osh_value_ck.png` | category value cells, hover / pressed (196x42) |
| `osh_keys_center.png` | key-binding editor on the stock Input screen |
| `osh_key_hv.png`, `osh_key_ck.png` | key-binding cells, hover / pressed (196x30) |
| `osh_tool_hv.png`, `osh_tool_ck.png` | key-binding toolbar, hover / pressed (150x40, stretched to each width) |

The buttons have no idle texture: at rest they show the slot painted into the
panel, as the stock option buttons do.

`osh_menu_theme_center.png` provides the five-slider Menu Colors page. Its
layout contract is `MENU_THEME_LAYOUT` in `mkscreens.py` and
`src/patches/menu_theme.cpp`; deploy/install/uninstall include the panel.
