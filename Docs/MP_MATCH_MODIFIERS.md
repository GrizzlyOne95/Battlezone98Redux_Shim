# Multiplayer match modifiers (scrap and damage)

GitHub #1107. The host of a multiplayer game sets the match's scrap multiplier
(stock x2) and damage multiplier (stock x7/6). Nothing changes unless the host
picks a value, and a non-stock value only takes effect when every player in
the match confirms, through the OpenShim handshake, that it runs the same
OpenShim build with the match modifiers active and the same values. Single
player is untouched.

Code: `src/patches/mp_match_modifiers.cpp`; pure logic in
`include/mp_match_modifiers_policy.h` (tests
`tests/mp_match_modifiers_policy_tests.cpp`); shared lobby-data hooks in
`include/mp_lobby_data.h`, implemented in `src/patches/mp_any_nation.cpp`.

## Settings

- `[Network] MpMatchModifiers` (default 0 / absent = off; env
  `OPENSHIM_ENABLE_MP_MATCH_MODIFIERS`, `BZR_` alias): host toggle, read each
  time a lobby screen is built, no restart. Off: this machine as host builds no
  Scrap/Damage buttons and publishes nothing (its ini multipliers are ignored);
  the code sites and handshake still install, so as a guest it follows and
  confirms the host's values. A guest without the buttons gets one local
  line in the staging chat when the host's values are not stock, for example
  `Host match modifiers: Scrap x5, Damage x3`.
- Lobby UI: two buttons on the host's create-game screen, only when
  `MpMatchModifiers = 1`. Lobby buttons "Scrap xN" and "Damage xN" (host clicks cycle; guests see the
  host's value and their clicks do nothing). Scrap presets 0.5, 1, 2 (stock),
  3, 5, 10; damage presets 1, 1.17 (stock 7/6), 1.5, 2, 3. A click saves the
  value to the host's `openshim.ini`.
- `[Network] MpScrapMultiplier` / `MpDamageMultiplier`: the host's default,
  any number 0.25..500 (clamped, kept in hundredths). Absent or unparsable =
  stock. 1.17 (or anything that rounds to it) means the exact stock 7/6.
  Read each time a lobby screen is built.
- Kill switch: `OPENSHIM_DISABLE_MP_MATCH_MODIFIERS=1` (nothing is patched).

## Sites (GOG 2.2.301, static analysis in Ghidra; bytes read from the shipped exe 2026-12-05)

All six are `engine_addresses` rows in `scripts/patches.json` whose guard
bytes cover the whole sequence; any mismatch leaves every site stock and builds
no buttons. Steam runs the same link (see the `build` note in patches.json);
rows bind on Steam through the same SteamStub retry as every other row.
Steam runtime UNVERIFIED.

| Row | Address | Function | Patched |
|---|---|---|---|
| `MpModsScrapScavengerA` | 0x005C295D | FUN_005C2720 Scavenger::Simulate | 0x005C296B (X = 0x0C) |
| `MpModsScrapScavengerB` | 0x005C2A92 | FUN_005C2720 Scavenger::Simulate | 0x005C2AA0 (X = 0x10) |
| `MpModsScrapGotoDrop` | 0x005B8315 | FUN_005B8280 ScavGotoDrop::DoNear | 0x005B8323 (X = 0x08) |
| `MpModsScrapDropoff` | 0x005C64C9 | FUN_005C6490 ScrapDropoff::GivePower | 0x005C64D7 (X = 0x04) |
| `MpModsDamageScale` | 0x004AAD3F | FUN_004AA630 Craft::DamageAlloc | mulss disp32 at 0x004AAD4B |
| `MpModsDamageValueRead` | 0x0047E990 | DAMAGE value getter | nothing (pins DAMAGE::value at +0x0C for the entry scale) |
| `LobbyScreenSlotRead` | 0x00795D70 | FUN_00795D70 create-screen button thunk | nothing (read only: the screen singleton slot 0x0094555C from its `cmp` operand) |

Scrap: each of the only four UnloadScrap (0x005B50A0) callers runs
`call UnloadScrap / call Net_IsNetGame / test eax,eax / je +8 /
mov ecx,[ebp-X] / shl ecx,1 / mov [ebp-X],ecx` and then hands [ebp-X] to
Team::AddScrap (0x005E1010). The 8-byte mov/shl/mov becomes a 5-byte call to a
per-site stub plus 3 NOPs; the `je +8` lands just after it. The stub stores
`ScaleScrap([ebp-X])` in [ebp-X] and ecx and preserves eax/edx. Stock (x2) is
the same shift bit for bit; any other value is `round(value * m)`, half away
from zero, keeping the sign (stock `shl` doubles a negative amount too) and
saturated to int32. Team::AddScrap is not hooked.

Damage. Stock's x7/6 (Ghidra on GOG 2.2.301, confirmed by a live trace):

- It lives only in Craft::DamageAlloc (0x004AA630), so only vehicles get it.
  A remote victim applies no damage at all (0x004AAD07); a local victim
  (DistributedObject state 1) gets x7/6 when DAMAGE+8 bit 0x20 is set
  (0x004AAD1D).
- Bit 0x20 is set once, in Ordnance::Init (0x00584FE0) and the matching
  explosion builder (0x004C9AB0): "the shell's owner is a remote object on
  this peer". A replayed shell gets its owner from the network handle the
  shooter's peer sent (send 0x005841B0, lookup 0x004B9AB0 on receive).
- So it applies when a unit owned by another machine hits a vehicle this
  machine owns: other players' craft and pilots, their factory/recycler,
  ejected, APC and hop-in units. Never in single player, never for your own
  units' hits, never for a victim or shooter that is not networked (state 0).
- Lua `BuildObject` networks the new object only on the session host
  (0x005C82B0 calls MakeLocal only when the host flag 0x00917F78 is set). A
  unit a guest's script builds is state 0 with handle 0: its shells reach the
  other peers with no owner, so they never get the x7/6. `SetLocal(h)` after
  `BuildObject` networks it without that check.
- Live (two clients): a guest-script tank's hits on the host's tank were 94.4
  (80 direct + 14.4 splash, no bonus, owner handle 0); with `SetLocal` the
  same hits carried bit 0x20 and did about 110 (93.3 + 16.8).

A host-picked value is applied to **every hit**, whatever the ownership:

- `hud_feedback.cpp`'s four DamageAlloc entry adapters (Building 0x0047EF10,
  Craft 0x004AA630, Person 0x005A0C90, Powerup 0x005AA330; rows
  `HudFeedback*Damage`) multiply DAMAGE::value (+0x0C) by the latched factor
  for the outermost call and restore it afterwards (Building re-enters through
  slot 0x38; splash reuses one DAMAGE for several receivers). The offset is
  pinned by `MpModsDamageValueRead`, the DAMAGE value getter at 0x0047E990
  (`fld dword [eax+0x0C]`) that DamageAlloc loads its working damage through.
  The adapters install whenever the modifier code is installed, even with
  every HUD feature off.
- The 7/6 site, `movss xmm0,[ebp-0xFC] / mulss xmm0,[0x008A2870] (7.0) /
  divss xmm0,[0x008A2864] (6.0) / movss [ebp-0xFC],xmm0`, has its mulss
  operand re-pointed at a float in openshim.dll: 7.0f for stock
  (bit-identical), 6.0f (x1) while a picked value is latched, so a
  remote-flagged hit is not scaled twice. The shared constants are untouched;
  a change is one aligned 4-byte store from `Tick` on the main game thread.
- The stock value (1.17) keeps both exactly stock: entry x1, site 7/6.
- Every peer replays the same hit and only the target's owner applies health,
  so all peers agree. A peer whose entry adapters are not live yet announces
  "not installed" in the handshake, which keeps the match stock.

unit_damage.cpp's detour at 0x004AA6A0 is outside the 7/6 range.

Screen singleton: `LobbyData::LiveScreen` (button labels, host clicks) and Any
Nation read the live cUI_Multiplayer_Create from the slot whose address
`LobbyData::EnsureHooks` takes from the guarded `LobbyScreenSlotRead` row; no
hard-coded address, and any mismatch stands both features down.

## Sync and fallback

- The host publishes its own lobby-data key `osMatchMods` =
  `<scrapHundredths>,<damageHundredths>` (for example `300,150`) next to
  `gameSettings`, never inside the positional string. It is written by the
  post-hook on FUN_0073D020 (and after each click), only when non-stock or to
  replace an earlier non-stock value, so an untouched lobby carries no new key.
- Guests read it in the post-hook on FUN_00743F40 (PopulateLobbyFromData,
  current game lobby only). A malformed value is logged once and treated as
  stock. A new lobby screen resets to stock until the key is read.
- These are the Any Nation hooks, now installed by `LobbyData::EnsureHooks`
  whether or not the Any Nation toggle itself is on.
- A new lobby (screen built, or a lobby read from a different lobby id) and
  leaving the network game reset the lobby values to stock.
- Peer confirmation: every peer's OpenShim handshake message ('OV',
  `os_version_handshake_policy.h`) carries a trailing field: match modifiers
  installed and active (bit) plus the scrap and damage hundredths it read from
  the lobby. A peer whose install stood down (kill switch, a site or row that
  did not verify, lobby-data hooks unavailable) announces "not active"; one
  that missed or failed the lobby read announces stock values; one with the
  handshake off or stock announces nothing. Builds before the field reject the
  13-byte message, which only matters if two builds share a version string.
- Latch (policy `MatchLatch`, game thread): when the network game starts the
  match runs stock and waits up to 15 s for every remote player to confirm the
  same active values; then the values are latched for the match (or stock, if
  that never happened). Mid-match only a peer-set change re-evaluates: a
  newcomer gets 15 s to confirm the same values, else the match drops to stock
  for the rest of it (a stock latch never upgrades mid-match). Leaving the
  network game returns to stock. Each step logs a change-only
  `[MPMODS] effective ...` line naming the reason and, on failure, the peer id.
  A host alone in a network game (no remote players) runs stock.
- Policy note: the AGENTS.md rule for balance changes in network games
  (mission opt-in or `LiftGatesWhenAllOpenShim`) does not apply here. The
  host's explicit pick (lobby button or ini) is the multiplayer opt-in, gated
  on every peer confirming the values; it is not routed through
  `MpGateLiftActive()` / `LiftGatesWhenAllOpenShim`.

## Known limits (UNVERIFIED)

- Button placement: 50,640 and 400,640 (300x60), a new row under the left
  settings column of cUI_Multiplayer_Create. Not checked live for overlap at
  16:9 or 4:3.
- Which peer's simulation decides scrap and damage in a network game, and so
  whether a brief disagreement (peers latching a few seconds apart, or a
  newcomer running stock during its 15 s confirmation window) can cause a
  visible mismatch, is not established.
- The latch treats "in a network game" as the handshake does (session state 4
  with a readable player list); a fault in that walk counts as leaving the
  game and restarts the wait.
- A guest that joins a match in progress without passing through the lobby
  screen keeps whatever it last read from PopulateLobbyFromData.

## Live test plan (two clients, local server)

Use `reverse_engineering/Run-BZRCoopMission.ps1 -Clients 2` against the local
dedicated server (never the Rebellion server), with a lobby hook script
(`-LobbyHook`, same shape as
`reverse_engineering/coopflow/lobby-hooks/any-nation-lobby.ps1`):

1. Host `openshim.ini`: `MpScrapMultiplier = 5`, `MpDamageMultiplier = 3`.
   In the lobby, host log: `[MPMODS] publish osMatchMods=500,300`; guest log:
   `[MPMODS] read scrap=500 damage=300`. Both buttons read `Scrap x5` /
   `Damage x3` on both clients.
2. Hook clicks Scrap once on the host: host `host click: scrap=1000`, guest
   `read scrap=1000`. A guest click logs nothing and changes nothing.
3. Launch. Both logs: `[MPMODS] effective scrap=200 damage=117 (match
   start ...)`, then within seconds `[MPMODS] effective scrap=1000 damage=300
   (latched for the match: every peer confirmed the same values)`. Scavenger unloads add 10x the base amount
   (stock 2x) on both clients' team scrap readouts; a known weapon hit takes
   3x base damage on both.

Damage A/B harness: a guest-owned AI `avtank` on team 5 (`UnAlly(1,5)` on
both peers; the co-op map allies teams 1..5) attacks a host-owned `svtank`
with 100000 health. The host samples its health and records each discrete
drop.
4. Repeat with one client on a different OpenShim build or stock, or with
   `OPENSHIM_DISABLE_MP_MATCH_MODIFIERS=1` on the guest: after 15 s the host
   logs `effective scrap=200 damage=117 (latched stock for the match; ...
   peer N: ...)` naming the reason, and in-game amounts match stock.
5. Host with no keys and no clicks: no `osMatchMods` key in the server's
   SetLobbyData frames; amounts match stock.
6. Single player after an MP session: no `[MPMODS] effective` line with
   non-stock values; scrap and damage match stock.
