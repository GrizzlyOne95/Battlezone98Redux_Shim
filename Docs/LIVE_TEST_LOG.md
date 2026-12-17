# Live test log

What has been tested in the running game, what those tests found, and what
each one did not cover. `Docs/LIVE_TEST_BACKLOG.md` lists what still needs a
test. Started 2026-12-16 from the PRs merged since 2026-12-14; older tests are
in their PRs and in `Docs/ACTIVE_PATCHES.md`.

**After every live test:** add a row here (newest first), update or delete the
backlog row, and correct the status in `Docs/ACTIVE_PATCHES.md`. Say what was
not covered. A failed test gets a row too.

Unless a row says otherwise: GOG 2.2.301, single player, DX11, game window in
the background. Test missions are in `reverse_engineering/test_missions/`.

## Bugs found by live tests

| Date | Bug | State |
|---|---|---|
| 2026-12-16 | The 33rd objective marker overwrites the engine's marker count and the game crashes at `0x005BCAD4` (found in an ISDF Chronicles dump) | Fixed, #1573 |
| 2026-12-16 | Arc Mine reach depended on compass direction: 100 m along x, about 71 m along z (#1570) | Fixed, #1572 |
| 2026-12-16 | Campaign Reimagined co-op team skins do not show on GPU-skinned craft: the script looks up `OpenShim/GpuSkin/.../avtank00_tm` | Fixed, Battlezone98Redux_CampaignReimagined#783 |
| 2026-12-16 | Pattern paint took over the co-op host camo's alpha range, so the host hull turned black | Fixed before merge, #1564 |
| 2026-12-16 | Any script or paint that swapped a material on a GPU-skinned craft mid-mission could shut GPU instancing off for the session: Ogre threw while drawing skinned passes on CPU-skinned vertices | Fixed, #1564 |
| 2026-12-16 | Kill marker could not be noticed in play: only the normal ticks tinted red, for 120 ms, under the explosion (reported by the user) | Fixed, #1563 |
| 2026-12-16 | Radar rings, AI tuning, team filters, cloak sounds and producer menus read a unit's ODF from the first installed mod that has one, even if the mission does not use that mod (avscav ring 230 m, the game uses 200) | Fixed, #1562 |
| 2026-12-16 | Quick commands Follow Me and Defend Me never ordered anything | Fixed, #1560 |
| 2026-12-16 | `ScavengerThreatAvoidance`: crash at `0x005C4D44` when an enemy nears a scavenger whose team has nothing to retreat to | Fixed, #1559 |
| 2026-12-16 | ODFs repaired by OpenShim lost their last characters (`maxHealth = 7654321` read as 76) | Fixed, #1558 |
| 2026-12-16 | Long option names ran out of their row, Database page label off centre, group strip over the FPS line | Fixed, #1555 |
| 2026-12-16 | Subtitles drawn under the radar and hull bar (#1550) | Fixed, #1552 |
| 2026-12-16 | `PodWaitFix` never released a unit; multiplayer career deaths never counted | Fixed, #1546 |
| 2026-12-15 | TAA with MSAA drew only the sky | Fixed, #1508 |

## Tests run

| Date | Feature | Result | Not covered | PR, test mission |
|---|---|---|---|---|
| 2026-12-16 | Producer build badges on the Recycler, Armory and Constructor; auto-group leaves Scavengers out (GOG, pictures) | Pass: badges for a Scavenger, an ammo pod and an S-Power, each gone when the build ends; none for an enemy Factory that was building; the new Scavenger is logged as not grouped. The Constructor shows 0% while it drives to the site | Multiplayer | `lcbench_groupcap`, `badges.lua` |
| 2026-12-16 | Auto-group new units, producer build badges, group strip (GOG, pictures) | Pass: scout and turret start groups of their own; a hand-made mixed group on F5 (`2xTank+`) gets no new tanks, they join F1; `1` then `Y` groups two loose rocket tanks; a tank that dies leaves its group's count; the factory shows item name and percent (`Tank 43%`). Fault found: a long strip drew over the command menu; fixed in #1574 and rechecked at 1600x900, the strip starts right of the menu | Excluded units, save/load, multiplayer; badges on Recycler, Armory, Constructor and enemy producers | `lcbench_groupcap`, `groupmix.lua` |
| 2026-12-16 | Objective marker limit (Steam install) | Pass. Guard on: 40 objects marked, 32 listed, the rest ignored and logged, a freed slot is reused, all off leaves 0. Guard off: crash at `0x005BCAD4`, the address of the original dump | Multiplayer, a save made with a full list | #1573, `lcbench_objmarkers` |
| 2026-12-16 | Auto-group new units, producer build badges (Steam install) | Partial, read from the log only: no pictures (the frame capture wrote none, cause unknown). Each new ODF started its own group (tank, scout, turret) and later ones joined it; `1` then `Y` grouped two ungrouped rocket tanks; the badge went on and off with each build and counted 0 to 75 percent | How it looks; the hand-made mixed group (Ctrl+F5 left no trace in the log); a death in a group; excluded units; save/load; multiplayer | `lcbench_groupcap`, `groupmix.lua` |
| 2026-12-16 | Weapon mine height (Steam install) | Pass: an enemy tank 85 m from an Arc Mine for 8 s. Off: along x lost 800 of 3250, along z 0, straight up 801. On: x 801, z 801, up 0.4. No mine: 0. A first version of the test failed: it did not check for a clear line over the terrain, which the mine also needs, and counted losses under 1 point as hits | Multiplayer (stays stock by design), the fix in a real mission, mines with other `heightScale` values | #1572, `lcbench_weaponmine` |
| 2026-12-16 | Spinning arrow over co-op teammates, and the partner bars (Campaign Reimagined) | Pass after two fixes, two clients, DX11, judged from pictures: arrow at 60 m and 500 m, bars at 60 m, arrow above the stock marker's name, off by its PDA row. The bars had never drawn (engine positions are userdata, the code took only tables) | DX9, three or four players, a teammate on foot | CR #786, `coop-player-arrows` (`misn03cr`) |
| 2026-12-16 | EXU `IsPauseMenuOpen` in multiplayer with the game not in front | Fault found and fixed: the visible mouse cursor of another program counted as an open menu and hid every overlay | The pause menu in multiplayer with the game in front, with the fixed build | EXU `agent/pause-cursor-foreground`, `coop-player-arrows` |
| 2026-12-16 | Master Volume and Mono Audio | Pass, read from the Windows level meter of the game: 50% lowers the output to 0.398 (8 dB, as designed), 0% is silent, Mono makes left and right equal (0.218 each; 0.227 and 0.250 without) | Changing them live in Options, music and videos, Wine/Proton | `lcbench_audio` |
| 2026-12-16 | MRU menu steps 13 (howitzer), 14, 19 | Pass: the howitzer keeps its Drop Off entry; MRU + tank shows no MRU entries; group attack with the MRU selected last: both tanks fire, the MRU refuses and stays; Hunt sends only the tank. With the MRU selected first the crosshair offers Go to over an enemy, not Attack (stock asks the first selected unit) | 12 (save/load), 17; the selections were made by script (`exu.SelectAdd`) | `lcbench_mru` (`mrumix.lua`) |
| 2026-12-16 | Quick commands on a mixed selection | Pass: MRU, tank, howitzer and turret all take Follow Me and Stop (4 ordered, 0 refused) | Defend Me and Attack on a mixed selection, a refused unit, multiplayer | `lcbench_mru` (`mrumix.lua`) |
| 2026-12-16 | Person orders by key | Pass: the crosshair offers Select, the menu shows Follow Me, Attack, Defend; Go to makes the soldier walk; Follow Me near an empty craft follows and stays out; J and X pick soldiers | Satellite click and drag, Attack and Defend, a person and a tank together, multiplayer | `lcbench_persons` |
| 2026-12-16 | Gun tower orders by key | Pass: the crosshair offers Select, then Attack over an enemy; the tower fires on it, and after that target dies it picks the next enemy by itself, like the tower without an order in the control run | Satellite clicks, a tower without power, its Go to entry, multiplayer. Without the order the tower fires at the same enemies, so the order itself only shows in its command number | `lcbench_persons` |
| 2026-12-16 | Co-op Player Lives from the lobby (Campaign Reimagined) | Pass, two clients, private local server: Inf, guest and host die 7 times each and play on; lobby at 2, the guest's second death fails the mission for both | Three or four players; ordinary multiplayer with Inf | CR #785, `coop-lives` (`misn03cr`) |
| 2026-12-16 | Satellite follow camera, the rest | Two faults found and fixed: switching it off kept following the unit, and plain C did nothing while following. Now pass: nothing selected follows the player, switching units, toggling off (view stays put), plain C, leaving and re-entering | Mouse panning (needs a real cursor) | #1568, `lcbench_follow` |
| 2026-12-16 | MRU menu steps 4-6, 8, 20 | Pass: one pod per pick, 300 ammo each, 30 s greyed out, Deploy/Undeploy by menu and by a move order; never fires under attack or while following a fighting tank. 13: minelayer menu intact | 12 (save/load), 13 for the howitzer, 14, 17, 19 | #1568, `lcbench_mru` (`mrumenu.lua`) |
| 2026-12-16 | Quality presets and Database on DX9 | Pass: the presets page opens and applies, unit previews draw. Fixed: the Database showed page, line and file references after model numbers | Presets 8 and 12; Database on wide and 4:3 screens | #1568 |
| 2026-12-16 | Customize Ship on DX9 | Pass: stock preview and a notice that paint needs DX11 Enhanced; the notice ran past the panel and is shorter now | - | #1568 |
| 2026-12-16 | Rebuilt paint masks on `avturr`, `avmuf`, `bvturr`, `bvmuf`, `bvmine`, `bvslf`, `bvcnst`, `svwalk`, `svapc`, `svartl`, `svmuf` (Tiger Desert) | Pass: the pattern covers the hull, stripes and insignia stay | The other paints on these craft; the same masks as co-op tints | #1567, `lcbench_paintparade` cut down to these craft |
| 2026-12-16 | Player paint (Tiger Desert) on 70 craft and 4 pilot suits, boarded one after another by script (DX11 `en-high`, stock materials) | Pass: each one gets its painted material, no fault over 74 swaps | Pattern barely visible where the mask is thin: `avturr`, `avmuf`, `bvturr`, `bvmuf`, `svwalk`, `svapc`, `svartl`; boarding on foot; Campaign Reimagined materials on craft other than the Grizzly | #1566, `lcbench_paintparade` |
| 2026-12-16 | Game start with the older renderer set of Campaign Reimagined beside this build (same version number) | Pass: the sync refuses it (`resources.version mismatch`) and keeps the newer files | Steam install | #1566, menu only |
| 2026-12-16 | Auto-group new units | Pass: ten new tanks joined group F1, the 11th started F2 and two more joined it; F1 selects all ten; the group strip shows `F1 10xTank F2 3xTank` | A different ODF, a hand-made mixed group, excluded unit types, `1` then `Y`, save/load, setting off, multiplayer | #1565, `lcbench_groupcap` |
| 2026-12-16 | Extended unit cap | Pass: the build gate opened at ten Offense units, 13 tanks were built and the menu shows `Offense 1/2` | Alt page 2, taking a freed slot, Defense and Utility, save/load, co-op | #1565, `lcbench_groupcap` |
| 2026-12-16 | Lua `ObjectiveObjects()` iterator | Pass: three objectives gave three different objects; turning each off inside the loop left none | Stock not re-run for comparison; a full list, dead objectives | #1565, `lcbench_groupcap` |
| 2026-12-16 | `GiveWeapon(h, nil, slot)` clears the selected bit | Pass: an AI bomber with the Hornet selected lost it, the log shows selected `0x3 -> 0x1`, no crash, still alive 2 s later | Stock crash not reproduced; slots outside 0-4 | #1565, `lcbench_groupcap` |
| 2026-12-16 | Script swaps a material on a GPU-skinned craft four times a second for 8 s, GPU instancing on | Pass, 2 runs: 149 draws on CPU-skinned vertices skipped in each, no fault, instancing stays on; the old build faulted on the first swap | A part can be missing for up to three frames per swap; frame rate | #1564, `lcbench_view` plus `CRTeamSkins.lua` |
| 2026-12-16 | Campaign Reimagined co-op host camo (rgb 0, alpha 2.65) with the pattern shader, `GpuSkinning = 0` | Pass after a fix: green camo shows; the first version of the shader drew the hull black | With GPU skinning on (the default) `CRTeamSkins.lua` never applies a skin, see bugs; a real co-op session; guest tints | #1564, `lcbench_view` plus `CRTeamSkins.lua` with a stand-in co-op table |
| 2026-12-16 | Customize Ship after review fixes (DX11 `en-high`) | Pass: opened from the pause menu it shows no preview and the mission world survives; four paint changes in a row apply at once with no batching fault; "All Ships" drops a ship's own paint; Reset to Stock clears `PlayerPaint` and the overrides; patterns work with `GlobalCrAssets = 1` and the materials of Campaign Reimagined #782 | Other craft and pilots, boarding a second craft, DX9, network games, a walker, frame rate | #1564, `lcbench_view` |
| 2026-12-16 | Ship Customization screen, camo patterns, pilot masks, per-ship overrides (`GlobalCrAssets = 0`, DX11 `en-high`) | Pass: Customize Ship opened from Options > OpenShim Options > Video > Effects > Paint; 3D spinning preview (`-noshadow`) repainted live (`aspilo`, `avtank`, `sspilo`, `svtank`) and saved `[SinglePlayerPaintOverrides] avtank = woodland_desert`; in-mission `avtank` painted `woodland_desert` while AI `avtank` stayed stock, and on `HopOut()` the left `avtank` immediately restored to stock while `aspilo` painted `camo_green` (suit only; visor/gear/logos intact) | Remaining 13 craft classes and 3 pilots live in-mission, boarding a second craft on foot, `GlobalCrAssets = 1` with CR pattern PR, non-Enhanced profile notice | `agent/ship-customization`, `lcbench.bzn` + shell menu |
| 2026-12-16 | Hit markers and kill marker | Pass after the change: a surviving hit shows the amber ticks, a kill shows four red bars, readable on the white explosion, at the default 120 ms duration | Splash and sniper kills, kills in multiplayer, custom reticle styles, DX9 | #1563, `lcbench_view` |
| 2026-12-16 | Player Paint, DX11 at en-high | Pass: Red, Blue and Gold on the player's ship; the same model beside it stays stock | Ship change, en-medium, network game, restarts, row to Stock mid-mission, walker, Campaign Reimagined | #1563, `lcbench_view` |
| 2026-12-16 | Satellite follow camera | Pass: Shift+C keeps a moving selected tank centred over 208 m; ends cleanly when the tank is killed (`unit gone`) | Switching units, toggling off, nothing selected, leaving and re-entering satellite view, plain C | #1563, `lcbench_view` |
| 2026-12-16 | Unit loadouts, check 10, single player | Pass: with the option off the menu is stock, no Alt hint, Alt+1 builds the stock tank | Multiplayer | #1563, `lcbench_loadouts` |
| 2026-12-16 | Unit ODF values come from the active mod or stock | Pass: radar range 400 for avartl, 200 for avscav and avturr (were 460, 230, 200); a tank shipped in the map folder keeps its own `rangeScan` 321 and `engageRangeAI` 150; with Campaign Reimagined active (`crbench`) its values apply: avdemo 460, derived bomber ranges, weapon effects inherited through `baseName` | An ODF packed in a mod's ZFS; team filters, cloak sounds and producer menus on the new lookup; multiplayer | #1562, `lcbench_rts` |
| 2026-12-16 | Quick commands (`RtsQuickCommands`) | Pass after the fix: Follow Me, Defend Me, Attack, Stop on one tank; Follow Me also on DX9 | Several units, refusals, rebinding, multiplayer off | #1560, `lcbench_rts` |
| 2026-12-16 | Radar order pings (`RtsRadarPings`), DX11 and DX9 | Pass: ring at the spot of a Go To and at the player for Follow Me | Orders beyond radar range, red attack ring, pause, Radar Fade and Radar Size | #1560, `lcbench_rts` |
| 2026-12-16 | Range rings and labels, DX11 and DX9 | Weapon, artillery, radar and mine rings and labels draw; hide with the HUD; keys set to 0 stay off. Radar range came from another mod's ODF (fixed, #1562) | Satellite and chase view, switching options mid-mission, Reset to Stock, over 24 mines, LAN | #1560, `lcbench_rts` |
| 2026-12-16 | Scavenger threat avoidance | Pass after the fix: retreats to base; base lost mid-retreat; nothing left on the team (release crashes, fix runs on) | Multiplayer and co-op | #1559, `lcbench_scavretreat` |
| 2026-12-16 | Crash logger and minidumps (`CrashMinidumps`) | Pass: the two scavenger crashes each wrote a report with the right address and a `.dmp` | CRT and out-of-memory crashes, the Options row | #1559 |
| 2026-12-16 | German mission texts and repaired ODFs | Pass: six objectives, Red Devil name and info; load time unchanged at 2.35 s | The three changed `.des` briefings | #1558 |
| 2026-12-16 | German menu texts | Pass: 29 of 29 corrections apply; options pages show no blanks | Each of the 29 on its own screen | #1557 |
| 2026-12-16 | Decimal commas in maps and saves (#1076), Workshop 677699019 `craters.bzn` | Pass: German with the fix off puts everything at the map centre, with it on is normal and saves dots; a copy with 801 commas loads in English | Spanish, the other 24 maps | #1557 |
| 2026-12-16 | Loadout hint, 1600x900 and 1024x768 | Pass on all producer pages and rally set | DX9 | #1556 |
| 2026-12-16 | Unit loadouts | Checks 1-9 pass, also in category pages; after a quick-save and quick-load the loadout is gone and the tank is back to its stock price | 10 option off and multiplayer, 11 credit, 12 through the shell | #1555, `lcbench_loadouts` |
| 2026-12-16 | Database screen | Pass: button, tabs, previews, paging, briefings, Back, Esc, Red Odyssey | Mod overrides, wide and 4:3, themes, DX9 | #1555 |
| 2026-12-16 | Quality presets | Steps 1, 3-7, 9-11, 13 pass; 15 passes in German on the Video page | 2 (hover), 8, 12, 14, DX9 | #1555 |
| 2026-12-16 | Menu text size and narration | Steps 2-4, 6, 8 pass, 9 partly | Hover speech, 4:3, controller, Wine | #1555 |
| 2026-12-16 | Subtitles, three resolutions | Steps 1, 3, 5, 13 pass; paging, early stop, sizes, cutscene camera | 2, 4, 6, 8-12, 14-16; DX9, Steam, other languages | #1551, #1552, `lcbench_subtitles` |
| 2026-12-16 | Daywrecker AI defence | Pass: 4 of 4 shot down with it on, none with it off | Kill switch, player Attack, `dropRate = 2`, multiplayer | #1549, `lcbench_daywrecker` |
| 2026-12-16 | Mobile repair unit | Scripted steps pass | Menu and key steps 4-6, 8, 12-14, 17, 19, 20, 22 | #1549, `lcbench_mru` |
| 2026-12-16 | Career kills, two clients | Pass: 4 kills and 3 deaths match the game's own score calls | Sniper kills, kills by the player in person, three or more players | #1548 |
| 2026-12-16 | Pod wait fix, Auto Resupply | Pass after the fix: released, drives to the pod, repaired, idle; new order kept; Follow restored | `LegacyTankAi` on other teams, co-op, busy Armory | #1546, `lcbench_podwait` |
| 2026-12-16 | Team regeneration; ammo and scrap alerts | Pass, on and off | Alert voices by ear, CCA and CRA clips | #1545, `lcbench_regen` |
| 2026-12-16 | `SplinterPayloadLocal` | Pass with Splinter and Popper payloads | BounceBomb | #1544 |
| 2026-12-16 | `SplinterSync`, three clients, co-op map | Pass: thrown mine 0 m apart (was 88 m); destroyed everywhere at once | BZP itself, M-Curtain, rematch, mixed versions | #1543 |
| 2026-12-16 | Entity limits, 12 runs up to 640 craft | Measured: one slot per craft, rounds take none | Multiplayer | #1542 |
| 2026-12-15 | Fracture prewarm on a background thread | Pass: longest slice 1844 ms down to 50-56 ms; same pieces | A real failed cut, multiplayer, Steam | #1541 |
| 2026-12-15 | AI stranded credit | Pass: the stall reproduces with the fix off only | That this causes the 30-45 minute stall in normal games; multiplayer | #1540, `lcbench_roadmap` |
| 2026-12-15 | Startup checks | Pass: oversized and malformed display configs start windowed; notice shows | A real failed allocation | #1538 |
| 2026-12-15 | Blank ODF numbers, building unblock | Pass: 200 building ODFs spawned and removed, blank keys use their default | | #1536 |
| 2026-12-15 | Deployed turrets on other machines, two clients | Pass: base still, pitch shared, beam hits 39 and 45 (stock 0) | Howitzers, a player who joins late | #1529 |
| 2026-12-15 | Options menu regrouping | Pass | A failed save on the stock Audio rows | #1527 |
| 2026-12-15 | Sun kept on teardown (#1517) | Pass: no more rebuilds | Whether it cures the multiplayer sun loss (#1391) | #1517 |
| 2026-12-15 | Reflections on dark grass; alpha cutouts | Pass: benchmark map and CR missions 12 and 14; cutouts drawn correctly | | #1534, #1512 |
| 2026-12-15 | Campaign reset screen, Steam | Pass: every button, frames drawn | An actual reset of real progress | #1509 |
| 2026-12-15 | TAA and the Anti-Aliasing option | Pass at 1920x1080 | On foot looking steeply down (may smear) | #1508, #1510, #1513 |
| 2026-12-05 | Tech building: Armory entry greyed without a powered HQ, Steam | Pass | Other checks in `#1157` | #1175, `lcbench_techbuilding` |
| 2026-12-06 | Failed-mesh retry limit | Pass, on and off | | #1194, `lcbench_meshretry` |
| 2026-11-23 | Howitzer attack approach | Pass: drove 256 m, deployed, hit only the ordered target; survives a save load | Being shot at on the way | #965, #969, `lcbench_howitzerapproach` |
