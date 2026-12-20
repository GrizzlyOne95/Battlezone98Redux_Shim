# Single-player player paint

Design: item 17 in `Docs/APPROVED_DESIGNS.md`. OpenShim paints the ship itself; no mod, EXU or Lua is needed.

## What it does

- Options > Video > Effects > **Paint** opens the Customize Ship screen: pick a ship or pilot, a finish (solid or a camo pattern) and a colour. Choices save and apply at once.
- "All Ships" stores `[SinglePlayer] PlayerPaint` in `openshim.ini`. "This Ship Only" stores `[SinglePlayerPaintOverrides] <hull> = <paint>`, which wins over it; picking "All Ships" for that ship drops its own paint. Options > Reset to Stock clears both.
- The 3D preview shows only outside a mission, because it resets the game's one scene manager. The Black Dogs pilot and heavy pilot share one paint.
- Patterns need a `teamPatternMap` unit in the material. A material without one (Campaign Reimagined before its PR 782) stays stock with a pattern; solid colours still work.
- Only the local player's own ship is painted. AI and other units keep stock paint.
- When the player leaves a ship (hop out, switch craft), that ship gets its stock paint back and the new ship is painted.
- Also runs in network games (only this player sees it), except on co-op maps (map INI `customtags` naming `coop` or `co-op`): there the mission script decides, see "Co-op". A network map whose INI cannot be read also keeps paint off.
- Visible only on DX11 Enhanced at the `en-high*` quality. Lower quality levels keep stock paint, because only the en-high programs read the mask.

| Row choice | Ini value | teamPaint (sRGB r, g, b, on) |
| --- | --- | --- |
| Stock (default) | `stock` | none |
| Red | `t2` | 0.80, 0.18, 0.12, 2.0 |
| Blue | `t3` | 0.20, 0.38, 0.85, 2.0 |
| Gold | `t4` | 0.90, 0.68, 0.12, 2.0 |

The tints are CR's co-op guest tints (`Scripts/CRTeamSkins.lua`). A missing or unknown value (including the old `host`) reads as `stock`. The variants are a data table, `SpPlayerPaint::kVariants` in `include/sp_player_paint_policy.h`: a new solid tint is one row there plus one Options value. Camo patterns are separate tiling textures, each with four palette colours (`teamPal0`-`teamPal3`).

## Co-op

In a co-op map OpenShim paints nothing on its own. The mission script shares the choices, so every player sees the same:

- `OpenShimGetLocalCraftPaint(DWORD* handle, char* paint, DWORD size)` (EXU `GetLocalCraftPaint`): the craft the local player is in and the paint they chose for it (per-ship choice first, then "All Ships"), `stock` when none.
- `OpenShimSetCraftPaint(DWORD handle, const char* paint)` (EXU `SetCraftPaint`): show that paint on a craft on this PC. Null or `stock` gives the craft its material back. FALSE outside a co-op map, when paint is not available, or for an unknown paint.

Campaign Reimagined's rule (`Scripts/CRTeamSkins.lua`): a player's own paint shows on the craft they are in; a player on stock shows the team colour (the host, camo). Their AI units always show the team colour. Both calls are display only.

Materials only Campaign Reimagined has (its `bvmru`, nacelle jets) take the mask from CR's own `<material>_tm` twin.

## How it works

Shader (`openshim_enhanced_base-sm4.hlsl`):
- `TEAM_PAINT_ENABLED` no longer needs `ACT_MAP_ENABLED`. Without actMap, `teamMap` takes the register right after `brdfLut` (t10 PSSM, t8 shadow receiver, t7 plain). With actMap (CR's wrappers define both), the registers are unchanged (t11/t9/t8).
- `OSE_TEAM_MASK_R` reads the paint weight from `.r` instead of `.a`. The paint is skipped unless `teamPaint.a > 1.5`.
- The `OSE_BaseIBLHigh*_fragmentHLSL4` programs define both and declare `teamPaint` (default 0, so off).

Import: `scripts/generate_stock_enhanced_base.py` adds a `teamMap` unit after `brdfLut` in each `OSE_BaseIBLHigh*` pass of `openshim_stock_bzbase.import`. It is bound to `openshim_team_off.dds` (4x4 uncompressed A8R8G8B8, zero: the uncompressed form loads on D3D9 too, where D3DX refuses BC4; Enhanced resources version 7), which is a required Enhanced resource. Regenerate from CR commit `bc1487ac` Materials; later CR materials use `CR_ShimOrStock_*` programs the generator does not map yet.

Native (render thread, frame start). `src/patches/sp_player_paint.cpp` decides which craft shows which paint; the craft material owner (`src/patches/craft_material_owner.cpp`, `Docs/CRAFT_MATERIAL_OWNER.md`) makes and assigns the materials:
1. At the first world render of a mission: read the setting, then gate on net game, DX11 Enhanced and the Ogre exports. Each outcome writes one `[PAINT]` line, only when it changes.
2. Every frame: the paint for the player's craft goes to the owner (`CraftMaterials::SetPaint`). When the player is in another craft, or picks stock, the paint is taken off the last one and the owner gives it its own materials back (when it is still in the scene).
3. For each SubEntity whose stock material has a mask, the owner makes `<material>@ospaint_<variant>` once: a copy in which every en-high pass with a `teamMap` unit and a `teamPaint` constant binds the mask and sets `teamPaint`. It assigns the copy to that SubEntity only. The owner works from what the part shows now and the paint that is set; it does not put a remembered material back.
   - Campaign Reimagined re-skins a craft when its pilot state changes (boarding, hopping out) as `campaignReimagined_rt_<material>_<profile>_<occupied|empty>`. The paint then goes on a copy of that material, and the mask lookup strips the name back to the stock material, so a ship you board later is painted too. The painted copy does not follow CR's emissive pulse.
   - A pass that also binds `actMap` runs a CR program, which reads alpha. It gets CR's own crteam mask, taken from CR's `<material>_tm` twin. Without CR's twin, that pass is skipped.
   - GPU skinning: when GPU skinning has the part (`GpuSkinningHoldsPart`), the copy is made from its skinned material, keeps its vertex programs, and is handed to `OpenShimAdoptSurfaceVariant`. If GPU skinning refuses, the SubEntity is put back and stays stock. If something replaces the paint on a part more than 3 times, that part is left as it is on that craft (`[PAINT] <material>: paint kept being reverted; left as is on this craft`) instead of flickering.
4. At mission end, every painted craft gets its materials back and every copy is removed from the MaterialManager. At world teardown the copies are removed. A load or restart starts clean.

Each material that cannot be painted is logged once per mission, with the reason: no mask, no en-high technique, no teamMap pass, no teamPaint constant, CR program without CR mask, or clone failed. The frame also logs the active material scheme when it changes, so en-medium shows up in the log.

Faults: SEH and C++ exceptions are caught per frame. A fault restores the ship, removes the clones and turns the feature off for the session. There is no engine patch and no `patches.json` row.

## Mask pipeline

`scripts/build_sp_paint_masks.py --game-dir "<Redux>" --cr-dir "<Campaign-Reimagined>" [--check]`:
- reads CR's `Materials/CR_TeamSkins.material` (115 `<material>_tm` twins) and keeps the 71 whose `<material>` is a stock Redux material with the same DiffuseMap. The 44 CR-only twins (`*_nacjet`, `*_hpmount`, `avsav00`, `avsav14`) are skipped.
- converts each used `crteam_<stem>_d.dds` (512x512 DXT5, full mips, weight in alpha) to `resources/renderer/enhanced/openshim_paint_<stem>.dds`, BC4 (FourCC `ATI1`), full mips. A DXT5 alpha block is bit-identical to a BC4 block, so the conversion is lossless (checked: the decoded BC4 matches CR's alpha exactly).
- writes `openshim_team_off.dds` (4x4 uncompressed A8R8G8B8, all zero: the import binds it on every backend, and D3D9 under Wine/Proton cannot load BC4 through D3DX) and `include/sp_player_paint_masks.inc` (material to mask table).

Output: 71 materials, 70 masks (one is shared), about 11.7 MB with the off texture. DXT5 would be about twice that. The masks are flat in `openshim/renderer/enhanced` because the deploy copy is not recursive.

## Verification

Host test `sp_player_paint_policy_tests` covers the variant table, the mask table and clone naming. Host test `craft_material_owner_policy_tests` covers which material a part shows for which state, in any order of changes. The shader compile CI step compiles the new `OSE_BaseIBLHigh*` variants. Points 1, 3 and 8 passed live on 2026-12-16 without CR; see `Docs/LIVE_TEST_LOG.md`.

Live checklist (CR off and on, DX11 Enhanced, en-high):
1. Each tint (Red, Blue, Gold) shows on the player's ship. `[PAINT] <material> -> <material>@ospaint_<key>` lines appear in the log.
2. Hop into another ship: the new ship is painted and the old one goes back to stock (`[PAINT] restored ...`).
3. AI ships of the same type stay stock.
4. Switch quality to en-medium: the ship shows stock paint and the log names the scheme.
5. Network game: in deathmatch or strategy your own ship shows the chosen paint and does not flicker; in a co-op map (CR co-op) your own paint shows on your ship on every PC, and a player on stock shows CR's team paint.
6. Reload the mission and restart it twice: `[PAINT] removed N clone material(s)` each time, with no growth in the clone count and no stale paint.
7. Change the row to Stock mid-mission: the ship goes back to stock at once.
8. BC4 loads on D3D11: a painted ship, not a blank or fully painted hull. A load failure shows up in Ogre.log for `openshim_paint_*.dds`.
9. Walker with GPU skinning on: the walker is painted, or stays stock with one `[PAINT]` line. It must never flicker between the two.
