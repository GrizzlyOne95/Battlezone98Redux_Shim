# Discord Rich Presence in BZR-OpenShim

Detailed Discord status for Battlezone 98 Redux: the mission or map, planet,
vehicle and faction, Workshop mod, elapsed mission time and multiplayer
player count. Issue: #1366. This doc records what stock BZR actually does,
what was verified in the engine sources behind the first draft of this
scope (2026-11-17, unmerged), and the design as built.

## 1. Stock BZR has no Discord RPC

Verified 2026-12-13 against the GOG install (`battlezone98redux.exe`,
Redux 2.2.301) and the private source corpus:

- The exe contains **zero** occurrences of `discord`, `discord-ipc`,
  `SET_ACTIVITY` or `discord-rpc`, and imports no Discord DLL. Its only
  `RichPresence` string is the Steam callback type
  `CCallback@VcNetFriendsSteam@@UGameRichPresenceJoinRequested_t`.
- Presence in stock is **Steam** (`ISteamFriends::SetRichPresence` in
  `steam_api.dll`; the game-side class is `cNetFriendsSteam`) and
  **Galaxy** (`Galaxy.dll`/`GalaxyPeer.dll`). OpenShim already reuses the
  Steam keys for its tunnel join (`Docs/STEAM_TUNNEL.md`).
- `Battlezone_Source\BZ1\Redux\Raw .C` has no Discord code; the only
  presence class is `cNetFriendsSteam`.
- There is no official BZR Discord application whose id or art could be
  reused.

Discord still shows "Playing Battlezone 98 Redux" through its own automatic
game detection (running process matched against its known-games database
when activity sharing is on). That path carries only the game name — no
state/details lines, elapsed timer, custom art or party size — and no
per-mission information can enter it.

## 2. Approach: raw IPC pipe, no SDK DLL

- Transport is Discord's local IPC named pipe
  (`\\.\pipe\discord-ipc-0` … `-9`), opcode 0 handshake
  (`{"v":1,"client_id":…}`), opcode 1 `SET_ACTIVITY` frames. This is the
  wire format the archived `discord-rpc` library wrapped; shipping the
  GameSDK/Social SDK instead would mean a 32-bit Discord DLL plus its
  overlay hooks inside the game process, against the repo guardrails
  (system DLLs stay delay-loaded; no extra shipped/native-loaded DLLs
  without an import check).
- One worker thread (`src/engine/discord_ipc.cpp`) owns the pipe with
  overlapped I/O and timeouts: reconnect backoff 15 s when Discord is
  absent, drain + PING/PONG replies while idle, best-effort clear-activity
  on shutdown. Discord's limit is 5 `SET_ACTIVITY` per 20 s, so sends are
  gated to ≥5 s and coalesced to the latest snapshot
  (`DiscordPresencePolicy::RateGateAllows`).
- The game thread only publishes snapshots
  (`src/patches/discord_presence.cpp`): the `BzrSetRunningHook` mission
  seam both ways (the house `*NotifyMissionRunStateChanged` pattern in
  `lifecycle_seams.cpp`) plus a 1 Hz sample from the render-frame tick
  list in `bzr_hooks.cpp`. **No new detour, no new `patches.json` row, no
  engine writes.** Publishing is deduped by snapshot equality, so the
  steady state costs one compare per second.
- Windows: the pipe works directly. Linux/Proton: only when a Wine IPC
  bridge is present (newer Proton integrations or a
  `wine-discord-ipc-bridge`-style daemon); without one the pipe open fails
  and the feature stays silent, exactly as a stock game's SDK would.

## 3. Data sources (verified against `origin/main`)

| Field | Source | Notes / corrections to the 2026-11-17 draft |
| :--- | :--- | :--- |
| In mission | `Hooks::TryReadBzrRunState()` == `kBzrRunStateStarted` (5), `src/patches/lifecycle_seams.cpp` | Draft correct. |
| Mission transitions | `BzrSetRunningHook` notify lines | Add next to `NotifyExuMissionSimulationState`. |
| Paused | `IsPauseMenuOpen()` (`include/game_state.h`) | Appends `(Paused)` to the state line. |
| Loading | `ReadShellUiState()` screen type `0x17` (`kScreenTypeLoading`) | Draft correct. |
| SP vs MP | `Hooks::IsSinglePlayerSession()` (`game_object_helpers.cpp`) | Draft's `netId==0` shorthand is **wrong**: the live predicate also requires the network-game byte clear / no session, and fails closed to "network". Use the function. |
| Map stem | `QueuedLoadNameBuffer` (`0x00915540`, 16 chars), fallback `QueuedLoadPathBuffer` (`0x00945708`) | Career-stats pattern: refuse the `"auto"` autosave stem. |
| Friendly mission name | `LobbyBriefingPolicy::FindCampaignEntry()` → `missionName` from the campaign INI beside the map (`lobby_briefing.cpp` `FolderHoldingBzn` roots) | The draft's "parse the `.des`" guess is unnecessary; the parser and folder search already exist. Live-verified limitation: the lookup is a disk scan, so loose mod maps resolve but stock maps packed in `bzone.zfs` do not (the live misn01 run showed the stem). Same limitation as the lobby briefing's campaign look; a game-FS read fallback is a follow-up. |
| Planet | `PlanetEnvironment::LastTerrainWorldCode()` (`planet_environment_core.h` codes `mn ma ve io eu ti ga ac el`) | Display names: Moon, Mars, Venus, Io, Europa, Titan, Ganymede, Achilles, Elysium. No `planet_earth` in stock worlds. |
| Vehicle ODF | `GetPlayerHandle` (engine_addresses row) → `GameObjectFromHandleGog()` → `Hooks::TryGetCraftOdfName()` (`engine_flames.cpp`) | Draft cited `odf_helpers.cpp`; the reader lives in `engine_flames.cpp` and is declared in `bzr_hooks_internal.h`. Handle→object must use `GameObjectFromHandleGog` (arena + generation round-trip), never call the old `GetObjByHandle` address. |
| Vehicle display name | `.inf` header (`DatabasePolicy::ParseInfHeader`) else ODF `unitName`, via `UnitCaption` | Draft's hard-coded table used **BZ2** names/prefixes (`ivtank` "Grizzly"). BZ1 Redux stock prefixes are `av/sv/bv/cv` (e.g. `avtank`, whose ODF `unitName` is just `"Tank"` — the `.inf` model is the useful caption). |
| On foot | `Hooks::TryGetCraftClassLabel()` == `"person"` | State line reads `On Foot` instead of "Piloting Pilot". |
| Faction | ODF prefix `av`=NSDF, `sv`=CCA, `bv`=Black Dogs, `cv`=CRA | Pilots and mod-only prefixes claim no faction. |
| Workshop mod | Ancestors of the queued `.bzn` path: `mods\<seg>`, `packaged_mods\<seg>`, `addon\<seg>`, `…\workshop\content\301650\<id>` | Same mod-root rule as `mod_subfolders.cpp`. Steam app id is 301650; item `3686673790` displays as "Campaign Reimagined" (the id `global_cr_assets.cpp` uses). |
| Elapsed time | Wall-clock anchor at mission entry | Draft cited `FnGetGameTime 0x00822D60`: that address is the **TimeStep getter** (0x00822D80 is `GetGameTime`). A wall-clock Unix anchor is what Discord's `timestamps.start` wants and is pause/speed-proof. |
| Party size | `Net::NextPlayer` walk (cap 64, SEH) | Max is the stock 8-player lobby ceiling; the party is omitted if the walk exceeds it. No lobby-limit field is readable in-mission, so a host-set smaller limit shows as `/8` (cosmetic only). No `secrets`/Join in v1. |

Presence examples (state | details):

- Menu: `In Menus` | `Battlezone 98 Redux`
- SP campaign: `Piloting GRIZZLY (NSDF)` | `Welcome to Mars`
- SP custom map from CR: `Piloting <unit> (<faction>)` |
  `<stem> (<planet>) - Campaign Reimagined`
- MP: `Piloting <unit> (<faction>)` | `<stem> (<planet>)`, party `[n, 8]`,
  elapsed timer running

Art keys are named only for known worlds/factions (`planet_ma`,
`faction_nsdf`, …); an unknown key would render nothing and mislead.

## 4. Configuration

```ini
[Discord]
Enabled = 0            ; default off; ini ships conservative
ApplicationId =        ; Developer Portal client id (17-20 digits)
ShowVehicle = 1
ShowMission = 1
ShowTime = 1
ShowParty = 1
```

These keys are ini-only (like `[Diagnostics]`): the Options-UI registry and
its localization/stock tables key rows by bare key name, and `Enabled`
already belongs to `[AutoSave] Enabled`. Adding Options rows would need a
renamed key; that is a deliberate follow-up, not v1.

## 5. Blocker: the Discord Developer Portal application

The app name shown behind the status and every art key belong to a
Developer Portal application. The project owner must create one (suggested
name: *Battlezone 98 Redux*), upload `planet_<code>` (9) and
`faction_<name>` (4) art, and put its client id in `openshim.ini`. The
shim ships dormant (no/invalid id ⇒ the worker never starts, one log
line), so the code can land before the app exists. While RPC is active,
Discord shows this app instead of its auto-detected BZR entry — the same
tradeoff every RPC game makes.

Until a real app id exists, the transport is verified against a mock IPC
pipe server (handshake acceptance, `SET_ACTIVITY` frames, clear on
shutdown) in a live GOG run.

## 6. Follow-ups considered and deferred

- **Join Game / Ask to Join**: needs `secrets.match_secret` plus a join
  request path into the lobby (the Steam tunnel already solved the lobby
  half for Steam presence; Discord's pipe join callback would need its own
  `LobbyOnRichPresenceJoinRequested`-style plumbing). Also needs lobby data
  a joiner can act on without trusting the inviter's presence.
- **Options-UI rows**: rename the ini keys for global uniqueness first.
- **Buttons**: `activity.buttons` with a URL (store page / community
  Discord) is cheap once an app exists; deliberately not in v1 so the
  shipped status never points anywhere surprising by default.
- **Proton**: test with a bridge daemon on Linux; nothing to change in the
  Win32 pipe client.
