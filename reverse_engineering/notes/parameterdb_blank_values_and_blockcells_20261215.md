# ParameterDB blank values, section-strict lookup, and BlockCells delete (2026-12-15)

Status: **reported, partly consistent with our own RE, not yet verified end to
end.** Secondhand engine information; treat each claim as a hypothesis until
the listed check is done. Companion note:
`object_entity_limits_and_collision_scaling_20261215.md`.
Tracking: #1521 (blank values), #1522 (section diagnostic), #1523 (BlockCells).

## 1. A blank ODF value leaves the output unset

Reported: ParameterDB handles a *missing* label correctly (writes the caller's
default), but a label that is present with a blank value (`renderCount =`)
goes to `sscanf(data, "%d", value)`, which matches nothing and writes nothing.
The output keeps whatever was in memory: `0xCDCDCDCD` in a debug build, heap
junk in release. No log line is produced in release builds; the debug/internal
ParameterDB logging that would catch it is compiled out.

Our evidence:
- `scripts/patches.json` `ParameterDB::GetInt` (`0x005896C0`): looks the key up
  through `FUN_00589620`, stores the default on a miss, parses `0x…` with `%x`
  and anything else with `%d`, returns found in AL. That is the reported shape:
  the default is written only on a miss.
- The same row says sibling readers differ only in their format-string pushes,
  so float/hex/other readers very likely share the flaw. Unverified.
- Known symptom: the `draw_multi` `MultiRenderClass` constructor
  (`0x0044D7B0`) reads `rendercount` into `this+0x108` and sizes
  `operator new[]` from it. A blank value gave "invalid allocation size:
  4294967295" in a debug build (`0xCDCDCDCD * 4`, saturated). The intended
  value was the parent class default, 0.
- OpenShim already clamps that one field (#65, `ui_camera_fixes.cpp`,
  `[RENDERCOUNT]`). That is a symptom guard: in release, junk that lands inside
  the clamp range still passes, and every other blank numeric key is unguarded.

Proposed fix: in the ParameterDB numeric readers, when the value is present but
blank or fails to parse, write the caller's default and log section, label and
ODF once. Changes only cases that currently produce undefined values. Keep #65
as a backstop.

## 2. Lookup is section-strict

Reported: ParameterDB parses an ODF into a two-level tree (section, then
label) and looks values up by both. Original BZ1 ignored the section and took
the first matching label anywhere in the file; Redux does not. Example:
`BounceBombClass` reads `[BounceBombClass] bounceRatio` and
`[BounceBombClass] soundBounce`; a value under another section header, or
under the misspelt label `bounceSound`, is silently ignored.

Consequence: legacy BZ1 ODFs that relied on loose section placement lose
values in Redux without any diagnostic. A fallback lookup was considered by
the original developers but has a cost (entries duplicated).

Proposed tool: an opt-in diagnostic that logs, per ODF, labels present in the
file that no reader requested under that section (and, where the same label
exists in another section, suggests it). Modder aid only; no gameplay change.

## 3. `AiUtilFeature::DeleteObject` → `BlockCells` unblock with no stored area

Reported: a crash/corruption seen in `AiUtilFeature::DeleteObject` came from
`BlockCells` (unblock) failing to find the object in the saved `buildingArea`
map, leaving the area uninitialized; the unblock then runs over that junk.

Our evidence (`src/patches/path_block.cpp`): `BlockCells` `0x00468A70`
(cdecl, detoured), delete caller `AiUtilFeature::DeleteObject` `0x0046B1A0`
(call at `0x0046B22A`). On delete, stock runs `BuildingUnblock` `0x004697C0`
over the whole stored AABB, then `InvalidateStrips`. Our detour runs the stock
delete unchanged. The `buildingArea` map lookup itself is not yet located.

Proposed fix: locate the lookup; on delete, when the object has no stored
area, skip the stock unblock and log once. Fail closed if the lookup cannot be
bound.

## 4. Areas reported as regressions relative to BZ 1.5

For context, not yet scoped here:
- Terrain tiles: 1.5 covered 5x5 cells with overlapping tiles; Redux forces a
  texture atlas. OpenShim's HD terrain tiles (`Docs/terrain-hd-tiles.md`)
  remove the atlas resolution limit under DX11 Enhanced but keep the stock
  tile layout; the 5x5 overlap coverage is not reproduced.
- Game object chunks were missing in Redux; OpenShim's chunk rendering
  restores the destruction pieces (`Docs/CHUNK_RENDERING_EXPLAINED.md`).
- BZCC-style material rendering features were named as desirable; see the
  DX11 Enhanced rendering and material-ownership documents.
