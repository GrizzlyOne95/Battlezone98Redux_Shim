# Release-stress coverage manifest

Every `Docs/ACTIVE_PATCHES.md` row and every `scripts/patches.json` `patches[]` entry declares here how the release stress run covers it. `scripts/check_stress_coverage.py` (CTest `stress_coverage_manifest_check`) fails on a missing row, a stale row, a malformed value or `none:` without a reason. **A new feature or patch adds its row in the same PR** (issue #1120).

Coverage values:

- `stress:<kind>`: exercised by the default plan (`reverse_engineering/mode_stress_default.plan`) or `Run-BZRModeStress.ps1`. Kinds: `patch-status` (per-patch applied/failed `[PATCH-STATUS]` check), `mission`, `ia`, `mp_host`, `shell` (plan step kinds), `ui-click` (click-through of an OpenShim shell UI screen).
- `manual:<section>`: covered by a manual step under that heading of `Docs/RELEASE_QUALIFICATION.md`.
- `none:<reason>`: nothing exercises it today; say why.

A `stress:mission`/`mp_host` claim means the feature's code path runs on a default-on load or session in that step, not that the step asserts its result. `ui-click` and `patch-status` rows describe checks being added by separate PRs.

## ACTIVE_PATCHES rows

Key = first cell of the row up to its first ` (`.

| Key | Coverage |
| --- | --- |
| ASCII BZN comma-decimal reader | stress:mission |
| Multiplayer OpenShim version handshake | manual:Multiplayer |
| Per-faction construction blobs and faction engine flames | stress:mission |
| Ally lock survives UI rebuild | stress:mp_host |
| AI stranded credit | stress:mission |
| GiveWeapon nil clears the selected bit | none:needs a mission script calling GiveWeapon(nil); no stress mission does |
| Build menu team colour clamp | none:needs opening the build menu; the plan never drives in-game UI |
| Lua `ObjectiveObjects()` iterator | none:only runs if a plan mission script calls ObjectiveObjects; not verified |
| Handle sequence check | stress:mission |
| OpenShim UI images in `openshim\ui` | stress:shell |
| IPv4-only matchmaking lookup | manual:Multiplayer |
| Perceived-team targeting | stress:mission |
| ASCII save float precision | none:the plan never saves a game |
| Lua callback alert deferral | stress:mission |
| CLI multi-parameter / `shellmap:<W>,<H>` parser repair | none:stress launches with a fixed command line, no shellmap argument |
| Unit loadouts M1 | none:default off and the stress config does not enable it |
| Producer rally points | none:needs a player issuing a rally command; plan has no input |
| Single-player player paint | none:needs the Options row and a paint selection; plan has no input |
| Auto-group new units | none:needs player-built units; plan has no input |
| Extended unit cap | none:needs the cap reached; plan has no input |
| Group member list | none:needs in-game UI interaction; plan has no input |
| HUD group strip | none:needs groups assigned in game; plan has no input |
| Weapon-mount transform getters | none:only called by scripts that use the EXU getters; no stress mission does |
| RTS command extras, every option off by default | none:every option is off and the plan has no input |
| Producer build badges | none:default off and the stress config does not enable it |
| Scavenger instant start | none:default off; needs a scavenger built in game |
| Seismic walker launch scale | none:needs a seismic walker firing; plan has no input |
| Tracked vehicle class | none:needs a tracked-class ODF in a loaded mission; none in the plan |
| Daywrecker fall-on-spawn | none:needs a daywrecker fired; plan has no input |
| Daywrecker drop rate | none:needs a daywrecker fired; plan has no input |
| Daywrecker AI defence | none:default off; needs a daywrecker attack |
| MachineGun cannon parameters | none:needs a modded machinegun ODF firing; none in the plan |
| Howitzer attack approach | none:default off; needs a howitzer attack order |
| Sniper kill credit on local craft | none:needs a sniper kill; plan has no input |
| Splinter payload kept local | none:needs a splinter weapon fired; plan has no input |
| Walker free-turning head | none:needs the player in a walker; plan has no input |
| Mobile repair unit class | none:default off; needs an MRU ODF in a loaded mission |
| Remote pose hold | manual:Multiplayer |
| Lobby briefing overlay | stress:mp_host |
| Stock campaign reset | stress:ui-click |
| Database screen | stress:ui-click |
| Crash logger coverage and default minidumps | none:the stress run detects crashes via new .dmp files but does not trigger one |
| Render-sync vtable guard | stress:mission |

## patches.json patches

| Key | Coverage |
| --- | --- |
| Campaign Manifest ID | stress:patch-status |
| Map Description Bounds Guard | stress:patch-status |
| Custom Planet Video Playback | stress:patch-status |
| P2P Reliable Send Backlog | stress:patch-status |
| Sync Join Default On | stress:patch-status |
| P2P Reliable First Retry | stress:patch-status |
| P2P Reliable Retry Interval | stress:patch-status |
| P2P Early Unreliable Drop Log | stress:patch-status |
| P2P Early NAK Accept | stress:patch-status |
| P2P Early Unreliable Deliver | stress:patch-status |
| World Builder Save Destination Dialog | stress:patch-status |
| HUD 2D Depth Floor Margin | stress:patch-status |
| ASCII Save Float Precision | stress:patch-status |
| ASCII Save Double Precision | stress:patch-status |
| SinglePlayerUI Load Button Stray SetLayer | stress:patch-status |
| Fullscreen Video Overlay Layer MainScreen | stress:patch-status |
| Fullscreen Video Overlay Layer MissionSuccess | stress:patch-status |
| Fullscreen Video Overlay Layer SinglePlayer | stress:patch-status |
| Fullscreen Video Layer MainScreen Intro | stress:patch-status |
| Fullscreen Video Layer MainScreen Credits | stress:patch-status |
| Fullscreen Video Layer SinglePlayer TRO Intro | stress:patch-status |
| Fullscreen Video Layer MissionSuccess Credits | stress:patch-status |
| Fullscreen Video Layer MissionSuccess Outro 1 | stress:patch-status |
| Fullscreen Video Layer MissionSuccess Outro 2 | stress:patch-status |
| Fullscreen Video Layer MissionSuccess Outro 3 | stress:patch-status |
| GameObject Handle Stale Slot Guard | stress:patch-status |
| ODF UseItem Hook | stress:patch-status |
| ODF GetItemSize Hook | stress:patch-status |
| ODF UnlockItem Hook | stress:patch-status |
| Editor World Map Resource Lifetime Guard | stress:patch-status |
| Map List Rewrite for Hop-Fix 1/3 | stress:patch-status |
| Map List Rewrite for Hop-Fix 2/3 | stress:patch-status |
| Map List Rewrite for Hop-Fix 3/3 | stress:patch-status |
| HoverCraft Engine Flame Emit Hook 1/2 | stress:patch-status |
| HoverCraft Engine Flame Emit Hook 2/2 | stress:patch-status |
| Redux Numeric Locale Compatibility Call | stress:patch-status |
| Redux TRN Binary Writer Mode | stress:patch-status |
| Redux TRN Canonical Fwrite Hook | stress:patch-status |
| Redux BZN Comma Decimal Float Read | stress:patch-status |
| Redux BZN Comma Decimal Double Read | stress:patch-status |
| Pilot Carrier Null Guard | stress:patch-status |
| Pilot Carrier Weapon Null Guard | stress:patch-status |
| LensFlare MaterialManager Guard 1/2 | stress:patch-status |
| LensFlare MaterialManager Guard 2/2 | stress:patch-status |
| LensFlare Exit Destructor Skip | stress:patch-status |
| Person Sniper Scan Weapon Null Guard | stress:patch-status |
| Scavenger Process Scrap Position Guard | stress:patch-status |
| Shell Casings Cannon Shot Call | stress:patch-status |
| Shell Casings MachineGun Shot Call | stress:patch-status |
| Path Block Faces BlockCells Hook | stress:patch-status |
| Producer Rally Ground Command Hook | stress:patch-status |
| Producer Rally Object Command Hook | stress:patch-status |
| Co-op Production Team AddScrap Hook | stress:patch-status |
| Co-op Production Team SetScrap Hook | stress:patch-status |
| Co-op Production Team AddMaxScrap Hook | stress:patch-status |
| Co-op Production Team AddPilot Hook | stress:patch-status |
| Co-op Production Team AddMaxPilot Hook | stress:patch-status |
| Producer Rally Broadcast Command Hook | stress:patch-status |
| RTS Markers Object Command Hook | stress:patch-status |
| Deferred Modable Rebuild Main Store | stress:patch-status |
| Deferred Modable Rebuild Main Gate | stress:patch-status |
| Deferred Modable Rebuild IA Store | stress:patch-status |
| Deferred Modable Rebuild IA Gate | stress:patch-status |
| Deferred Modable Rebuild MP Store | stress:patch-status |
| Deferred Modable Rebuild MP Gate | stress:patch-status |
| Deferred Modable Rebuild List Store | stress:patch-status |
| Deferred Modable Rebuild List Gate | stress:patch-status |
| Deferred Modable Rebuild Campaign Store | stress:patch-status |
| Deferred Modable Rebuild Campaign Gate | stress:patch-status |
| Deferred Modable Rebuild Mission Mount Call | stress:patch-status |
| Deferred Modable Rebuild MP Room Mount Call | stress:patch-status |
| HoverCraft Turbo Sound Stop Guard | stress:patch-status |
| HoverCraft Nacelle Array Cap | stress:patch-status |
| Neutral Attack Order Target Hook | stress:patch-status |
| AIP Prereq Name Resolve Probe | stress:patch-status |
| AIP Prereq Name Resolve Probe Force Matching | stress:patch-status |
| AIP Prereq Name Resolve Probe Building Matching | stress:patch-status |
| AI Multi Producer Maker Collect | stress:patch-status |
| AI Multi Producer Maker Apply | stress:patch-status |
| Lobby Drop Keeps Match Local | stress:patch-status |
| Lobby Drop Keeps Match Remote | stress:patch-status |
| Lobby Drop Keeps Match Ping | stress:patch-status |
| Ally Lock Survives UI Rebuild | stress:patch-status |
| TRO Banner Mode Refresh 1/2 | stress:patch-status |
| TRO Banner Mode Refresh 2/2 | stress:patch-status |
