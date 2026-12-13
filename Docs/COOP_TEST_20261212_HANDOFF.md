# Co-op test night 2026-12-12: handoff for unstarted items

Source: live 2-player CR co-op session (host on DX11, guest on Steam 1.0.0.93). Each item below has not been
started. The numbers match the original report list. Items already handled are listed at the end so nobody
redoes them.

## Ground rules
- Repos: OpenShim `GrizzlyOne95/Battlezone98Redux_Shim` (this repo), Campaign Reimagined (CR)
  `GrizzlyOne95/Battlezone98Redux_CampaignReimagined`, checked out at `Documents\GIT\Campaign-Reimagined`.
- Read `AGENTS.md` in each repo first. Work in a worktree per item, cut from `origin/main`. OpenShim worktrees
  need the Ogre `_work` junction (see AGENTS.md).
- New gameplay behaviour ships off by default and gated off in MP unless the item says co-op. Display-only aids
  may run in MP when they only show what the player already knows.
- One PR per item. Say in each PR what was and was not live-tested.
- Host logs from the session: `C:\Program Files (x86)\Steam\steamapps\common\Battlezone 98 Redux\logs\`
  (written 2026-12-12 ~20:08, overwritten by the next launch: copy them first). The guest bundle has been
  extracted already; ask the user for it if you need the guest side.

## OpenShim items

### #2 `openshim_team_off.dds` fails to load on D3D9: ~3000 exceptions per session
- Guest (D3D9, because of #1) logged `OGRE EXCEPTION(7): Unable to load texture from openshim_team_off.dds :Unknown
  error. in D3D9Texture::_loadNormTex` every frame from mission start (BZOgreLogfile 3026 times).
- The file `resources/renderer/enhanced/openshim_team_off.dds` is 192 bytes: a valid 4x4 A8R8G8B8 header,
  mipCount 1, caps 0x1000. It is bound as `teamMap` in every `OSE_BaseIBLHigh*` pass of
  `openshim_stock_bzbase.import` (generator: `scripts/generate_stock_enhanced_base.py`, `scripts/build_sp_paint_masks.py`).
- Do first: reproduce on GOG with `Renderer=DX9` and the Enhanced profile, then find why D3DX rejects it (check the
  deployed bytes match the repo; try a 4x4 with a full mip chain or a non-zero pitch flag). Also stop the per-frame
  retry: a texture that failed once should not be loaded again every frame.
- Done: no `team_off` exceptions in a DX9 mission; a DX11 run unchanged.

### #3 Create Game filter dropdown: cannot scroll or arrow down to "CR Co-op"
- `src/patches/mp_map_filter_extras.cpp`, `TopUpFilterList`: the dropdown builds about 11 rows. Extra labels
  (5+ Players, Stock Maps, Stock BZ98/TRO, CR Co-op) are appended with `SelectlistSetItem` past the last row,
  relying on the engine's page arrows. In play the arrows are drawn, but neither scrolling nor the arrows reach
  the extra rows.
- Suspect: the select list's scroll range or row count is cached before the top-up. Find the selectlist field
  that bounds the scroll (`kSelectlistScrollOffset` = +0x150 is already known) and refresh it after the top-up,
  or rebuild the rows so all labels fit. Needs RE (Ghidra, in a subagent per repo rules) and a live check.
- Done: every filter entry reachable by mouse wheel and arrows; picking CR Co-op filters the list.

### #4 Map description drawn off the left edge while the filter dropdown is open
- Screenshot: with the filter open, the map description text renders starting left of x=0, outside its panel.
  It isn't caused by `Map Description Bounds Guard` (a length clamp only).
- Start by finding what moves the description element when the dropdown opens (same screen as #3; likely shared
  layout code in `mp_map_filter_extras.cpp` or the search-box insertion).
- Done: the description stays in its panel with the dropdown open or closed.

### #6 Lobby Briefing screen has no full background
- The MP lobby Briefing button (added in #1173, `include/lobby_briefing_policy.h`, `src/patches/bzr_hooks.cpp`)
  opens the briefing on a plain black background around the panels. It needs the same full background art as
  the stock briefing screen.
- Done: the lobby briefing shows the stock briefing backdrop at every resolution.

### #7 / #13 Global turbo and reticle range in CR co-op (needs a decision first)
- Both are `[SinglePlayer]` keys (`Turbo`, `SmartReticleRange`) applied offline only; the user expected them
  in CR co-op. Reticle range is local aim, so a per-player opt-in in co-op is fine. Global turbo changes the
  simulation, so it must be decided by the host or the mission (broadcast, every peer applies the same value)
  or it desyncs. EXU `SetReticleRange` from a mission already sets reticle range online.
- Ask the user to confirm: reticle range per player in co-op; turbo host-decided. Then gate on "CR co-op
  session" (see how Player Paint detects co-op maps, #1360) rather than all MP.

### #8 Guest sees the host's flags red although allied
- On the guest's screen the host's team flags render red; they should be blue (allied). The host sees the
  guest correctly. Look at the FlagDisplay hook (`[FLAG] Installed Redux FlagDisplay::Submit Ogre renderer hook`)
  and how it picks colour: it probably compares team numbers rather than `IsAlly` from the local player's view.
- Done: both players see each other's flags blue in CR co-op.

### #11 MP loading screen: move status text to the corners, add diagnostics
- Loading screen shows "Running" / "Connecting: 1 of 2" top-centre and a countdown ("90") bottom-centre, floating
  over the art. Move them into the frame corners and add diagnostics such as `Timeout: 60`, peers connected,
  and the current phase. Display-only.

### #14 SSAO / Cinematic Look turns ground fog orange (DX11 Enhanced)
- Host log: `[CinematicLook] world 'mn': Moon grade` with SSAO on (`[dx11-ssao]`, `[dx11-cinematic-look]`).
  Ground fog on Luna went orange after enabling them. Check whether the Moon grade warms low-luminance fog,
  or SSAO's AO term is applied to the fog colour. Toggle each separately on Luna to isolate.
- Done: fog keeps its colour with SSAO and Cinematic Look on.

### #15 First-chance access violation inside openshim.dll (host, survived)
- Host `logs\openshim_crash.log`: `2026-12-12 20:07:08 code=0xC0000005 eip=openshim.dll+0x0045A43E read=0xF8E82000`,
  stack through `openshim+0x110968`, `+0x114552`, `+0x10DBC9`, called from `battlezone98redux.exe+0x287365`.
- Symbolise against the 1.0.0.93 release PDB, find the over-read and fix it.

### #18 Feature: auto-share each player's target in co-op
- When a player targets an enemy, highlight that enemy for all teammates (as if pinged). Manual J ping
  is unchanged. Co-op only; rate-limit the net message (send on target change only).

### #20 Boot time (optional optimisation)
- Shim load to Top Screen: guest 7.6 s, host 11.1 s, so it isn't guest-specific. Both have a ~2 s gap at
  plugin init (host: between `OpenShim runtime loaded by BZLoader` and the `[BUILD]` line) and ~2 s in
  Modable/material parsing. Profile the plugin-init gap.

### #21 Local host tools refuse to start when `[Network] NoAuthLan` is off
- Host log: `[LAN-HOST] start failed: LAN helper missing; set [Network] NoAuthLan=1 to host in-game.`
  (`src/patches/lan_session.cpp` StartHost; button in `src/patches/lan_screen.cpp` `Start()`).
- Wanted: pressing Start with no helper turns `NoAuthLan` on (an explicit user action) and hosts in-game.
- Catch: `LanNoAuth::InstallIfPossible` (`lan_no_auth.cpp:212`) only installs when `Enabled()` is already true,
  and it is called from `community_key_auth.cpp:212/250` at startup. After writing the key at runtime you must
  call `InstallIfPossible(true-if-the-auth-hook-is-ready)` again, then StartHost with `inProcess=true`.
  Never overwrite other ini values.

## CR items

### #17 Host/guest objective markers blink on and off
- `Scripts/CRCoopComms.lua` `updateMarkers`: switches a teammate's marker on once, then re-applies it when
  EXU `IsObjectiveOn` reads false (each `MARKER_PERIOD`). Blinking means another writer clears it between checks.
- Hypothesis (unconfirmed): MP object sync from the craft's owner overwrites the objective flag on peers, so a
  Lua re-apply always loses. Confirm by logging `IsObjectiveOn` on a remote player's craft every frame. If
  confirmed, the fix is native: a local-only objective override in EXU/OpenShim, or a teammate marker drawn
  independently of the engine flag.
- Done: once on, a teammate marker stays on for that local player.

## Already handled (don't redo)
- #1 DX11 setting ignored on Steam: OpenShim #1361 merged (updater installs `early_addresses.ini`).
- #5 Player Lives "Infinite" overflow: label becomes "Inf": OpenShim #1363 merged.
- #9 Team strip through the PDA: CR #755 merged.
- #10 Eagle's Nest vehicle shows ",": CR #753 merged (16 MP vxt files in the four-field form).
- #12 Co-op difficulty follows the host: confirmed by design (`misn03cr.lua:1569`).
- #16 Eagle's Nest evac wing attacks the launch pad: CR #754 merged (evac wing does Goto "base"). Not play-tested.
- #19 Fighters attacking each other at the Eagle's Nest start: parked; the BZN and script check out.
- #22 Eagle's Nest APC arrives after the evacuation starts: CR #756 merged (evac waits for the wave-4 APC to die, cap 650 s). Not play-tested.
