# Release-stress coverage manifest

Every `Docs/ACTIVE_PATCHES.md` row and every `scripts/patches.json` `patches[]` entry declares here how the release stress run covers it. `scripts/check_stress_coverage.py` (CTest `stress_coverage_manifest_check`) fails on a missing row, a stale row, a malformed value or `none:` without a reason. **A new feature or patch adds its row in the same PR** (issue #1120).

Coverage values:

- `assert:<check>`: the stress run checks this feature's result and fails when it is wrong. Checks: `api-check` (plan step `luacheck`: a check mission's own Lua prints `[<tag>] ... PASS` lines, and the step fails as FAIL-CHECK without one or as FAIL-LOG on a FAIL or Lua error line; for script APIs such as EXU's, whose `tests/runtime` scripts print such lines), `flame-check` (per-ODF `[FLAME-CHECK]` lines: the sprite each faction flame draws, with faction jet flames turned on; it does not cover the construction blobs, which nothing exercises yet), `patch-status` (per-patch applied/failed `[PATCH-STATUS]` lines), `ui-click` (stock-routed click-through of an OpenShim shell screen, plan step `ui`).
- `smoke:<kind>`: the feature's code path runs during that plan step kind (`mission`, `ia`, `mp_host`, `shell`, `qsave`, `qload`, `display`) on a default-on load, so the run catches crashes, stalls and logged errors in it, but nothing checks its result. Prefer adding an `assert:` check when you touch the feature.
- `features:<kind>`: the feature is off by default and the features-on run (`mode_stress_features.plan` with `mode_stress_features.ini`) switches it on. `luacheck` and `ui` check a result (every craft and pilot boarded and painted, 40 objective markers set, the clicked screen or saved paint); the other kinds only catch crashes, stalls and logged errors.
- `manual:<section>`: covered by a manual step under that heading of `Docs/RELEASE_QUALIFICATION.md`.
- `none:<reason>`: nothing exercises it today; say why.


## ACTIVE_PATCHES rows

Key = first cell of the row up to its first ` (`.

| Key | Coverage |
| --- | --- |
| Small stock fixes | none:each needs a map, save or data file that breaks stock; test_missions/lcbench_stockbugs covers the reachable ones, the patch rows are asserted below |
| Save side data | none:needs a unit under a MAS Grenade or script objective text; test_missions/lcbench_stockbugs covers it |
| Simulation fixes held by the session gate | none:the two options are off in the stress config; lcbench_stockbugs/aiplan.lua covers #1839 |
| Nearest armory pods, off by default | none:needs two armories and a damaged unit; test_missions/lcbench_stockbugs/armory.lua covers it |
| Idle scavenger side-step | none:needs an idle scavenger parked in the player's driving line; plan has no input |
| SetAIControl mid-mission | none:no stress mission changes SetAIControl after it starts |
| Script and ODF crash guards | none:only a script or ODF that crashes stock reaches them |
| Current health of other players' buildings | none:needs a second player and a damaged building; coopflow/scenarios/coop-building-sync.ps1 covers it |
| Private chat line bounds | none:needs a second player who sends a private line over 99 characters; Run-BZRMpBugs.ps1 -Case PrivateChat covers it |
| Missing-asset and missing-path crash guards | none:only an order or ODF that crashes stock reaches them |
| Mesh parts with no bone assignments | none:only a mesh that crashes stock reaches it |
| Run Benchmark | none:shell button only; the stress run never presses it |
| Graphics quality presets | features:ui |
| Game speed | none:default 1.0 (inert) and the stress config does not set GameSpeed |
| VSync | none:key absent by default (Ogre.cfg untouched) and the stress config does not set VSync |
| Frame limit | none:default 0 (off: pass-through hook) and the stress config does not set FrameLimit |
| ASCII BZN comma-decimal reader | smoke:mission |
| Multiplayer OpenShim version handshake | manual:Multiplayer |
| Per-faction construction blobs and faction engine flames | assert:flame-check |
| Ally lock survives UI rebuild | smoke:mp_host |
| AI stranded credit | smoke:mission |
| AI credit total resync | features:mission |
| bzfree cheat is free for the player only | none:the plan types no cheats; Docs/live_tests/2026-12-28-bzfree-ai-stall.md covers it |
| GiveWeapon nil clears the selected bit | none:needs a mission script calling GiveWeapon(nil); no stress mission does |
| PathSpawn load state | none:needs a savegame load of a mission whose class creates a PathSpawn; the plan has none |
| Turret attack and Armory launch guards | none:needs a turret attack group whose leader is between two tasks, or a scripted Armory launch without a place |
| Galaxy.dll resend guard | none:needs the local Galaxy helper to reset the connection during startup; the plan has no such helper |
| Hunt task dead team slot guard | none:needs a team slot left on a destroyed object when an AI unit picks a place to hunt |
| FollowTask null-weapon guard | none:needs a follower whose weapons are all masked off; no stress mission does |
| Build menu team colour clamp | none:needs opening the build menu; the plan never drives in-game UI |
| Objective marker limit | features:luacheck |
| Weapon mine height | none:changes which target an Arc Mine picks, not load; checked by lcbench_weaponmine |
| Lua `ObjectiveObjects()` iterator | none:only runs if a plan mission script calls ObjectiveObjects; not verified |
| Handle sequence check | smoke:mission |
| OpenShim UI images in `openshim\ui` | smoke:shell |
| TRO 1.3 parity: `[CraftClass] cloakOnSound`/`cloakOffSound` and Black Dog / CRA mission screens | assert:patch-status |
| IPv4-only matchmaking lookup | manual:Multiplayer |
| Perceived-team targeting | smoke:mission |
| Mouse wheel scrolls mission lists | none:needs a wheel scroll over a shell mission list; the ui step clicks but never scrolls |
| Legacy 1.5 HUD | none:LegacyHud defaults off and the stress plan does not set it |
| Legacy | none:part of LegacyHud, which defaults off and the stress plan does not set |
| ASCII save float precision | none:the plan never saves a game |
| Lua callback alert deferral | smoke:mission |
| Lua argument guards | smoke:mission |
| DeleteObject object info | smoke:mission |
| Kicked-player DeletePlayer | none:needs a second client kicked in a network game; the stress plan is single-client (coopflow kick-event.ps1 covers it) |
| Armory powerup targeting | none:the plan launches no powerup from an Armory on another team |
| CLI multi-parameter / `shellmap:<W>,<H>` parser repair | none:stress launches with a fixed command line, no shellmap argument |
| Unit loadouts M1 | features:mission |
| Producer rally points | none:needs a player issuing a rally command; plan has no input |
| Single-player player paint | features:luacheck |
| Auto-group new units | none:needs player-built units; plan has no input |
| Extended unit cap | none:needs the cap reached; plan has no input |
| Extended building cap | none:off by default; needs a full structure range; plan has no input |
| Team regeneration | features:mission |
| Pod wait fix | features:mission |
| Group member list | none:needs in-game UI interaction; plan has no input |
| HUD group strip | features:luacheck |
| Weapon-mount transform getters | none:only called by scripts that use the EXU getters; no stress mission does |
| RTS command extras, every option off by default | features:mission |
| Producer build badges | features:mission |
| Scavenger instant start | features:mission |
| Seismic walker launch scale | none:needs a seismic walker firing; plan has no input |
| Tracked vehicle class | none:needs a tracked-class ODF in a loaded mission; none in the plan |
| Daywrecker fall-on-spawn | none:needs a daywrecker fired; plan has no input |
| Daywrecker drop rate | none:needs a daywrecker fired; plan has no input |
| Daywrecker AI defence | features:mission |
| ChargeGun salvo crash guard | none:needs a modded chargegun ODF with an empty salvo stage; none in the plan |
| TRN clouds in front of the sky planets | smoke:mission |
| MultGMission spawn path guard | none:needs a multG* map without a teamNa path in a network game; none in the plan |
| MachineGun cannon parameters | none:needs a modded machinegun ODF firing; none in the plan |
| Launcher salvo and shot variance | none:needs a modded launcher ODF firing; none in the plan |
| Legacy cliff avoidance | features:mission |
| Howitzer attack approach | features:mission |
| Sniper kill credit on local craft | none:needs a sniper kill; plan has no input |
| Splinter payload kept local | none:needs a splinter weapon fired; plan has no input |
| Walker free-turning head | none:needs the player in a walker; plan has no input |
| Mobile repair unit class | features:mission |
| Tech building class | none:needs a techbuilding ODF and a requireName-gated ODF in a loaded mission; none in the plan |
| Cloak weapon class | none:needs a weapon ODF with classLabel = cloak mounted and fired in a loaded mission; none in the plan |
| Tugs pick up piloted craft | features:mission |
| FPS-style pilot aiming | none:needs the player on foot moving the mouse; plan has no input |
| Craft lights | none:display only, needs an eye on an empty craft; the plan cannot see lights |
| Tuggable buildings | none:needs a tuggable ODF and a tug pickup in a loaded mission; none in the plan |
| Remote pose hold | manual:Multiplayer |
| Lobby briefing overlay | smoke:mp_host |
| MP match modifiers | smoke:mp_host |
| Native skirmish on stock strategy maps | smoke:ia |
| Stock campaign reset | assert:ui-click |
| Longer Load and Save lists | none:the plan opens neither the Load nor the Save screen |
| Database screen | assert:ui-click |
| Skirmish screen | assert:ui-click |
| Crash logger coverage and default minidumps | none:the stress run detects crashes via new .dmp files but does not trigger one |
| Boot stall log | none:only writes when boot draws no frame for 20 s |
| Blank ODF number defaults | smoke:mission |
| Building unblock without a stored area | smoke:mission |
| Render-sync vtable guard | smoke:mission |
| Failed-mesh retry limit | smoke:mission |
| Loading picture fallback | smoke:mission |
| 1998 intro film cockpit | none:default off, drawn in the cockpit view only; tested with private missions (LIVE_TEST_LOG 2026-12-25) |
| Satellite terrain style | none:default off, and the plan never enters satellite view |
| Camera shake setting | features:mission |
| Master volume and mono audio | features:mission |
| Keep sun on object teardown | smoke:mission |
| Skirmish map and ship info | assert:ui-click |
| Turret remote aim | manual:Multiplayer |

## patches.json patches

| Key | Coverage |
| --- | --- |
| Campaign Manifest ID | assert:patch-status |
| Map Description Bounds Guard | assert:patch-status |
| Custom Planet Video Playback | assert:patch-status |
| MultG Team Path Find Init | assert:patch-status |
| MultG Team Path Find Respawn | assert:patch-status |
| MultG Team Path Find Reset | assert:patch-status |
| Sky Cloud Layer Draw | assert:patch-status |
| P2P Reliable Send Backlog | assert:patch-status |
| Sync Join Default On | assert:patch-status |
| P2P Reliable First Retry | assert:patch-status |
| P2P Reliable Retry Interval | assert:patch-status |
| P2P Early Unreliable Drop Log | assert:patch-status |
| P2P Early NAK Accept | assert:patch-status |
| P2P Early Unreliable Deliver | assert:patch-status |
| World Builder Save Destination Dialog | assert:patch-status |
| HUD 2D Depth Floor Margin | assert:patch-status |
| ASCII Save Float Precision | assert:patch-status |
| ASCII Save Double Precision | assert:patch-status |
| SinglePlayerUI Load Button Stray SetLayer | assert:patch-status |
| Fullscreen Video Overlay Layer MainScreen | assert:patch-status |
| Fullscreen Video Overlay Layer MissionSuccess | assert:patch-status |
| Fullscreen Video Overlay Layer SinglePlayer | assert:patch-status |
| Fullscreen Video Layer MainScreen Intro | assert:patch-status |
| Fullscreen Video Layer MainScreen Credits | assert:patch-status |
| Fullscreen Video Layer SinglePlayer TRO Intro | assert:patch-status |
| Fullscreen Video Layer MissionSuccess Credits | assert:patch-status |
| Fullscreen Video Layer MissionSuccess Outro 1 | assert:patch-status |
| Fullscreen Video Layer MissionSuccess Outro 2 | assert:patch-status |
| Fullscreen Video Layer MissionSuccess Outro 3 | assert:patch-status |
| GameObject Handle Stale Slot Guard | assert:patch-status |
| ODF UseItem Hook | assert:patch-status |
| ODF GetItemSize Hook | assert:patch-status |
| ODF UnlockItem Hook | assert:patch-status |
| Editor World Map Resource Lifetime Guard | assert:patch-status |
| Map List Rewrite for Hop-Fix 1/3 | assert:patch-status |
| Map List Rewrite for Hop-Fix 2/3 | assert:patch-status |
| Map List Rewrite for Hop-Fix 3/3 | assert:patch-status |
| HoverCraft Engine Flame Emit Hook 1/2 | assert:patch-status |
| HoverCraft Engine Flame Emit Hook 2/2 | assert:patch-status |
| Redux Numeric Locale Compatibility Call | assert:patch-status |
| Redux TRN Binary Writer Mode | assert:patch-status |
| Redux TRN Canonical Fwrite Hook | assert:patch-status |
| Redux BZN Comma Decimal Float Read | assert:patch-status |
| Redux BZN Comma Decimal Double Read | assert:patch-status |
| Pilot Carrier Null Guard | assert:patch-status |
| Pilot Carrier Weapon Null Guard | assert:patch-status |
| LensFlare MaterialManager Guard 1/2 | assert:patch-status |
| LensFlare MaterialManager Guard 2/2 | assert:patch-status |
| LensFlare Exit Destructor Skip | assert:patch-status |
| Person Sniper Scan Weapon Null Guard | assert:patch-status |
| Patrol Missing AI Guard | assert:patch-status |
| Unknown Weapon Powerup Name Guard | assert:patch-status |
| Unknown Weapon Armory Guard | assert:patch-status |
| Pickup Missing Path Guard | assert:patch-status |
| Dispenser Missing Payload Guard | assert:patch-status |
| Weapon Mine Missing Weapon Build Guard | assert:patch-status |
| Weapon Mine Missing Weapon Arm Guard | assert:patch-status |
| Weapon Mine Missing Weapon Simulate Guard | assert:patch-status |
| Weapon Mine Missing Weapon Remove Guard | assert:patch-status |
| Weapon Missing Ordnance Simulate Guard | assert:patch-status |
| AI Fire Control Missing Ordnance Guard | assert:patch-status |
| Ballistic Aim Missing Ordnance Guard | assert:patch-status |
| Late SetAIControl Guard | assert:patch-status |
| AI Control Toggle Tick | assert:patch-status |
| AI Control Toggle Query Lua | assert:patch-status |
| AI Control Toggle Query Removal | assert:patch-status |
| Inst4X Mission Defaults Default Build | assert:patch-status |
| Inst4X Mission Defaults Named Build | assert:patch-status |
| Black Dog 8 Missing APC Guard | assert:patch-status |
| Turret Tank Attack Missing Target Guard | assert:patch-status |
| Queued Hull Voice Player Guard | assert:patch-status |
| Music Stream Reuse | assert:patch-status |
| ODF Cache Name Length | assert:patch-status |
| Sprite Table Name Width Full | assert:patch-status |
| Sprite Table Name Width Short | assert:patch-status |
| Sprite Table Long Line | assert:patch-status |
| Object Label Save Length | assert:patch-status |
| Missing Debriefing Text | assert:patch-status |
| ODF Block Comment End | assert:patch-status |
| Map Time Decimal | assert:patch-status |
| AIP Comment At End Of File | assert:patch-status |
| Save Side Data Mission Save | assert:patch-status |
| Save Side Data Normal Save | assert:patch-status |
| Save Side Data Load | assert:patch-status |
| Objective Text Panel Load | assert:patch-status |
| Objective Text Script Add | assert:patch-status |
| AI Control Toggle Mission Reset | assert:patch-status |
| Scavenger Process Scrap Position Guard | assert:patch-status |
| Shell Casings Cannon Shot Call | assert:patch-status |
| Shell Casings MachineGun Shot Call | assert:patch-status |
| Path Block Faces BlockCells Hook | assert:patch-status |
| Producer Rally Ground Command Hook | assert:patch-status |
| Producer Rally Object Command Hook | assert:patch-status |
| Co-op Production Team AddScrap Hook | assert:patch-status |
| Co-op Production Team SetScrap Hook | assert:patch-status |
| Co-op Production Team AddMaxScrap Hook | assert:patch-status |
| Co-op Production Team AddPilot Hook | assert:patch-status |
| Co-op Production Team AddMaxPilot Hook | assert:patch-status |
| Producer Rally Broadcast Command Hook | assert:patch-status |
| RTS Markers Object Command Hook | assert:patch-status |
| Deferred Modable Rebuild Main Store | assert:patch-status |
| Deferred Modable Rebuild Main Gate | assert:patch-status |
| Deferred Modable Rebuild IA Store | assert:patch-status |
| Deferred Modable Rebuild IA Gate | assert:patch-status |
| Deferred Modable Rebuild MP Store | assert:patch-status |
| Deferred Modable Rebuild MP Gate | assert:patch-status |
| Deferred Modable Rebuild List Store | assert:patch-status |
| Deferred Modable Rebuild List Gate | assert:patch-status |
| Deferred Modable Rebuild Campaign Store | assert:patch-status |
| Deferred Modable Rebuild Campaign Gate | assert:patch-status |
| Deferred Modable Rebuild Mission Mount Call | assert:patch-status |
| Deferred Modable Rebuild MP Room Mount Call | assert:patch-status |
| HoverCraft Turbo Sound Stop Guard | assert:patch-status |
| HoverCraft Nacelle Array Cap | assert:patch-status |
| Neutral Attack Order Target Hook | assert:patch-status |
| AIP Prereq Name Resolve Probe | assert:patch-status |
| AIP Prereq Name Resolve Probe Force Matching | assert:patch-status |
| AIP Prereq Name Resolve Probe Building Matching | assert:patch-status |
| AI Multi Producer Maker Collect | assert:patch-status |
| AI Multi Producer Maker Apply | assert:patch-status |
| Lobby Drop Keeps Match Local | assert:patch-status |
| Lobby Drop Keeps Match Remote | assert:patch-status |
| Lobby Drop Keeps Match Ping | assert:patch-status |
| Ally Lock Survives UI Rebuild | assert:patch-status |
| TRO Banner Mode Refresh 1/2 | assert:patch-status |
| TRO Banner Mode Refresh 2/2 | assert:patch-status |
