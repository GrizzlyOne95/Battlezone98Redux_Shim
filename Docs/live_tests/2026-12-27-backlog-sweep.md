# Backlog sweep on 1.0.0.103 (12d1ce2b)

GOG 2.2.301, DX11, windowed in the background, or two local co-op clients.

| Feature | Result | Evidence and limits |
|---|---|---|
| Ally lock survives UI rebuild | PASS | `Run-BZRMpBugs.ps1 -Case LockAllies -Expect Fixed`, 7 steps, 25 checks: U and Y stay shut on both clients, control unlock opens. |
| `TugPiloted` | **FAIL** ([#1929](https://github.com/GrizzlyOne95/Battlezone98Redux_Shim/issues/1929)) | Pick Up Tank is offered and logged, but the Tug never picks up a crewed tank; script `Pickup` behaves the same, and picks up an empty one. |
| MP match modifiers | PASS (ini route) | `bl-mpmods`: host `MpMatchModifiers=1`, x5/x3. Host published `500,300`, guest read it and showed the notice, both latched `scrap=500 damage=300`. In-match scrap/damage amounts and button cycling not measured. |
| Lobby Briefing overlay | PASS (host and client) | `bl-brief2`, misn03cr: button opens the overlay with mission text and `crmoon.ogv`, Esc closes, on both. One-page briefing, so paging not exercised. |
| `SmartScavengerPathing` instant start | no difference | Both on and off: six Scavengers moved after 0.7-1.2 s. The stock 5 s coast did not show, so the row stays open. |
| Camera shake setting | PASS (body unaffected) | `lcbench_camshake`: Off steadied 554 frames (up to 7.04 deg), Stock none; craft tilt 0.0849 vs 0.0846. Pictures not compared. |
| SP-only options in co-op | smoke only | `bl-gaps3` with the RTS, loadout, rally, group and cap options on: 18 checks, no Lua errors, loadouts stood down, rally active only by mission opt-in. The individual behaviours were not exercised. |
| Radar order pings | not exercised | `lcbench_rts` with a far enemy: nothing attacked, so no ping to judge. |
