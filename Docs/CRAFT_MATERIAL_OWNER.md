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
| `li.<lights>` | craft lights |
| `pp.<part id>` | the part has values of its own |

`off` is the neutral copy (every layer written off), used when the look is empty and the root is gone.

## Code

| File | Role |
| --- | --- |
| `include/craft_material_owner_policy.h` | The rule above: `Look`, `StateKey`, `Part`, `Observe`, `TargetFor`, `Reconcile`. No Ogre or engine access |
| `tests/craft_material_owner_policy_tests.cpp` | Host test (Linux CTest `craft_material_owner_policy_tests`) |
| `include/craft_material_owner.h`, `src/patches/craft_material_owner.cpp` | The native owner: crafts by handle, parts by SubEntity, the copies, the paint layer writer, the hand-over to GPU skinning |
| `src/patches/sp_player_paint.cpp` | Decides which craft shows which paint and tells the owner (`CraftMaterials::SetPaint`) |
| `src/patches/gpu_skinning.cpp` | Owns the vertex stage. `GpuSkinningHoldsPart` answers whether it has a part's material; the owner's copy is handed over through `OpenShimAdoptSurfaceVariant` |

The owner has no lifecycle of its own yet. Player paint is its only client and drives it from its frame listener (render thread), inside its SEH and C++ guards.

## What goes through the owner today

| System | State |
| --- | --- |
| Player paint (single player, network games, co-op `OpenShimSetCraftPaint`) | Through the owner |
| GPU skinning | Asked through `GpuSkinningHoldsPart`; the owner no longer reads the `OpenShim/GpuSkin/` name |
| Co-op team colours (CR `CRTeamSkins.lua`) | Not yet: CR still assigns its own copies |
| Damage, dust, snow (CR `CRSurfaceEffects.lua`) | Not yet |
| Craft lights (CR `RuntimeEnhancements.lua`) | Not yet; the OpenShim graphics option is not built |

Until Campaign Reimagined sets state through the owner, a root can be one of its copies. `SpPlayerPaint::SourceKey` still strips those names to find the stock material for the paint mask; that lookup is the one place left in OpenShim that reads another system's names (`StockKey` in `craft_material_owner.cpp`). Remove it when CR has moved.

Not covered: a copy another system made of one of the owner's materials under a name of its own keeps what was written on it. That cannot happen once that system sets state instead of copying.

## Left to do

1. SDK calls (and EXU wrappers) to set team colour, lights and a part's own values on a craft. Native writers for those layers.
2. Campaign Reimagined: `CRTeamSkins`, `CRSurfaceEffects` and `RuntimeEnhancements` set state instead of assigning materials. Keep working against an OpenShim without the calls.
3. Craft lights as an OpenShim graphics option, off by default, display only. Check in multiplayer that an empty or occupied glow shows nothing a player could not already see.
4. Measure per-part copies against per-object shader constants in `lcbench`.
5. Give the owner its own frame listener and lifecycle once it has a second client.

## Verification

- Host test: every order of paint, team colour, damage, dust and leaving the craft, with GPU skinning taking the part and an older system remembering and putting back a material at every possible moment; 200 random walks over all events. The part must draw the look of the state after every step, on the art and vertex stage last put under it.
- Live: the checklist in `Docs/SP_PLAYER_PAINT.md` (paint must behave as in 1.0.0.96), with and without Campaign Reimagined.
- Frame time: `lcbench` and `lcbench_paintparade` against 1.0.0.96.
