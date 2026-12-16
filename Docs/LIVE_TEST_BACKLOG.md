# Live tests owed

Native and gameplay changes merge only after a live test (see
`Docs/FEATURE_WORK_QUEUE.md`, "Standing"). This file is the one list of what
still owes one. Add a row when a PR that needs a live test opens. Delete the
row when its test passes, and record every run, pass or fail, in
`Docs/LIVE_TEST_LOG.md`.

Run the tests through the shared live-test harness, under `bzr_livetest.lock`,
with deployed files hash-restored afterwards. Each checklist names its
preconditions; a failed precondition is a fixture failure, not a FAIL.

Updated 2026-12-16.

Mission keys no longer need an unlocked desktop: `Send-BZRMissionKey` in
`reverse_engineering/BZRWindowInput.ps1` posts them to a background window.
Hover text and anything read with `GetAsyncKeyState` still need one.

## Waiting for a live test

| Feature | PR / branch | Checklist | Fixture needed | Still UNVERIFIED |
|---|---|---|---|---|
| Objective marker limit (marker half of `ObjectiveCapGuard`) | `agent/objective-marker-cap` | header of `lcbench_objmarkers/objmarkers.lua` | none (runs by itself, about 20 s, once per setting) | Everything: crash with the guard off, 32 markers and reuse with it on |
| Weapon mine height (`WeaponMineHeight`, #1570) | `agent/weaponmine-height-scale` | header of `lcbench_weaponmine/weaponmine.lua` | none (runs by itself, about 45 s, once per setting) | Everything: the reach per direction with the fix off and on |
| Satellite follow camera (`RtsFollowCamera`, Shift+C) | #900, `agent/follow-camera` (base main) | `Docs/RTS_COMMANDS.md` 11b | Partly done 2026-12-16 (`lcbench_view`): follows a moving unit, ends when it dies | Done 2026-12-16 (GOG, background, `lcbench_view`, `lcbench_follow`). Open: mouse panning while following |
| Daywrecker fall-on-spawn ODF key | #901, `agent/daywrecker-fall-on-spawn` (base main) | `Docs/DAYWRECKER_FALL_ON_SPAWN.md` | Test ODF with the key | Flag restore on save/load; whether `BuildObject(vector)` snaps to ground |
| Daywrecker `dropRate` ODF key | #902, `agent/daywrecker-drop-rate` (base #901) | `Docs/DAYWRECKER_DROP_RATE.md` | Test ODF with the key | (see doc) |
| Radar order pings (`RtsRadarPings`) | #903, `agent/radar-order-pings` (base #900) | `Docs/RTS_MARKERS.md` 13 | none | Partly done 2026-12-16 (GOG, background, `lcbench_rts`, DX11 and DX9): the ring shows at the right spot for a Go To and at the player for Follow Me. Open: orders beyond radar range, other radar views. Known cosmetic: rim-clamped ring spills a few pixels past the radar disc |
| Person orders (`RtsPersonOrders`) | `feat/person-orders` (base main) | `Docs/RTS_COMMANDS.md` 11e | own soldiers and a pilot on foot near an empty craft | Done 2026-12-01 (background, Lua orders on lcbench): install, slot hook, active=1; a soldier's Go To moved it 55 m; a pilot 140 m out sent Go To the empty craft got in; a Follow pilot 21 m from it stayed out 60 s. By key 2026-12-16 (`lcbench_persons`): crosshair Select, Go to, Follow Me, X and J pass. Open: satellite click and drag, Attack and Defend, mixed person + tank selection |
| FPS quick-commands (`RtsQuickCommands`, Numpad 1/2/3/5) | #907, `agent/fps-quick-commands` (base #903) | `Docs/RTS_COMMANDS.md` 11c | none | Partly done 2026-12-16 (GOG, background, `lcbench_rts`): Follow Me, Defend Me, Attack and Stop order a selected tank. Follow Me and Defend Me did nothing in any earlier build. A mixed selection (MRU, tank, howitzer, turret) takes Follow Me and Stop. Open: Defend Me and Attack on a mixed selection, refusals, MP off. Tanks and turrets list ModeList 14 (Attack); `GameObject::EnemyP` matches the panel's ally rule |
| Tread texture scroll (`treadScrollU`, DX11 Enhanced) | #911, `agent/tread-texture-scroll` (base main) | `Docs/TRACKED_VEHICLES.md` (tread scroll steps) | **Blocked:** a tracked model with separate L/R tread materials. None exists yet | Tread pass whose instanced twin was built before the bind stays unscrolled |
| Walker free head M1 (`[WalkerClass] torsoName`) | #914, `agent/walker-free-head-m1` (base #910) | `Docs/WALKER_FREE_HEAD.md` | avwalk copy `avwalkfh` with `torsoName = "AGE11TY1"`; board it >=10 s after HopOut. **Needs an unlocked desktop** (input injection) | Done 2026-11-19 (locked session): install, ODF lines, no crash, stock walker unaffected. Open: twist gate, mouse = head, keys = legs, fire along head, slopes |
| MRU alias + menu probe (Nightingale steps 1-2) | #915, `agent/mru-menu-probe` (base #912) | `Docs/MRU_CLASS.md` live checklist | `svmruprb` / `svmruprn` test ODFs. **Needs an unlocked desktop** | Done 2026-11-19: install, class build, menu-probe decision log, absent-section copy, kill switch. Open: menu visuals, picks 7/8/9 consumed with order unchanged, stock Follow/Go To, other units' menus, mixed selection |
| Daywrecker AI defence v1 | #917, `agent/daywrecker-ai-defence-v1` (base #913) | `Docs/DAYWRECKER_AI_DEFENCE_RESEARCH.md` section 4 (9 rows) | `DaywreckerDefence=1`, SP; Armory DW drops near AI units; needs a Comet (`radarmsl`) source for row 7 | Mostly done 2026-12-16 (GOG, background, `lcbench_daywrecker`): on, 4 of 4 Armory Daywreckers shot down 27-90 m up, at most 4 units ordered, none unarmed or facing away; off, the bomb landed intact and no unit was ordered. Comets spawned in flight: on, 2 of 4 shot down and a unit dodged; off, 0 of 4. The kill rate is above 30%, so no gravity lead. Open: rows 2 (kill switch), 4 (player Attack cursor), 8 at `dropRate = 2`, 9 (stands down in MP) |
| MRU gameplay (Nightingale steps 3-6) | #918, `agent/mru-full` (base #915) | `Docs/MRU_CLASS.md` live checklist (23 steps) | `MruGameplay=1`, SP; `repamine`/`ammomine` pod ODFs loadable; damaged and low-ammo friendlies near a deployed MRU | Scripted steps done 2026-12-16 (GOG, background, `lcbench_mru`): service amounts and 60 m radius, gauge drain, empty and refilled, free service, service while moving, an AI-team MRU, destroy and rebuild, no `[MruClass]` section, option off, and Lua Attack and Hunt refused. Menu steps 4-6, 8 and 20 pass (`mrumenu.lua`); 13, 14 and 19 pass too (`mrumix.lua`). Open: 12 (save/load), 17 |
| Unit loadouts M1 | #919, `agent/unit-loadouts` | `Docs/UNIT_LOADOUTS.md` live checklist (12 items) | `UnitLoadouts=1` and `[ProducerBuildMenus] Enabled=1`, SP; Armory built; Recycler or Factory selected | Mostly done 2026-12-16 (GOG, DX11, 1600x900, background), `lcbench_loadouts`: checks 1-9 pass, also inside category pages; mission restart clears the loadouts. 10 passes in SP. Open: 10 in MP, 11 (credit for an unfitted weapon), 12 through the shell |
| Lobby Briefing overlay | #921, `agent/lobby-briefing` | `Docs/LOBBY_BRIEFING.md` live checklist | MP lobby as host and as client; a mission with `.des` pages and one without | Not started. Open: button greyed with no `.des`, paging/Esc, lobby state untouched on close, "kick while open" (does a stock alert draw under the panel?) |
| Subtitles for mission voice lines (`[Display] Subtitles`) | #1498 (merged) | `Docs/SUBTITLES.md` limits; PR #1498 checklist (16 steps) | `Subtitles = 1`, SP; a stock mission with voice lines; a Campaign Reimagined mission for step 11 | Partly done 2026-12-16 (GOG, background, `lcbench_subtitles`): steps 1, 3 and 13 pass, 7 passes for text without the panel; paging, an early stop, Large and the `durations.csv` stand-down work. Step 5 failed at first (#1550) and passes since the line is drawn after the stock HUD, at 1024x768, 1600x900 and 2560x1440; a line during a cutscene camera shows. Open: 2, 4 (by ear), 6 (other HUD text), 8-10, 11 (a real CR mission), 12, 14-16 |
| Customize Ship screen and camo patterns | #1564 | `Docs/SP_PLAYER_PAINT.md` | SP, Enhanced High on D3D11 | Partly done 2026-12-16 (`lcbench_view`): Grizzly, all button paths, live changes, Reset to Stock, both material sets. All 70 craft and 4 pilot suits take the paint (`lcbench_paintparade`). Open: boarding a craft on foot, network games |
| Co-op team skins on GPU-skinned craft (fix is in Campaign Reimagined) | Battlezone98Redux_CampaignReimagined#783 | host in camo, each guest in their own tint, both again after a respawn | two-player co-op session | Done 2026-12-16 on one tank with a stand-in co-op table |
| Player Paint tint skins | #920, `agent/sp-paint` | `Docs/SP_PLAYER_PAINT.md` live checklist (8 points) | SP, Enhanced renderer on D3D11; Player Paint set to Red, Blue and Gold in turn; a walker and a ship change mid-mission | Partly done 2026-12-16 (`lcbench_view`): Red, Blue and Gold render, only on the player's ship. Walker and ship change pass (`lcbench_paintparade`). Open: Stock restores the stock look, teardown leaves no tint |
| CR gun tower blue-white stabber | CR #565, `feat/nsdf-tower-stabber` | CR PR #565 body | CR mission with NSDF (`abtowe`) and Black Dog (`bbtowe`) gun towers firing at the player | Not started. Open: shot and flash read blue-white (not green), flash position on the Black Dog tower model (offset estimated), shared crordsps atlas tint on the shot, Black Dog tower shot now a projectile |
| Hitmarker kill flash | #922, `agent/hitmarker-kill-flash` | `Docs/HUD_FEEDBACK.md` kill flash step | SP, `HitMarkers=1`, any HitMarkerColor other than the default | Done 2026-12-16 (`lcbench_view`), marker redrawn in #1563. Open: a hit right after a kill stays red, snipe and splash kills, multiplayer |
| Graphics quality presets (Options > Video > Quality Preset) | issue #1478, PR #1484 (merged) | `Docs/QUALITY_PRESETS.md` live checklist (15 steps) | Backup of `openshim.ini`; DX11 Enhanced, then DX9 | Partly done 2026-12-16 (GOG, DX11, 1600x900, background): steps 1, 3-7, 9-11 and 13 pass. Open: 2 (hover text needs a real cursor), 8, 12 |
| Database screen | #923, `agent/database` (stacked on #921) | `Docs/DATABASE_SCREEN.md` live checklist (16 steps) | SP shell, stock Redux with Red Odyssey content; then a test mod shipping `oshdb.cfg`; DX11 and DX9 | Mostly done 2026-12-16 (GOG, DX11, 1600x900, background): button, every tab, previews, paging, briefings, Back, Esc, reopening and Red Odyssey content pass. Open: mod override merge, wide and 4:3 screens, theme presets |
| RTS range rings + labels | #924, `agent/range-rings` (stacked on #907) | `Docs/RTS_RANGE_RINGS.md` live checklist | SP RTS view with mixed units and own mines; then 2-player LAN as client; DX11 and DX9 | Partly done 2026-12-16 (GOG, background, `lcbench_rts`): weapon ring on the tank, artillery and radar ring on the howitzer, radar ring on scavenger and turret, mine rings while mines exist, labels; rings hide with the HUD; on DX9 the weapon ring and labels stay off when their keys are 0. Open: satellite view and other cameras, flipping the options mid-mission, Reset to Stock, over 24 mines, LAN steps |
| Database 3D unit preview | #925, `agent/database-preview` (stacked on #923) | `Docs/DATABASE_SCREEN.md` checklist steps 17-21 | SP shell Database, DX11 then DX9; then a mission with a scoped weapon | DX11 preview, fit, clicks and leak check done live by the agent. Open: sniper scope after using the Database, MP vehicle picker after using the Database |
| Ammo-out and scrap-full alerts | #926, `agent/ammo-scrap-alerts` (stacked on #907) | `Docs/RTS_COMMANDS.md` live checklist step 11d | SP mission as NSDF, then CCA or CRA; `RtsAmmoAlert = 1`, `RtsScrapFullAlert = 1` | Done 2026-12-16 (NSDF, background, `lcbench_regen`): ammo alert logged on first empty, silent for a second unit inside 30 s, logged again after; a unit that starts empty stays silent; scrap alert logged when full, silent on a refill inside 60 s, logged after; both options off: nothing. Open (by ear): the words in abetty5/sbetty5, and the CCA/CRA clips |
| Controller vibration, look sensitivity, layouts and hints (`ControllerVibration`, `ControllerLookSensitivity`, `ControllerInvertLook`, `ControllerLayout`, `ControllerButtons`, `ControllerMissionHints`) | issue #1476, PR #1491 (merged) | `Docs/CONTROLLER.md` live checklist (14 steps) | An XInput gamepad, `ControllerMission = 1`, SP; one MP match for step 12; Steam Input not mapping the pad to keyboard/mouse | Not started. Open: all 14 steps. Nothing here was run in game or with a pad: rumble feel and timing, motors stopping on pause/alt-tab/load, the stock Reverse Mouse interaction, hint lines against other HUD notices |
| Menu Text Size and Menu Narration (`[Display] MenuTextSize`, `[General] MenuNarration`, issue #1480) | PR #1499 (merged) | `Docs/MENU_ACCESSIBILITY.md` live checklist (20 steps) | none; a controller for step 15 | Partly done 2026-12-16 (GOG, DX11, 1600x900, background): steps 2-4, 6 and 8 pass, 9 partly; narration starts and the game exits cleanly while speaking. Open: hover speech (needs a real cursor), 4:3, controller, silence under Wine/Proton |

## Marked as untested in `ACTIVE_PATCHES.md`

Features with no, or only a partial, live result on record. The older PRs
were not all searched for results; check the PR before writing a test.

| Feature | Key | Status |
|---|---|---|
| Camera shake setting | `[Display] CameraShake` | Implemented, unit tested; live test pending |
| Run Benchmark | | Implemented, unit tested; live test pending |
| VSync | `[Graphics] VSync` | Implemented, unit tested; live test pending |
| Frame limit | `[Graphics] FrameLimit` | Implemented, unit tested; live test pending |
| Loading picture fallback | | Implemented, live test pending |
| Multiplayer OpenShim version handshake | `[Multiplayer] LiftGatesWhenAllOpenShim` | Implemented, not live-tested |
| Ally lock survives UI rebuild | `[Network] AllyLockSurvivesStart` | Implemented, live test pending |
| AI credit total resync | `[Fixes] AiCreditResync` | Implemented, live test pending |
| Build menu team colour clamp | `[Fixes] BuildMenuTeamColorClamp` | Implemented, live test pending |
| Handle sequence check | `[Fixes] HandleSequenceCheck` | Implemented, live test pending |
| OpenShim UI images in `openshim\ui` | | Implemented, live test pending |
| IPv4-only matchmaking lookup | `[Network] ForceIPv4Matchmaking` | Implemented, runtime qualification pending |
| Perceived-team targeting | `[Fixes] PerceivedTeamTargeting` | Implemented, live test pending |
| ASCII save float precision | `[Fixes] AsciiSavePrecision` | Implemented, live test pending |
| Armory powerup targeting | `[Fixes] ArmoryPowerupTargeting` | Implemented, unit tested; single-player live A/B done (enemy and allied Armory: 70 m and 66 m short at 200 m, 1 m with the fix); multiplayer opt-in not live tested |
| Producer rally points | `[Gameplay] ProducerRallyPoints` | Implemented, runtime qualification pending |
| Auto-group new units | `[Gameplay] AutoGroupNewUnits` | Partly done 2026-12-16 (`lcbench_groupcap`). Open: a different ODF, mixed and excluded units, `1` then `Y`, save/load, multiplayer untouched |
| Extended unit cap | `[Gameplay] ExtendedUnitCap` | Partly done 2026-12-16 (`lcbench_groupcap`). A freed slot was taken by a slotless tank 2026-11-16. Open: Alt page 2, Defense/Utility, save/load, co-op |
| Extended building cap | `[Gameplay] ExtendedBuildingCap` | Implemented, runtime qualification pending |
| Group member list | `[Gameplay] GroupMemberMenu` | Live-tested 2026-11-16 (`Docs/PRODUCER_RALLY_POINTS.md`): second F-key press lists the group, a number key selects from it, Ctrl+Offense adds grouped units. Open: multiplayer untouched |
| HUD group strip | `[Gameplay] GroupStrip` | Drawing, counts and F1 select seen 2026-12-16 (`lcbench_groupcap`). Open: assigning with Ctrl+F1-F7, deaths, long names |
| Producer build badges | `[Gameplay] RtsProducerBadges` | Implemented, runtime qualification pending |
| Scavenger instant start | `[SinglePlayer] SmartScavengerPathing` | Implemented, runtime qualification pending |
| Seismic walker launch scale | `[SeismicWaveClass] walkerVelocityScale` | Implemented, runtime qualification pending |
| MultGMission spawn path guard |  | Implemented, patch sites verified; multiplayer repro pending |
| MachineGun cannon parameters | | Implemented, runtime qualification pending |
| Launcher salvo and shot variance | | Implemented, live-tested (salvo, kill switch); spread visual pending |
| Sniper kill credit on local craft | `[Fixes] SniperKillCredit` | Implemented, live test pending |
| Tugs pick up piloted craft | `[Gameplay] TugPiloted` | Implemented, unit tested; not live-tested |
| Tuggable buildings | `[BuildingClass] tuggable` | Implemented; network-game gate unit tested, not live-tested |
| Remote pose hold | `OpenShimHoldRemotePose` | Implemented, not live-tested |
| MP match modifiers | `[Network] MpScrapMultiplier` | Implemented, not live-tested |
| Master volume and mono audio | `[Audio] MasterVolume` | 50%, 0% and Mono pass 2026-12-16 (`lcbench_audio`). Open: changing them live in Options, music and videos, Wine/Proton |

## Other gaps

- Multiplayer sun loss (#1391): one long match with many kills, reading the `[SUNWATCH]` lines.
- Discord log upload refusals (#1460): next real upload; the log now says why.
- Seen on GOG only: most rows in `Docs/LIVE_TEST_LOG.md`. A Steam pass before a release covers startup, options, one mission and one save.
- Campaign Reimagined with the new subtitles (step 11), and water, waterfalls and the Comet model in their missions.

## Merge order once tests pass

#900, then #903, then #907 (each is stacked on the one before). #901, then #902.
