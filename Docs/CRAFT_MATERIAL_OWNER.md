# Craft material owner

Issue #1592. One owner in OpenShim for the material a craft part shows on top of its own.

## Why

Five systems used to replace the material on the same craft part, each with its own copy and its own memory of what was there before: player paint and GPU skinning in OpenShim; team colours, damage/dust/snow and craft lights in Campaign Reimagined. Each put back the material it remembered, so letting go in another order than they started brought an old look back. They avoided each other by recognising each other's material names.

## Rule

The owner holds a small state per craft part (the look) and the name of the material under it (the root). The material the part shows is a function of those two only:

| Look | Material |
| --- | --- |
| empty | the root itself |
| anything else | `<root>@ospaint_<state key>`: a copy of a material with the part's vertex stage, with every layer of the look written on it, set or not |

Changing a look means changing the state and asking again. Nothing puts a remembered material back.

- Root: the last material seen on the part that the owner did not make. The game, GPU skinning or a mod can change it; the look then goes on top of the new one.
- A copy of one of the owner's under another name (GPU skinning's skinned twin keeps the name it copied) gives the root `<its name without the tag>` and is the material to copy from, so the vertex stage never changes under the part.
- An older material of the owner's that something put back is ignored: the state decides again.
- Parts with the same root and look share one material. A part with values of its own (damage, dust, snow) gets its own copy, `...~pp.<part id>`; the numbers are written on it in place.

State key, segments in this order, joined by `~`:

| Segment | Meaning |
| --- | --- |
| `<paint>` | the pilot's own paint (a `SpPlayerPaint` variant key). A paint-only look keeps the 1.0.0.96 name `<root>@ospaint_<paint>` |
| `tm.<team>` | team colour, only when no own paint hides it |
| `li.<lights>` | craft lights. `li.empty`: nobody in the craft, running lights off |
| `pp.<part id>` | the part has values of its own |

`off` is the neutral copy (every layer written off), used when the look is empty and the root is gone.

## Code

| File | Role |
| --- | --- |
| `include/craft_material_owner_policy.h` | The rule above: `Look`, `StateKey`, `Part`, `Observe`, `TargetFor`, `Reconcile`. No Ogre or engine access |
| `tests/craft_material_owner_policy_tests.cpp` | Host test (Linux CTest `craft_material_owner_policy_tests`) |
| `include/craft_material_owner.h`, `src/patches/craft_material_owner.cpp` | The native owner: crafts by handle, parts by SubEntity, the copies, the paint layer writer, the hand-over to GPU skinning |
| `src/patches/sp_player_paint.cpp` | Decides which craft shows which paint and tells the owner (`CraftMaterials::SetPaint`). Also the owner's frame driver for now |
| `include/craft_lights_policy.h`, `src/patches/craft_lights.cpp` | `[Graphics] CraftLights`: decides which craft are empty and tells the owner (`CraftMaterials::SetLightsOff`). Host test `craft_lights_policy_tests` |
| `src/patches/gpu_skinning.cpp` | Owns the vertex stage. `GpuSkinningHoldsPart` answers whether it has a part's material; the owner's copy is handed over through `OpenShimAdoptSurfaceVariant` |

The owner has no lifecycle of its own yet. Player paint's frame listener drives it and both clients (render thread), inside its SEH and C++ guards. A painted craft is looked at every frame; a craft that only has its lights off is looked at when its state changes and every fourth frame.

## Layers

Every layer of a look is written on a fresh copy. A copy made from one of the owner's own materials (GPU skinning's twin of an earlier look) also gets the layers that are not set written off, since it carries what the earlier look wrote.

| Layer | Set | Off |
| --- | --- | --- |
| Paint | mask on the `teamMap` unit and `teamPaint` (and the pattern) on the en-high passes | `teamPaint` alpha 0, pattern unit back to `openshim_team_off.dds` |
| Lights `empty` | `black.png` on the `emissiveMap` unit of every en-* and glow pass | each unit takes the texture the same pass of the root has (the stock material's when the root is gone) |

A layer a material cannot take is left out for that part: no paint mask, or no `emissiveMap` unit on an en-* or glow pass.

## Craft lights

`[Graphics] CraftLights`, default 0, read at mission start. A craft with nobody in it shows its running lights off; a piloted craft and the player's own keep their material. Display only. Works without Campaign Reimagined.

- Empty is decided by what stock `Tug::GetCommand` decides by: class category 1 or 6, not a person, and no AI process at object +0xFC. The class is read from object +0xF8; nothing is called through a game object, and 32 read faults in a session turn the option off and give the lights back. The arena is walked every 15 frames; a craft has to be empty on two walks in a row to go dark, and gets its lights back at the next walk once it is piloted. The player's own craft gets them back the frame the player is in it.
- DX11 Enhanced only, every en-* quality: the lights are the emissive map of the en-* passes and of the glow pass. Stock, Retro and DX9 are left alone. A part whose material has no emissive map other than black keeps its material: no copy is made for it.
- Single player only. In a network game nothing is shown: it is not checked yet that a dark craft tells a player nothing they could not already see.
- Not built: the team glow tint, the emissive pulse, producers that light up when deployed, and an Options menu row. Campaign Reimagined still does its own craft lights (Pilot Visuals); with CR loaded, leave the option at 0 until CR hands that over.

Live steps (DX11 Enhanced, single player, `CraftLights = 1`, without Campaign Reimagined):
1. A mission with empty craft (hop out of your own): the empty craft's lights go dark within about half a second; `[LIGHTS] <material> -> <material>@ospaint_li.empty` appears once per material that has lights. No `[PAINT]` line appears while no paint is set.
2. Get back in: the lights are back at once. Let an AI pilot board an empty craft: its lights come back within about half a second.
3. Piloted AI craft, buildings and pilots on foot never go dark.
4. With a paint set: your ship is painted and lit; the ship you left is unpainted and dark; back in, it is painted and lit.
5. An empty walker with GPU skinning on goes dark and comes back without flicker or an `[GPUSKIN]` reject line.
6. Reload and restart twice: `[PAINT] removed N clone material(s)` each time, no growth.
7. A network game with the option on: no `[LIGHTS]` material line, nothing dark.
8. `lcbench` frame time with the option on and off.

## What goes through the owner today

| System | State |
| --- | --- |
| Player paint (single player, network games, co-op `OpenShimSetCraftPaint`) | Through the owner |
| GPU skinning | Asked through `GpuSkinningHoldsPart`; the owner no longer reads the `OpenShim/GpuSkin/` name |
| Co-op team colours (CR `CRTeamSkins.lua`) | Not yet: CR still assigns its own copies |
| Damage, dust, snow (CR `CRSurfaceEffects.lua`) | Not yet |
| Craft lights, empty craft (`[Graphics] CraftLights`) | Through the owner, OpenShim's own option |
| Craft lights in CR (`RuntimeEnhancements.lua`: empty and occupied, team glow, pulse) | Not yet: CR still assigns its own copies |

Until Campaign Reimagined sets state through the owner, a root can be one of its copies. `SpPlayerPaint::SourceKey` still strips those names to find the stock material for the paint mask; that lookup is the one place left in OpenShim that reads another system's names (`StockKey` in `craft_material_owner.cpp`). Remove it when CR has moved.

Not covered: a copy another system made of one of the owner's materials under a name of its own keeps what was written on it. That cannot happen once that system sets state instead of copying.

## Left to do

1. SDK calls (and EXU wrappers) to set team colour, lights and a part's own values on a craft. Native writers for those layers.
2. Campaign Reimagined: `CRTeamSkins`, `CRSurfaceEffects` and `RuntimeEnhancements` set state instead of assigning materials. Keep working against an OpenShim without the calls.
3. Craft lights: the team glow, the emissive pulse and deployed producers; an Options menu row; CR's PDA toggle as a front end. Check in multiplayer that an empty or occupied glow shows nothing a player could not already see, then lift the single-player gate or keep it.
4. Measure per-part copies against per-object shader constants in `lcbench`.
5. Give the owner its own frame listener and lifecycle; with craft lights it has a second client, still driven from `sp_player_paint.cpp`.

## Verification

- Host test: every order of paint, team colour, damage, dust and leaving the craft, with GPU skinning taking the part and an older system remembering and putting back a material at every possible moment; 200 random walks over all events. The part must draw the look of the state after every step, on the art and vertex stage last put under it.
- Live: the checklist in `Docs/SP_PLAYER_PAINT.md` (paint must behave as in 1.0.0.96), with and without Campaign Reimagined.
- Frame time: `lcbench` and `lcbench_paintparade` against 1.0.0.96.
