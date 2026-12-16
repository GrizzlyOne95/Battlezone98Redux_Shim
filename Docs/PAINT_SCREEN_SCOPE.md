# Scope: ship customization screen

Asked for 2026-12-16. Status: scoped, waiting for approval. Extends Player Paint
(`Docs/SP_PLAYER_PAINT.md`, item 17 in `Docs/APPROVED_DESIGNS.md`).

## What the player gets

A **Customize Ship** screen opened from OpenShim Options, built like the Database
screen:

- left: ship list, with a tab per side
- middle: large spinning 3D model showing the finish as it will look in game
- right: **Finish** (Stock, Solid, then patterns), **Color**, **Apply to** (all
  ships, or only this one)

Choices save at once and also apply in a running mission. The current Paint row
becomes the button that opens the screen; saved Red, Blue and Gold keep working.

First set: Stock, 8 solid colors, and one camo shape (the green digital camo from
Campaign Reimagined) in green, desert, arctic, urban and night colors. More shapes
are then one texture and one table row each.

## Covers everything the player can occupy

User requirement, 2026-12-16: the finish applies to any craft the player can
occupy, and to the player's pilot on foot. Checked against every stock ODF:

| Group | Hull masks today | To do |
|---|---|---|
| Fighters, tanks, bombers, walkers, scavengers, tugs, APCs, minelayers, howitzers, turrets, constructors, factories, armories, recyclers | All four sides have one | Live check one of each class |
| Cloaked, special and odd craft: `avsav`, `hvsav` (Furies), `hvsat`, `nvghst` | Missing | Make 4 masks; the ghost may be better left stock |
| Pilots on foot: `aspilo`, `bspilo`, `cspilo`, `sspilo`, heavy `bsheav` | Missing | Make 5 masks by hand (suit only, not visor, skin or gear); the painter must also accept a person, and skinned meshes |
| Pilot's first-person arms | Missing | Same suit paint, so the sleeves match. Check the meshes first |
| Gun towers: `abtowe`, `abtowe02`, `abtowe03`, `abtowe2`, `bbtowe`, `cbtowe`, `sbtowe`, `cblasr` | Missing | Check in game whether the player can enter one; masks only if so |

- The ship list in the screen gets a **Pilot** entry per side.
- The finish follows the player: leaving a ship paints the pilot, boarding paints
  the new craft, and the left craft returns to stock.
- Mod craft have no mask. The mask script can make one from the mod's texture, but
  OpenShim cannot ship those for mods; a mod can ship its own (folder support,
  step 4).

## What already exists

| Piece | State |
|---|---|
| Painting only the player's ship, and undoing it on ship change or mission end | Works, live tested in three colors |
| Hull masks (which texels are paint) | 70 stock hulls ship with OpenShim |
| Spinning 3D preview | `vehicle_preview.cpp`, used by Database and Skirmish |
| Full screen with tabs, list, paging | `database_screen.cpp` |
| Camo image | CR `Tools/Assets/cr_team_camo.png` |

## What is new

1. **Pattern texture in the shader.** The masks only say where paint goes. Add one
   tiling pattern texture next to `teamMap` in the `OSE_BaseIBLHigh*` programs. One
   pattern then fits every hull, instead of a set of 70 textures per pattern.
   Colors are a four-color palette per pattern, so recolors need no new texture.
2. **Paint in the preview.** The painter only knows the player's ship. Split "paint
   this entity" from "find the player's ship" and call it for the preview model.
3. **The screen**, plus ini keys for finish, color and per-ship overrides.

## Limits

- Shows only on DX11 Enhanced at high quality, as Paint does today. On other
  settings the screen says so and shows the stock model.
- Only models with a mask. Mod units and buildings stay stock.
- Campaign Reimagined's own ship materials use CR's shader wrappers. Solid colors
  work there now; patterns need a small matching CR change.
- Online only you see your paint. Showing it to others needs network messages:
  separate piece of work, not included.
- Co-op maps keep the map's team paint.

## Risks, checked first

- The preview renders with its own `-noshadow` scheme. The masks are in that pass,
  but nobody has painted a preview model yet. If it fails, the screen loses its point.
- Pattern scale follows the hull's texture layout, so camo blobs may differ in size
  between panels. Check on five hulls and one pilot before drawing the screen.

## Order of work

1. Prototype: camo on the player's ship, on a pilot and on one preview model. Screenshots to
   the user. Stop here if either looks wrong.
2. The missing masks above, then the screen, saving and per-ship choice.
3. CR pattern support.
4. Later, if wanted: patterns from a folder (community skins), paint seen by others.
