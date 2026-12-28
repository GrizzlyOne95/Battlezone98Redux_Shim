# RTS command extras

`src/patches/rts_commands.cpp`, rules in `include/rts_commands_policy.h`
(host tests: `tests/rts_commands_policy_tests.cpp`). Options: the
Commands page. Keys: Options > Input > RTS Actions (written to
`[Gameplay] Rts*Key`, like `RallyKey`).

| Feature | `[Gameplay]` row | Key (default) | Multiplayer |
| --- | --- | --- | --- |
| Target a selected unit | `RtsRemoteTarget` (off) | Shift+`RtsRemoteTargetKey` (Shift+T) | Off (single player and co-op maps only); off on BZP maps |
| Target the next own building | `RtsRemoteTarget` (off) | `RtsBuildingCycleKey` (B) | Off (single player and co-op maps only); off on BZP maps |
| Mixed-selection menu | `RtsSmartCommandMenu` (off) | stock menu keys | Off (single player and co-op maps only); off on BZP maps |
| Repair/Reload for the units that need it | `RtsSmartRepairReload` (off) | stock menu keys | Off (single player and co-op maps only); off on BZP maps |
| Area select | `RtsAreaSelect` (off) | `RtsAreaSelectKey` (X), Shift+X wide | Off (single player and co-op maps only); off on BZP maps |
| Hold | `RtsHold` (0) | `RtsHoldKey` (Z); Shift on the Defend entry | Off (single player only) |
| Quick commands | `RtsQuickCommands` (off) | `RtsQuickFollowKey` (Numpad1), `RtsQuickDefendKey` (Numpad2), `RtsQuickAttackKey` (Numpad3), `RtsQuickStopKey` (Numpad5) | Off (single player only) |
| Person orders | `RtsPersonOrders` (off) | smart reticle and satellite select, X and J; stock menu keys | Off (single player only) |
| Gun tower orders | `RtsGunTowerOrders` (off) | smart reticle and satellite select; Attack over an enemy | Off (single player only) |
| Select next idle unit | none (always on) | `RtsIdleUnitKey` (J), Shift+J all | Runs (UNVERIFIED live) |
| Idle unit alert | `RtsIdleUnitAlert` (off) | none (a sound) | Runs (live 2026-11-17: alert, 5 s limit, no start-up alerts) |
| Ammo-out and scrap-full alerts | `RtsAmmoAlert` (off), `RtsScrapFullAlert` (off) | none (a voice line) | Runs (UNVERIFIED live) |
| Build at Nav | `RtsBuildAtNav` (off) | stock menu keys (Go To Nav, then the nav) | Off (single player and co-op maps only); off on BZP maps |
| Build ghost | `RtsBuildGhost` (off) | none (shows while placing) | Local visual (UNVERIFIED live) |
| Pending build ghost | `RtsPendingBuildGhost` (off) | none (shows until the rig starts building) | Local visual (UNVERIFIED live) |
| Power range | `RtsPowerRange` (off) | none (shows while placing a powered building) | Local visual (UNVERIFIED live) |
| Strict power placement | `RtsStrictPowerPlacement` (off) | none (refuses rim spots while placing a powered building) | Local placement fix (UNVERIFIED live) |
| Waypoint lines | `RtsWaypointLines` (off) | none (shows for the selection) | Local visual (UNVERIFIED live) |

On a BZP map every key in this table is off, whatever the row says (see
"BZP maps" under Build at Nav).

The last five are the placement aids in `src/patches/rts_placement.cpp`,
drawn with the RTS marker rings; see Docs/RTS_MARKERS.md, "Placement aids".
Build at Nav's own placement check runs inside `SuppressRtsGhostRecord`, so
it never moves the build ghost.

Every address is a `scripts/patches.json` `engine_addresses` row. Each part
binds its own rows (`HookEngine::BindEngineRows`), and each redirected call
also checks that its E8 still targets the expected callee. A part that fails
to bind stays stock, and its option row reads Unavailable
(`MarkOptionHookFailed`). The rows were checked against the shipped GOG
2.2.301 exe on 2026-11-16. Decompile line numbers refer to the GOG
ghidrecomp corpus
(`openshim_re_corpus/bzr_gog_best_effort/.../FUN_<addr>-<addr>.c`).

## The stock rule that changed

`ControlPanel::Render` (0x004A08E0, the ControlPanel vtable's slot 6) builds
the unit menu of a selection as follows:

1. It copies the first unit's ModeList (`GameObject +0x1A4`, FUN_0049f430)
   into `ControlPanel +0x113C`, then calls `ModeList::Intersect` 0x0049F270
   with each further unit's list (FUN_004a08e0.c lines 796-809; the call is
   on line 808 at 0x004A2E33).
2. `Intersect` clears every slot whose mode differs and ANDs the enabled
   masks (FUN_0049f270.c lines 8-13). Slot k's enabled bit is `1 << k`
   (FUN_0049f230.c line 7). The menu table at `+0x102C + (k-1)*0x18` is
   filled from slots 1-10 (FUN_004a6f70.c lines 10-13).
3. A pick (the mouse, or number key k) calls `ControlPanel::DispatchMode`
   0x004A7140 (FUN_004a08e0.c line 1377). That function calls each
   commandable unit's `ExecuteMode` (vtable +0x2C) and ANDs the results
   (FUN_004a7140.c lines 12-24). A true result deselects (SelectNone at
   0x004A513C).

So a Ctrl+1 group of a wingman, walker, APC and howitzer keeps only the
entries all four share in the same slot. The fixture in the tests uses those
four ModeLists, and it loses Hunt (13), Follow Close (16) and Defend (17).
Get Repair (5) and Get Reload (6) show only when every unit needs them.

With the options on, the merge call at 0x004A2E33 goes to `MergeHook`.
`MergeHook` runs the stock rule and then `SmartIntersect`. A slot holding a
"smart" mode in only one list, or the same smart mode in both, is kept, and
its enabled bits are ORed:

- `RtsSmartCommandMenu`: Hunt, Follow Close and Defend.
- `RtsSmartRepairReload`: Get Repair and Get Reload.

Other modes keep the stock rule. The dispatch call at 0x004A512A goes to
`DispatchHook`. A smart mode reaches only the commandable units whose own
ModeList holds it in an enabled slot (`SendModeToUnit`). Skipped units keep
their orders and count as accepted, so the selection still clears as in
stock. Every other mode calls the stock `DispatchMode`.

The Defend submenu's target pick calls `ControlPanel::BroadcastCommand(0xF,
target)` 0x004A7050 at 0x004A3688 (FUN_004a08e0.c line 946). With the smart
menu on it goes to `BroadcastHook`, which calls the stock per-unit
`GameObject::SetCommand(what, who)` 0x004DBD60 only for units with a Defend
entry. 0x004DBD60 is the same call BroadcastCommand makes, at 0x004A70AE
(byte scan of the exe).

The slot conflict rule: two different smart modes in the same slot cannot
both be kept, so that slot falls back to the stock rule (dropped). A smart
mode facing a non-smart mode takes the slot; stock would have dropped both.
The tests pin both cases.

## Target keys

- **Shift+T** cycles the player's target (`GameObject::SetTarget` 0x0049F450,
  the handle at `+0x21C`) through the selected own units, the player
  excluded, starting after the current target. The selection is untouched.
  The keydown is swallowed, so stock T (frontal_target) never runs and never
  clears the target. Plain T stays stock.
- **B** cycles through the player team's objects that derive from `Building`,
  plus Recycler, Factory and Armory (Construction Rig excluded). The list
  comes from a `GameObject::objectList` snapshot, newest first (handle
  sequence, `HandleSequence`).

## Area select (X / Shift+X)

- **Family.** The reticle object (`Reticle +0xAC`) when it is an own
  commandable unit with a family, else the first selected unit. Families
  (exact RTTI names): Combat (Wingman, APC, Walker), TurretTank, Howitzer,
  Minelayer, Scavenger, Tug.
- **Centre.** The reticle object, else the reticle ground point
  (`Reticle +0xA8`, a VECTOR_3D*), else the first selected unit.
  `Reticle::Simulate` (FUN_005ba560.c lines 150-179) picks only in camera
  modes 0, 1, 2 and 7 and zeroes both fields otherwise. In satellite view the
  centre therefore falls back to the first selected unit (satellite = mode 3
  is UNVERIFIED).
- **Adding.** Own commandable units of that family within 100 m (200 m with
  Shift) on the horizontal x/z plane are added nearest first through
  `ControlPanel::SelectAdd` 0x004A6C70, which has no duplicate or room check.
  So `PlanAreaAdd` skips units already selected and stops at 91
  (`selectList` capacity), and the live count is re-read before each add.

## Idle units (J / Shift+J, and the alert)

- **Idle.** A unit is idle when its current command record (`GameObject
  +0xA8`) and its pending one (`+0xC8`) both have `what` (record `+0x04`) of
  0 (none), 1 (CMD_SELECT, which selecting a unit leaves in the pending
  record until the next AI tick) or 2 (CMD_STOP). The offsets are the waypoint-line ones in
  `include/rts_placement_policy.h`; `IsIdle` is in `rts_commands_policy.h`.
  A scavenger gathers on its own with both records at 0 (live, 2026-11-17),
  so for scavengers its AI process decides: busy while the
  `ScavengerProcess` (GameObject +0xFC; `ScavengerFriend` on the player's
  team, `ScavengerEnemy` on AI teams; curState +0x1C) is in RECYCLE (4) and
  its `RecycleTask` (process +0x58, curState +0x48) is new (0), searching
  (1), going to scrap (2), to the drop-off (3) or to repair (4). States 0
  and 1 last one tick, and a working scavenger passes through 1 after every
  pickup. Wait (5), done (6), stuck (7) and every other process state read
  idle, so a scavenger with no scrap left stays idle (`ScavengerGathering`;
  offsets from `Battlezone_Source\BZ1\research\SCAVENGER_RETARGET_RE_20261117.md`).
  `[RTS] scav state handle=<h> process=<rtti>/<state> recycle=<state>`
  logs each change. Live (2026-11-17): gathering read 4/2; with no reachable
  scrap left the scavenger went idle and stayed idle while the process cycled
  WAIT (1) and RECYCLE with the task done (6). Whether tugs and
  constructors read 0 while they work is UNVERIFIED; the `idle state` log
  line (below) is there to check it.
- **Eligible.** In the `GameObject::objectList` snapshot, on the player's
  team, commandable (`CanCommand`), not the player's own piloted object, and
  of a tracked family (`IdleTracksFamily`: Combat, TurretTank, Howitzer,
  Minelayer, Scavenger, Tug, ConstructionRig), which leaves buildings out. "Alive" is
  only "still in the object list" (UNVERIFIED that a dying unit leaves it
  at once).
- **Key.** J selects exactly one idle unit (`SelectNone`, then `SelectAdd`),
  the next in ascending handle order after the last one picked, wrapping; a
  last pick that is gone restarts at the first. Shift+J selects every idle
  unit up to 91. mnu_clik on success, mnu_buzz when none is idle. Why J:
  `input.map` binds A-I, K, L, N, P-T, V, W and `gamekey.map` M, O, R, U, Y
  (GOG 2.2.301, read-only), X and Z are area select and Hold, so J is the
  free letter.
- **Alert.** With `RtsIdleUnitAlert = 1` (default 0), `ping.wav` (stock
  `bzone.zfs`) plays when a unit goes from busy to idle. Scanned every
  250 ms in an interactive world; at most one alert per 5 s overall; a unit's
  first observed state never alerts, so spawned, built and just-enabled units
  stay quiet. Units that no longer qualify drop from the 512-entry table.
- **Log.** `[RTS] idle unit select n=<idle> picked=<handle>
  shift=<0|1>` per key press; `idle alert handle=<h> what=<cur>/<pending>`
  per alert; with the alert on, `idle state handle=<h> idle=<0|1>
  what=<cur>/<pending> family=<name>` once per unit and per flip (budget 300
  per mission).

## Ammo-out and scrap-full alerts

Two default-off voice alerts. Both run in the idle alert's 250 ms pass (in
an interactive world, outside the editor); the pass runs while any of the
three alerts is on and takes one `GameObject::objectList` snapshot.

- **Engine values.** No new hooks or addresses: the part binds its own copies
  of the `scripts/patches.json` rows `contextual_hud.cpp` uses
  (`HookEngine::BindEngineRows("RTS ammo/scrap alerts")`): `HudFadeGetAmmo`
  0x00417C80 and `HudFadeMaxAmmo` 0x0046D060 (thiscall on a complete
  GameObject), `HudFadeGetTeam` 0x00462370 (cdecl, the local `Team*`), and
  `HudFadeGetScrap` 0x005E10B0 / `HudFadeGetMaxScrap` 0x005E1190 (thiscall on
  that Team). Each call is SEH-guarded; a value over 100000000 is dropped,
  as in `contextual_hud.cpp`. If the rows do not bind, both options read
  Unavailable and `[RTS] ammo/scrap alerts: getter rows did not bind` is
  logged once.
- **Nation.** The first letter of the player's current object's ODF name
  (BZP `GetNation`), read with `TryGetCraftOdfName` (engine_flames.cpp, the
  GetOdf chain). `a` or `b` take the American clip, `s` or `c` the Soviet
  one, anything else (or an unreadable name) the American one. There is no
  CRA clip.
- **Ammo** (`RtsAmmoAlert`, default 0). Eligible: the idle features'
  `EvaluateOwnUnit` (player's team, commandable, not the player's own
  piloted object, a known family) and a family with weapons (Combat,
  TurretTank, Howitzer, Minelayer; `AmmoTracksFamily`). Units whose max ammo
  is 0 or less are skipped. Low = ammo under 5% of max (`AmmoLow`). The
  `AmmoTracker` (512 entries, units that leave the snapshot drop) alerts only
  on an observed not-low to low flip; a unit's first observation never
  alerts, and it re-arms only once seen at 5% or more. At most one ammo
  alert per 30 s overall; a flip inside that window stays low and does not
  alert later. Sound: `abetty5.wav` / `sbetty5.wav`. Their words are
  UNVERIFIED (no transcript).
- **Scrap** (`RtsScrapFullAlert`, default 0). Full = max scrap 30 or more and
  scrap at or above it (`ScrapFull`). `ScrapFullDetector` alerts on a
  not-full to full flip; its first observation never alerts, so a mission
  that starts full is silent, and it re-arms when scrap is seen below max.
  At most one per 60 s. Sound: `avrecyvn.wav` ("Scrap tank's full.") /
  `svrecyvn.wav` ("The scrap storage is full."); `cvrecyvn.wav` does not
  exist.
- **Reset.** Like the idle table: `ResetRtsCommands` (mission end/load) and
  turning an alert off queue a clear that the drain thread runs, so each
  mission's first observation is silent.
- **Log.** `[RTS] ammo alert handle=<h> ammo=<cur>/<max>` and `[RTS] scrap
  full alert scrap=<s>/<max>` per alert (budget 300 per mission); the start-up
  `[RTS] Baseline` line lists `RtsAmmoAlert` and `RtsScrapFullAlert`.

## Auto resupply (RtsAutoResupply)

Ported from OpenShim-Extended (its v3, 2026-12-12). A level dial (0 off / 1 /
2 / 3) that services depleted armed units without a menu pick. Player and AI
teams alike. Single player, or a co-op map whose host turned it on
(`CoopGameplay::RtsAutoResupply`); each machine then orders only the objects it
owns (remote copies, DistributedObject ownership 2, are skipped) at its own
level, so the host covers the AI teams. Off in other network games.

- **Mechanics.** Get Repair / Get Reload (menu modes 5 and 6) set
  `CMD_GET_REPAIR` / `CMD_GET_RELOAD`; the unit's own process then asks the
  team's Armory to launch a pod (`aprepa` hull or `apammo` ammo, scrap each)
  and the pod is catapulted to the unit. No stock unit self-issues the order.
- **Thresholds.** Level 1: reload when empty, repair under 25% hull. 2: ammo
  under 25% / hull under 50%. 3: ammo under 50% / hull under 75%. Repair wins
  when both apply.
- **Routes** (`Policy::DecideResupplyRoute`):
  - Calm: a unit that has not moved more than 1 m for 60 s, with an Armory on
    its team, gets an Armory pod, re-sent every 10 s while still
    below the thresholds. Units with standing orders (Follow, Defend) are
    served too and keep their orders: the request goes to the armory itself
    (`armory->SetCommand(10/11, unit)`, the call stock Get Repair/Reload makes
    before it clears the unit's own command), not to the unit. One pod per
    request; a busy armory is asked again on the next pass.
  - Under fire (hull dropped in the last 8 s) and idle: the unit gets an
    Armory pod when the Armory is the nearest service. When a repair or supply
    depot (`repairdepot`, `supplydepot`, `servicedepot`) is nearer, the unit
    walks there (`GameObjectSetCommandWhere`, AiCommand 3) only when it is
    nearly spent: hull under 5% or ammo under 2.5%, the battle thresholds of
    CR's WingmanManager (`aiCore.lua`), so idle defenders keep fighting. A
    unit with orders is never walked off and gets no pod mid-battle.
  - Minelayer out of mines for 3 s: an Armory ammo pod, asked for directly,
    so the lay order is kept and resumes once the pod lands. With no Armory,
    only a supply depot: the stock reload order (it replaces the lay order),
    sent only while the minelayer is idle or still on the lay task. 30 s
    cooldown.
  - With `[Fixes] PodWaitFix` on, a unit that got an Armory pod and is idle
    or on Follow/Defend is driven onto the pod when it lands, and a Follow/
    Defend order is given back (`src/patches/service_pod_wait.cpp`).
  - Never touched: a unit already on a Get Repair / Get Reload order (the
    player's menu pick or a mission script); the stock service handles it.
    No route ever replaces a player's order: pods go through the Armory, and
    the walks are for idle units only.
- **Eligible.** Combat, TurretTank, Howitzer and Minelayer families with ammo
  capacity, team 1-31, commandable, never the player's piloted object. Runs in
  the alerts' 250 ms pass on the same object snapshot. Health getters are the
  `HudFadeHealth` / `HudFadeMaxHealth` rows.
- **State.** Per-unit tracks (512) and cooldowns clear at each mission start.
- **Log.** `[RTS] auto resupply level=... active=...` on change,
  `[RTS] auto resupply handle=... order=...`, `[RTS] auto retreat ...` and
  `[RTS] minelayer dry ...` per issue (budget 300 per mission).
- **Live test owed.** Pods for a still player unit and an AI unit; a retreat
  under fire; a dry minelayer; in a co-op session, a guest's own units and the
  host's AI units, each once; nothing in non-co-op multiplayer. CR has a Lua version of
  this; do not enable both.

## Hold (Z, and Shift on the Defend entry)

Hold registers `SetAiHold(handle, true)` (Docs/NATIVE_HOLD_DEFEND_FOLLOW.md),
then gives `GameObject::SetCommand(CMD_DEFEND)` 0x004DBCE0 (who = 0, the same
as Lua `Defend(h, 0)`). It goes to the selected own commandable units with a
Defend entry; others are skipped. The hold goes first so a unit the native
hold refuses keeps its orders; if the order then fails the hold is dropped.
The native hold needs the SitTask DoState hook and the DoSubTask
retarget-period hooks (`ai_native_orders.cpp` `AiHoldHooksReady`). Without
them neither path issues anything, the Shift+Defend click opens the stock
submenu, and the Hold option reads Unavailable.

- **Key path.** Keeps the selection.
- **Menu path.** Plays mnu_clik and deselects, as the other entries do.

**Why single player only.** The native hold table is process-local and not
saved, and peers never learn of it, so a held unit would act differently on
each machine. `RefreshRtsCommandsState` turns both paths off whenever
`IsSinglePlayerSession()` is false.

**Shift alternate (`RtsHold = 2`).** The swap is bound and confirmed in two
places:

- **Label.** The unit-menu entry label is
  `UiLocalize("names", modeName[mode])` at 0x004A57BE (FUN_004a08e0.c line
  1396; the row `ControlPanelModeLabelLocalizeCall` checks the bytes, and the
  E8 target 0x0081CB40). That call goes to `ModeLabelThunk`, which reads the
  mode from Render's frame (`[ebp-0x28C]`). It returns
  `ShimText("openshim_ui:rts_hold_label", "Hold")` only when the mode is
  Defend (17), Shift is down, the alternate is on and the session is single
  player. Otherwise it returns the stock string.
- **Click.** The Defend branch (`mode == 0x11`, FUN_004a08e0.c line 1370) is
  reached by both the mouse and the entry's number key. It calls
  `PlayGlobalSound("mnu_next.wav",0,0,0)` at 0x004A50B9, then sets the
  submenu and jumps to 0x004A5141. The row
  `ControlPanelDefendClickSoundCall` checks all 48 bytes, the `EB 6C` jump
  included. That call goes to `DefendClickThunk`. With Shift down it issues
  Hold, drops the return address and the four cdecl arguments, and resumes
  at 0x004A5141, so the submenu never opens. If no selected unit takes
  Defend, the stock submenu opens.
- **Never displaced.** No stock ModeList entry is replaced or displaced.
  CR's per-ODF Hunt->Hold replacement still works and does not conflict:
  that entry is a Hunt slot with its own mode, and this changes only how the
  Defend entry draws and clicks.
- **BZP.** BZP binds Shift+number to its line-up Go. With BZP loaded, Shift
  plus the Defend entry's number can fire both. Set `RtsHold = 1` (Options:
  Hold = Key Only) to keep only the Z key.

## Quick commands (Numpad 1 / 2 / 3 / 0)

`[Gameplay] RtsQuickCommands` (default off). Four plain keys give an order to
the selected own units without the command menu (research:
`Docs/FPS_QUICK_COMMANDS_RESEARCH.md`, PR #904):

| Key (ini) | Default | Order | ModeList entry the unit must hold |
| --- | --- | --- | --- |
| `RtsQuickFollowKey` | Numpad1 | CMD_FOLLOW (5) on the player's vehicle | Follow Me, mode 2 (`kModeFollowMe`) |
| `RtsQuickDefendKey` | Numpad2 | CMD_DEFEND (15) on the player's vehicle | Defend, mode 17 (`kModeDefend`) |
| `RtsQuickAttackKey` | Numpad3 | CMD_ATTACK (4) on the player's current target | Attack, mode 14 (`kModeAttack`) |
| `RtsQuickStopKey` | Numpad5 | CMD_STOP (2), no target | none (no mode constant; any commandable unit) |

- **Target.** The player's target is the handle at GameObject +0x21C
  (`kGameObjectTargetHandleOffset`, read as `DoRemoteTarget` does). Attack needs it
  to resolve and not to be the player's own vehicle, and the target must pass
  the stock explicit-attack rule: not on the player's team, and
  `GameObject::EnemyP` (the row `GameObjectEnemyP`) true, with team 0 allowed
  only under `AllowNeutralAttackOrders` (`AllowExplicitAttackTarget`, the
  rule the `ControlPanelEnemyPAttackOrderHook` uses). An ally or neutral
  target is refused with the buzz. A selected unit that is the target itself
  is counted as refused.
- **Each unit.** Own team, `CanCommand`, and (Follow, Defend, Attack) its
  ModeList holds the mode in an enabled slot (`UnitTakesMode`, as Hold does).
  The player's own vehicle is never ordered. The order is the stock
  `SetCommandObj` wrapper already used by the other paths
  (`SafeSetCommandObj` / `SafeSetCommand`), no new engine row.
- **After.** One command ping (`NotifyRtsMarkersCommand`, not for Stop), the
  order queue is cleared for the units ordered
  (`NoteRtsOrderQueuePlainOrder`), the selection is kept. If nothing was
  ordered (empty selection, no target, the target is the player, every unit
  refused) the stock `mnu_buzz.wav` plays.
- **Gate.** The same as the other RTS keys (live interactive world, no
  editor, no text field) plus `IsSinglePlayerSession()` and the option. The
  decision line `[RTS] quick commands enabled=%d sp=%d` is logged the first
  time the state is read and on every change; each press logs
  `[RTS] quick <name>: N unit(s) ordered, M refused` (budgeted).
- **Why the numpad.** The game reads `input.map` through DirectInput
  (`OIS.dll` imports DINPUT8), which does not see window messages, so
  swallowing `WM_KEYDOWN` cannot hide a stock bind: a Shift or Ctrl chord on a
  bound key would give the order and the stock action. The GOG `input.map`
  binds Numpad0 (`weapon_fire`, plain Insert, lines 282-284), Numpad4 and
  Numpad6 (LeftArrow/RightArrow steering, lines 223-231) and KeypadEnter
  (weapon cycle); the other numpad digits are free, hence the defaults
  Numpad1/2/3/5. `ReservedKeyReason` refuses VK 0x60, 0x64 and 0x66 (Enter is
  already refused). Keys are plain only (Shift, Ctrl and Alt chords are never
  taken). The four quick keys stay reserved for the clash checks (rally key,
  QuickSave, other RTS rows) even while `RtsQuickCommands` is off.
- **NumLock.** With NumLock off the numpad sends non-extended Home, End,
  Insert and so on, which never match the quick keys (the grey-cluster keys
  are the extended ones and stay QuickSave's), so the quick keys do nothing.
  Keep NumLock on.
- **Names.** `Numpad0`-`Numpad9` (also `Num0`-`Num9`, `Keypad0`-`Keypad9`) are
  accepted in the ini and written by the rebind capture
  (`QuickSaveKeyPolicy::ParseKeyToken`, VK 0x60-0x69, not extended).
- **Unverified.** Whether each unit family carries the Attack (14) mode in
  its menu (a wingman lists Hunt, Follow Close and Defend; if tanks lack
  mode 14 Attack My Target refuses them) and every behaviour above live.

## Person orders (soldiers and pilots on foot)

`[Gameplay] RtsPersonOrders` (default off, single player only:
`PersonOrdersAvailable` needs `IsSinglePlayerSession()`). Own-team persons
(RTTI exactly `.?AVPerson@@`) become selectable and orderable without a unit
category or command-bar slot (their team slot stays -1).

- **Select.** The smart reticle's object `GetCommand` (0x0045BBE0) refuses a
  person: it needs a team slot >= 0 (FUN_0045bbe0.c lines 23-26). The row
  `PersonOrdersReticleGetCommandCall` (Reticle::Simulate, call 0x005BA9F3)
  is redirected (REL32): when stock answers 0, nothing is selected, the
  panel mode (+0x1170) is 0 and the object is an own commandable person
  that is not the player, the answer is CMD_SELECT (1)
  (`PersonReticleCommand`). The stock click then runs SelectOne/SelectAdd,
  which only test vtable +0x38 (CanCommand). The satellite click has the
  same contract: row `PersonOrdersOverViewGetCommandCall` (OverView
  FUN_00587EF0, `push ecx; mov ecx,0x0091553F; call 0x0045BBE0` at
  0x00588574, result to OverView +0x14, then SelectOne 0x004A6CD0 /
  SelectAdd 0x004A6C70 on CMD_SELECT) is redirected to its own hook
  (`OverViewSelectGetCommandHook`, sharing `SelectGetCommandCore` with
  the reticle's `SelectGetCommandHook`), so own persons are
  click-selectable in the satellite view too. OverView's other caller
  (0x005DEC4C) stays stock. With nothing selected the satellite answer
  matches the reticle's; in addition,
  while the stock multi-select modifier (`cmd_multi`, byte 0x00919875,
  Ctrl by default) is held it also answers CMD_SELECT with a selection
  already standing (`SatelliteSelectCommand`), so Ctrl+click adds a
  person to the selection the way it adds a vehicle (never past the
  selection capacity, and never a unit already selected, since stock
  SelectAdd checks neither); a plain click with
  a selection standing, and the reticle path, keep the stock answer.
  Dragging a box in the satellite view releases into
  `ControlPanel::SelectRect` (0x004A6B00, sole caller 0x005888A8), which
  skips every person at its team-slot test ([obj+0x178] &lt; 0). That call
  is redirected (`OverViewSelectRectCall`): stock SelectRect runs first,
  then own commandable persons (and gun towers, below) inside the same
  rectangle are appended with the same stock projection
  (`SelectRectWorldToScreen` 0x00497780 with SelectRect's own
  [0x00917594] current camera) and inclusive point test, capacity
  checked and duplicate free. While `ExtendedUnitCap` is active, units
  without a team slot (past the tenth of their category) are appended the
  same way. Both satellite extras follow
  `RtsPersonOrders` / `RtsGunTowerOrders` respectively and stay off
  with them; a row mismatch leaves the drag and the clicks stock.
  Area select (X) and idle select (J) treat persons as their own
  family (`ClassifyFamilyWithPersons`, family "person"); the idle alert
  skips them (`IdleAlertTracksFamily`), the ammo alert already did.
- **Menu.** Person's vtable slot 23 (UpdateModeList, 0x0088562C + 0x5C) holds
  the shared empty method 0x00417C60 (row `GameObjectDeselect`); it is
  replaced by a wrapper that calls it, then writes Go To (slot 0), Follow
  Me (1), Attack (3) and Defend (9) with their enabled bits
  (`PersonModeList`, the Wingman slots, so a mixed selection keeps them
  through the stock intersect). Person::Simulate (0x0059D340) never runs
  Craft::Simulate, the per-frame caller of slot 23, so the menu is also
  written whenever the reticle offers a person and before X/J add one. The
  menu picks go through the stock Craft::ExecuteMode (slot 11, 0x004A8560).
- **Seats.** PersonProcess::DoWait (0x005A4500) looks for an empty craft
  within 100 m every wait tick (FUN_005a4500.c lines 14-18). The row
  `PersonOrdersDoWaitGetEmptyVehicleCall` (call 0x005A4559) is redirected:
  a player-team person (not the player) that this feature made selectable
  (the reticle offered it or X/J added it) and whose current or pending
  order is not idle (`SuppressPersonGetIn`, the `IsIdle` rule) gets no
  craft, so a Follow or Defend does not end in the nearest seat. The mark
  clears when its order goes idle; persons that only mission Lua or an AIP
  ordered keep the stock seat search. Go To clears the order
  on arrival, so the stock search then seats a pilot sent to an empty
  craft. DoUState1's call (0x005A471C) stays stock.
- **Log.** `[RTS] person orders enabled=%d sp=%d hooks=%d active=%d` on
  every change, the slot install line, and (own budget of 64 per mission,
  shared with gun tower orders) `person orders: select offered`,
  `seat search skipped` and `gets in craft` lines.
- **Live (2026-12-01, background, Lua `Goto`/`Follow` on lcbench).** Slot
  hook and `active=1` logged; a soldier's Go To moved it 55 m; a pilot
  140 m from the player's empty craft (outside the 100 m stock search) was
  sent Go To the craft and got in on arrival (`gets in craft`); a pilot
  following a soldier 21 m from the craft stayed out for 60 s, but no
  `seat search skipped` line was logged (its Follow never reached DoWait),
  so the suppression path is UNVERIFIED live. Reticle Select, the menu and
  X/J need input and are UNVERIFIED live. Satellite select is UNVERIFIED
  live.

## Gun tower orders (class "turret")

`[Gameplay] RtsGunTowerOrders` (default off, single player only:
`GunTowerOrdersAvailable` needs `IsSinglePlayerSession()`). Own gun towers
(TurretCraft, RTTI `.?AVTurretCraft@@`, ODF classLabel "turret") become
selectable and take Attack orders. Turret tanks (TurretTank, e.g. avturr)
use their own vtable (0x00889498) and are not touched; they were already
selectable (`TurretAttackOrders`, Docs/TURRET_ATTACK_ORDERS.md, covers
their attack).

- **Why stock refuses.** CanCommand 0x004DBC80 (vtable +0x38, shared by
  Craft, Person, TurretTank and the buildings) is false for the user
  ([0x00917AFC]), when [[obj+0xF4]+0x14] has 0x200, when the AI process
  [obj+0xFC] is null, or when the current command record's first word
  [obj+0xA8] is non-zero (bytes 0x004DBC8A-0x004DBCC7). The TurretCraft
  ctor 0x005F02F0 writes that record as {1, CMD_DEFEND (0x0F)} at
  0x005F05A6/0x005F05B6, so a tower is never commandable: GetCommand,
  SelectOne/SelectAdd and BroadcastCommand 0x004A7050 all skip it.
- **CanCommand.** Row `TurretCraftCanCommandSlot` (vtable entry 0x008893B8,
  guard `80 BC 4D 00 90 0D 5F 00`, slots 14-15) gets `TowerCanCommandHook`: the stock answer, or,
  while active, for a player-team tower that is not the user, has the 0x200
  flag clear and an AI process, and still holds the ctor record (+0xA8 == 1,
  +0xAC == 0x0F), true (`GunTowerCanCommand`). While active, an own tower
  without power is refused even when stock would accept it: the power
  source is TurretCraft +0x2C0 (a plant, null when unpowered), refreshed
  every tick by 0x005F0750 (ClosestPower 0x005CA740) and tested by
  Simulate at 0x005F0DBC (row `TurretCraftSimulatePowerTest`, bound with
  the tower rows as the offset guard); an unreadable source counts as
  unpowered. Any other unreadable field keeps the stock answer. The
  record itself is not changed. A tower already selected when it loses
  power stays selected; new orders skip it (BroadcastCommand re-tests
  CanCommand). An order rewrites the record to {0, command}, which stock
  CanCommand accepts by itself, so a tower once ordered stays commandable
  if the option is later turned off, and in its save game. A script order
  at priority 1 (Lua `Attack(me, him)` without a priority) makes the tower
  uncommandable again, as for any unit.
- **Select.** Stock GetCommand also needs a team slot >= 0 and byte
  [obj+0x9C]; the select hooks (reticle 0x005BA9F3 and satellite
  0x00588574, see Person orders) answer CMD_SELECT for an own commandable
  tower when stock answers 0 with nothing selected, and the satellite one
  also with a selection standing while `cmd_multi` is held. X and J do not take
  towers (`ClassifyFamily` has no tower family). The satellite extras
  apply to towers too: Ctrl+click adds a powered tower to a standing
  selection (`SatelliteSelectCommand`), and a satellite drag appends
  powered towers inside the box after the stock SelectRect pass (the
  supplement's CanCommand test is the slot-14 hook below, so an
  unpowered tower is never added); both are UNVERIFIED live.
- **Attack.** With a tower first in the selection, stock GetCommand asks
  its vtable +0x34. TurretCraft holds the shared return-0 stub 0x00435A40
  there. Row `TurretCraftGetCommandSlot` (entry 0x008893B4, guard
  `40 5A 43 00 80 BC 4D 00`, slots 13-14) gets `TowerGetCommandHook`: while active it returns
  CMD_ATTACK (4) when Craft::GetCommand 0x004AE110 (row `CraftGetCommand`,
  the Wingman/HoverCraft slot 13 the reticle asks for a selected wingman)
  does, so an enemy under the reticle offers Attack; every other answer
  stays 0. GunTowerProcess has its own InitAttack (0x004E8AB0, a
  GunTowerAttack task on the process target).
- **Audit.** Both slots are in `scripts/audit_vtable_hooks.py` with a
  reason: the functions are shared and only TurretCraft's copies change.
- **Log.** `[RTS] gun tower orders enabled=%d sp=%d hooks=%d active=%d` on
  every change, the two slot install lines, and `gun tower orders: select
  offered` (person budget).
- **Live 2026-12-16.** Select and Attack by crosshair work, and after the
  ordered target dies the tower fires on the next enemy by itself. Its
  command number stays at Attack. After a player order the tower's
  current record becomes {0, what} (pending records carry 0, SetCommand
  0x004DBD60; promote 0x004DBB40 copies it), so stock CanCommand then
  accepts a powered tower on its own and it stays commandable (static
  search: only the ctor writes a non-zero first word). Not tested live:
  satellite clicks and an unpowered tower. The tower's stock
  menu (UpdateModeList 0x005F0CB0: Go To in slot 0 enabled) shows when
  selected; picking it is untested.

## Build at Nav

With a building picked on a selected Construction Rig, the unit menu's Go To
Nav entry (mode 10) reads "Build at Nav". It still opens the stock nav
submenu, and picking a nav there gives the rig BUILD at that nav. Rows:
`ControlPanelNavPickBroadcastCall` and `ConstructionRigGetCommandPos` (new),
plus `ControlPanelBroadcastCommandObj`, `GameObjectSetCommandObj`,
`GameObjectSetCommandWhere`, `ControlPanelSelectNone` and
`ConstructionRigVtable` (existing rows, bound again into this part's own
copies).

**Picked.** A selected, commandable object counts as a picked rig when all of
these hold (`PickedBuildClass`):

- its vtable is `ConstructionRigVtable` 0x00877994 (RTTI checked at install);
- it is on the player's team and is not a remote replica (GameObject
  `+0x80` byte != 2, i.e. DistributedObject `+0x68` with that base at
  GameObject `+0x18`; FUN_004b9830.c line 4, and `kGoObjectTypeOffset` in
  `producer_rally_points.cpp`);
- `+0x228 == 0` and the active ModeList mode is above 0x1A: the stock hover
  test (FUN_0049d230.c line 36; disasm 0x0049D251, 0x0049D28D);
- the drop class `+0x370` equals that active mode. ConstructionRig
  SetActiveMode writes both together (FUN_0049d0e0.c lines 12-13). Nothing
  found clears `+0x370` on cancel, so it alone is not enough, and a PRODMENU
  submenu stub never reaches the stock SetActiveMode
  (`producer_build_menu.cpp` `TryHandleProducerMenuMode`).

**Label.** The existing label redirect at 0x004A57BE (`ModeLabelThunk`, see
Hold) returns `ShimText("openshim_ui:rts_build_at_nav_label", "Build at Nav")`
for mode 10 while the option is active and the selection holds a picked rig.
That redirect is installed by the Hold part, so Build at Nav also needs that
part's rows (`GameObjectSetCommand`, `PlayGlobalSound`,
`ControlPanelDefendClickSoundCall`, `UiLocalize`), whatever `RtsHold` is set
to.

**Opening the submenu is stock.** The mode-10 click (`cmp [ebp-0x28C],0xA` at
0x004A502A) only plays a sound and sets `+0x117C` to the nav submenu
(FUN_004a08e0.c lines 1359-1362). It issues no order and never reaches
DispatchMode, so the rig keeps its pick.

**The pick.** The nav slots 0x23..0x2C (FUN_004a08e0.c line 1255) end in
`BroadcastCommand(3, nav)` and `SelectNone` (lines 1270-1271; 0x004A4A75 and
0x004A4A80). The row checks all 35 bytes from 0x004A4A64 (a single match in
the image), and each redirect checks its E8 target (0x004A7050, 0x004A6D50).
SelectNone is redirected first and the pick only after it; the option is
available only when both are in. `NavPickHook`:

1. Not CMD_GO, the option off, or no picked rig in the selection: the stock
   BroadcastCommand.
2. Otherwise, for each commandable selected unit (the stock gate, vtable
   +0x38; FUN_004a7050.c lines 11-13):
   - not a picked rig: the stock per-unit `GameObject::SetCommand(3, nav)`
     0x004DBD60;
   - a picked rig whose picked entry is disabled: refused (the build menu
     disables what the team cannot afford);
   - otherwise `ConstructionRig::GetCommand(&navPos)` 0x0049D230 (thiscall,
     ret 4). It sets the drop matrix `+0x378` with the player's facing
     (`SetConstructionMatrix` 0x0049CF90, FUN_0049d230.c line 39; the height
     comes from the terrain), runs CanBuildHere 0x00466E50 (line 48: blocked
     cells, slope variance, overlap with buildings and turrets) and, for
     COMM/TURR/SHLD, requires a friendly power plant in range (lines 56-81).
     8 (CMD_DROPOFF, 0x0049D4E2) means valid; anything else is refused.
   - On 8: `GameObject::SetCommand(0x15 CMD_BUILD, &navPos, class, 0)`
     0x004DBE70. It builds the AiPath from the rig to the nav itself
     (FUN_004dbe70.c lines 26-37), so `where` is never 0. RigProcess drops a
     BUILD without one (FUN_0049dc90.c lines 64-74, `case 0x15`). This is
     the call the AI and Lua BuildAt use (1.5 `Units_SOrderConstruct`).
3. Any refusal plays `mnu_buzz.wav`, the stock "cannot drop here" click
   (FUN_004a08e0.c line 564), and logs (budgeted) the rig and the reason.
4. When rigs were refused and nothing else was ordered
   (`KeepSelectionAfterNavPick`), the SelectNone that follows is skipped, so
   the selection, pick included, survives and the player can pick another
   nav. Otherwise SelectNone runs as in stock.
5. Ping: a build pings the nav once as CMD_BUILD (yellow). With no build, the
   GO to the other units pings green, as the stock broadcast would.

**Facing.** The player's, as the stock hover quad shows it (GetCommand line
39). Navs carry an arbitrary yaw, so their own facing is not used.

**After the build.** SelectNone calls the rig's Deselect, which PRODMENU
forwards to ConstructionRig::Deselect 0x0049CCD0 (clears the ModeList active
slot), so the pick should be gone when the rig is selected again
(UNVERIFIED live). A rig that is reselected and given a new pick before it
starts building gets a new drop matrix from the hover query, as with a
stock drop (UNVERIFIED which placement wins).

**Affordability.** Refused while the picked entry is disabled. Whether the
rig's UpdateModeList refreshes the enabled bit while the rig stays selected,
and how Producer start handles a team that cannot pay when the rig arrives,
are UNVERIFIED.

**BZP caveat.** BZP's SBPAi.lua (lines 772-790) notes that a BUILD issued
while the rig was on GO "will not stop at its destination", and forces STOP
within 80 m. The cause is UNVERIFIED (BuildGoto 0x0049E3D0 stage logic, or a
stale current order); see checklist item 16.

**BZP maps.** BZP (Workshop 3406347034) has its own nav builds, Shift+T and
B. Until 1.0.0.99 ours took the order and the keys first, so BZP's never ran.
`CoopGameplay::RtsKeysAllowed()` now keeps Remote Target and Build at Nav off
in network games (co-op maps aside) and on any map whose script requires
BZP's modules (`CoopMap::IsCurrentMapBzp`), offline included. On a BZP map
none of the RTS action keys is taken.

**Co-op (UNVERIFIED live).** Only local rigs are ordered (never a
replica), and the stock human drop gives the same `SetCommand(where)` on the
owner, so no new packet is sent: 0x004DBE70 forwards to the network only
for a replica (FUN_004dbe70.c lines 40-42). Whether the drop matrix and
class reach the other machines before the building replicates is
UNVERIFIED; live-test host and client.

## Satellite follow (Shift+C)

`[Gameplay] RtsFollowCamera` (default OFF, Options > Commands > RTS Overlays > Satellite
Follow; key `RtsFollowCameraKey`, default C, used as Shift+C).

- **What it does.** In the satellite view, Shift+C follows the first
  selected own unit (never the piloted vehicle), else the player's own
  vehicle. Shift+C with another own unit selected first switches to it;
  Shift+C on the unit already followed, or with nothing selected while
  following, stops: it clears the view's tracked unit (+0x3C), as stock
  mouse panning does, so the view stays put. Panning with the mouse or
  plain C also ends the follow. Leaving the satellite view, or the unit dying or being
  removed (its handle no longer resolves), stops it; the pause menu, a shell
  screen or the editor only hold it. Mission load drops it. Rules:
  `FollowKeyTarget` and `ClassifyFollowTick` in
  `include/rts_commands_policy.h`.
- **How.** The key calls the stock `OverView::SetObject(GameObject*)` (0x00588970,
  thiscall; bsim 0.9976 against BZ 1.5 `OverView::SetObject` 0x004D3167) once
  on the global OverView (0x009C9170). It writes the object at +0x3C
  and copies its `GetPosition` (interface slot 0xC, `[obj+0x18]`) into the
  view centre at +0x44..+0x4C, which the satellite camera matrix
  (0x00588A40) reads; the stock satellite setter (0x0061BD20) makes the
  same call once on entry, through `OverView_SetObject(handle)` (0x00588BA0,
  called at 0x0061BDB6). The OverView pointer is not a raw address in the
  code: the `OverViewSetObjectByHandle` row pins that wrapper's bytes, the
  OverView is its `mov ecx, imm32` operand (+0x11), and its call (+0x15)
  must reach the separately guarded `OverViewSetObject` row, or the part
  stays stock and the option is marked unavailable. SetObject has no null
  check, so it is only called with an object `GetObj` just resolved, under
  SEH.
- **Key.** Taken only while the option is on and the satellite view is up
  (`IsSatelliteOverviewActive`: View_Record Current_View == 3). Plain C
  stays stock (`center_player` in the satellite view, input.map
  `+ program ControlMode`); Shift+C is swallowed only behind that gate, so
  it stays stock elsewhere (pitch_up has no Shift exclusion).
- **Multiplayer.** Local camera only on the player's own units; no packet,
  no gate.
- **UNVERIFIED live.** Mouse panning while following (needs a real cursor).

## Command pings for unit-menu orders

`rts_markers.cpp` pings orders where `ControlPanel::BroadcastCommand` runs.
A unit-menu pick (Follow, Get Repair, Get Reload, Rescue, Recycle, and the
smart modes) goes through `DispatchMode` and the unit's `ExecuteMode`
instead, so `DispatchHook` snapshots each selected unit's pending order
(`GameObject +0xC8..+0xD7`: flag, what, who handle, path; FUN_004dbd60.c
lines 20-34) before the pick and, after it, calls
`NotifyRtsMarkersCommand(what, who)` once, for the first own unit whose
order changed and names a target object. The smart Defend-target pick
(`BroadcastHook`) skips the stock BroadcastCommand, so it calls the same
entry once. `RtsCommandPings` and the local-panel gate apply as for the
broadcast pings. An order without a target object (Hunt) gets no ping.

## Keys

- **Filters.** Keys are filtered as QuickSave does: a window-procedure
  subclass plus a `PeekMessageA` import hook. A latch swallows the
  autorepeats and the keyup of a swallowed keydown.
- **When they act.** Only in a live, interactive world: not in the pause
  menu, the shell, the map editor (`InputEditModeFlag`), or while a legacy
  text editor (in-mission chat, ally prompt) has focus
  (`LegacyTextEditorFocusLookup` 0x00823CE0, shared with the Ctrl+= HUD
  toggle as `HudVisibility::TextEditorFocused`; a failed bind or a fault
  counts as focused, so the key stays the game's). The world tick must have
  run in the last 500 ms. Ctrl and Alt chords are never taken.
- **Where they run.** The filter only queues the action. The actions change
  the selection (`SelectAdd` calls the object's OnSelect, vtable +0x20),
  the player's target and unit orders, so they run from
  `RunDeferredSceneMutations` at frameStarted, outside the render-queue
  traversal. Only while that drain is not installed do they run in the
  world render-queue tick, as the other drained features do.
- **Clashes.** A key equal to the Rally Point key is left to rally (rally
  wins). Rebinding refuses modifiers, digits, F1-F10, Space, Tab, Alt,
  Enter, Esc, the rally key, another RTS key, and, for the Shift actions, a
  Shift-only QuickSave chord. The other way round, rebinding the rally key
  refuses any RTS key, and rebinding QuickSave/QuickLoad refuses a chord an
  RTS filter takes (the plain key, or Shift+key for Shift+T and Shift+X).
  Binding a stock gamekey action to such a chord saves it with a warning
  that the RTS action takes it in missions.
- **Stock binds.** Stock binds X, Z, J and plain B to nothing (gamekey.map,
  input.map). F is pitch_down, which is why area select is on X. C is
  center_player in the satellite view, so follow takes only Shift+C.

## Live checklist (not yet run)

1. Ctrl+1 group of wingman + walker + APC + howitzer: Hunt, Follow Close and
   Defend show; Hunt moves only the wingman; the walker and APC keep their
   orders.
2. Damage one unit: Get Repair shows and goes only to that unit.
3. Shift+T cycles the target over the selection; T still targets ahead.
   B cycles the buildings, newest first.
4. X adds same-type units within 100 m; Shift+X within 200 m; it also works
   in satellite view.
5. Z holds; with Shift held the Defend entry reads Hold, and clicking it
   (or pressing its number) holds and deselects.
6. In multiplayer, Hold, Shift+T, B, X, Build at Nav, the mixed-selection
   menu and smart Repair/Reload are inert and the rest work. On a BZP map,
   offline too, BZP's own Shift+T, B and nav build work.
7. Open the in-mission chat line (and the ally prompt) and type B, X, Z and
   Shift+T: every letter reaches the text and no RTS action fires.
8. Unit-menu Follow, Get Repair and Recycle each draw one yellow ping on
   their target; the smart Defend-target pick draws one too.
9. B cycle order: with three buildings built in a known order, B visits
   them newest first and wraps around (review N2).
10. Shift plus the Defend entry's number key (Shift+digit) holds and
    deselects exactly like the Shift+click, and with `RtsHold = 1` it opens
    the stock submenu (review N8).
11. Rebinding: the rally key refuses B; QuickSave refuses Shift+X; binding a
    stock action to X saves with the RTS clash warning.
11a. Idle units: J selects one idle unit and repeated presses cycle; Shift+J
    selects all; with none idle it buzzes. With `RtsIdleUnitAlert = 1`, a
    unit finishing a move plays ping.wav at most every 5 s. In
    `openshim.log`, `idle state` lines show whether tugs and constructors
    read idle=0 while they work.

11d. Ammo and scrap alerts (`RtsAmmoAlert = 1`, `RtsScrapFullAlert = 1`,
    `RtsIdleUnitAlert = 0`, so the pass runs without the idle alert):
    as NSDF, let a wingman fire until under 5% ammo: `abetty5.wav` plays once
    and `ammo alert handle=... ammo=<cur>/<max>` is logged; note its words
    (UNVERIFIED). A second unit running dry inside 30 s stays silent. Reload
    the first unit and empty it again after 30 s: it alerts again. A unit
    that starts the mission empty, scavengers and tugs never alert. Collect
    scrap until full: `avrecyvn.wav` plays once with `scrap full alert`; spend
    some and refill inside 60 s: silent; after 60 s: it alerts. Start a
    mission with full scrap: silent. Repeat both as CCA (`sbetty5.wav`,
    `svrecyvn.wav`). With both options off, nothing plays. The `Baseline`
    line lists both options.

11c. Quick commands (`RtsQuickCommands = 1`, single player, NumLock on):
    select a group (F1-F7), press Numpad1: the units follow the player and
    one ping shows; Numpad2: they defend; lock a target, Numpad3: they
    attack it (check a wingman, a tank and a turret; note any that refuse in
    the log line; an ally or own-team target buzzes); Numpad5: they stop. The selection stays after each. With
    nothing selected, or Numpad3 with no target, the buzz plays. With the
    option off nothing happens. Rebind a row to another key and back; the
    ini holds `Numpad1`. In multiplayer the keys do nothing.
    `openshim.log` shows the `quick commands enabled=` line.

11e. Person orders (`RtsPersonOrders = 1`, single player): aim at an own
    soldier: the reticle offers Select; click: it is selected and the menu
    shows Go To, Follow Me, Attack, Defend. Go To a spot: it walks there.
    Aim at another pilot of yours on foot, select it and Go To
    an empty craft: it gets in on arrival. Follow Me with an empty craft
    nearby: it follows and does not get in. X over a soldier adds nearby
    soldiers; J picks idle ones; no idle alert plays for them. Option off or
    multiplayer: persons are not selectable. `openshim.log` shows the
    `person orders enabled=` line.

11f. Gun tower orders (`RtsGunTowerOrders = 1`, single player): aim at an
    own gun tower: the reticle offers Select; click: it is selected. Aim at
    an enemy in range: the reticle offers Attack; click: the tower fires on
    it. Repeat in the satellite view (click a tower, then right-click or
    click an enemy). After the target dies, does the tower pick its own
    targets again? A turret tank (avturr) still selects and attacks as
    before. An own tower out of power-plant range is not selectable;
    build a plant in range and it becomes selectable. Option off or
    multiplayer: towers are not selectable.
    `openshim.log` shows `gun tower orders enabled=` and two
    `TurretCraft ... slot ... hooked` lines. Person orders: click an own
    soldier in the satellite view: it is selected.

11b. Satellite follow (`RtsFollowCamera = 1`): enter satellite, select a
    moving unit, Shift+C: the view stays on it. Select another unit and
    Shift+C: the view switches. Shift+C again: it stops and the mouse pans
    as stock. With nothing selected, Shift+C follows the player. Exit the
    satellite view and re-enter: no follow. Kill the followed unit: the
    follow stops, no crash. Plain C still centres on the player; outside
    satellite, Shift+C is stock. `openshim.log` shows `follow camera on` /
    `off (...)` lines.

### Build at Nav (not yet run)

12. Select a rig and pick a building: Go To Nav reads "Build at Nav". With
    no pick, or with the option off, it reads "Go To Nav". The submenu opens
    as in stock.
13. Valid nav (flat, clear, in power range for a gun tower): the rig drives
    to the nav and builds there, facing the way the player faced when
    picking; the menu deselects; one yellow ping on the nav. Repeat with the
    number keys instead of the mouse.
14. Invalid navs, each refused with the buzz while the selection (and the
    pick) stays, and `openshim.log` names the reason: a steep slope; a nav on
    top of an existing building; a gun tower, Comm Bunker or shield away
    from any power plant.
15. Mixed selection (a rig with a pick plus two wingmen): the wingmen go to
    the nav and the rig builds. With an invalid nav the wingmen still go,
    the rig buzzes, and the selection clears (stock).
16. BZP caveat: order the rig on a long Go, then Build at Nav while it is
    still moving. Does it stop and build at the nav, or overshoot?
17. After the build, reselect the rig: which build-menu entry is active?
    Pick a building and Build at Nav again before the first one finishes.
18. Affordability: pick a building, spend the scrap elsewhere until its
    entry greys out, then Build at Nav: refused. Also check what happens
    when the scrap drops after the order but before the rig arrives.
19. Co-op map, host and client: each player's rig builds at a nav; the
    building appears on both machines in the same place, with the same
    facing.
20. After a refused and an accepted Build at Nav, look around the player:
    does the stock placement quad stay drawn at the nav (the hover query
    moves it there) until the next hover? Also check that a refused query
    does not move the rig's later stock drop.
