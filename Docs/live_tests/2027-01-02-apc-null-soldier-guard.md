# APC null soldierType deploy crash guard (#1982)

- **Result:** Pass. Spawned a custom APC (`tstapcb`, `soldierType = "nosuch_soldier_odf_1982"`, `soldierCount = 3`) alongside stock `avapc` and called `Deploy()` on both. `openshim.log` confirmed `[TECHBLDG] installed APC null soldierType guard at 0x004707B7` and logged `[WARN] [TECHBLDG] APC soldier deploy skipped: soldierType class is null (team=1; missing or broken soldierType ODF)` exactly once (`Count = 1`, no spam, no crash). Stock `avapc` deployed `assold` normally alongside it; game stayed alive through `t=18` and exited cleanly.
- **Setup:** GOG 2.2.301, single player, DX11, windowed background (`[NOACTIVATE]`), PR #1985 DLL `653BE1B6DB26`, 1 full pass (after fixing fixture from `Attack(svturr)` to `Deploy()`). All temporary ODF/Lua/Save changes restored by hash.
- **Not covered:** Unpatched baseline crash arm, `OPENSHIM_DISABLE_TECH_BUILDING=1` mode, DX9/Steam/multiplayer.
- **PR, test mission:** #1985, `lcbench.bzn` (temporary `tstapcb.odf` + probe Lua)
