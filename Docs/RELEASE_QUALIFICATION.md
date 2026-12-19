# OpenShim Release Qualification

This checklist is the final artifact-level gate for a public OpenShim release or Workshop payload. It supplements CI: automated tests qualify source and build output, while this matrix qualifies the exact frozen files that will be distributed.

## Release identity

Record before testing:

- tag / candidate commit SHA
- `winmm.dll` SHA-256
- `patches.json` SHA-256
- `openshim.ini` SHA-256
- `openshim.ini.example` SHA-256
- Campaign Reimagined / Workshop payload revision when applicable

Do not mix files from different commits or tags. The DLL, patch table, and configuration shipped to Workshop must come from the same qualified release candidate.

## Automated gate

The candidate must pass the repository's normal Build Win32 workflow, including:

- network safety baseline validation
- pinned Ogre header setup
- Ogre profiler algorithm tests
- INI/config tests
- complete CTest regression suite
- DX11 Enhanced FXAA shader compilation
- DX11 Enhanced special refraction shader compilation
- Release | Win32 MSBuild
- release output/hash verification

A tagged GitHub release must pass the same gates before publication.

It also needs a passing qualification record in the tagged tree (see "Qualification record" under the mode-transition stress below); `release.yml` does not publish a `v*` tag without one.

## Running test jobs side by side

- Give every test job a frozen copy of the build. A rebuild while a job copies from `bin\Release` stops that job, or changes the build between its cases.
- Run one job with network steps at a time. The co-op harness, the stress plans' `mp_host` steps and a local dedicated server all need TCP port 1337.
- Two games at once are fine otherwise, from separate installs, but not for timing or frame-rate checks.

## DXBC seed pack

Before freezing the candidate, rebuild `resources/renderer/enhanced/openshim_dxbc_seed.pack` with the release DLL: `pwsh -NoProfile -File tools/Build-DxbcSeedPack.ps1 -Dll <release openshim.dll> -Verify` (about an hour on GOG; it warms the shell, Instant Action, the LAN game room and every Campaign Reimagined mission from an empty cache). Seed entries only hit when the DLL and shader sources match the build that produced them, so any shader or D3DCompile change since the last pack makes it stale. Commit the new pack when its verify line shows the CR mission compiling few or no shaders. If only the verify step failed, rerun it alone with `-VerifyOnly` (a few minutes).

## GOG 2.2.301

Test the exact release candidate files on the supported GOG executable.

### DX9

- startup to shell
- OpenShim Options (Options → OpenShim Options) opens, every category screen opens, and values are clickable
- keybindings page opens and values are clickable
- campaign mission launch
- Instant Action launch
- save, load, restart
  (`reverse_engineering/test_cr_saveload.ps1` automates this for every CR
  mission: a menu save and an OpenShim autosave per mission, each loaded in a
  fresh process and held past its first Updates)
- return mission -> shell -> mission
- clean process exit and relaunch

### DX11

Repeat the DX9 smoke matrix, then additionally verify:

- renderer/profile selection matches configuration
- no new Ogre/resource collision on campaign/mod transitions
- no obvious Enhanced/Redux profile contamination

### Input

- `RawMouseInput = 0`: legacy path behaves normally
- `RawMouseInput = 1`: raw-input path takes effect after restart
- settings UI restart requirement is correctly communicated

### Campaign thumbnail crash guard

Exercise the known malformed BITMAPV5HEADER case through the full lifecycle:

1. open/select the malformed thumbnail
2. navigate away
3. reselect it
4. close the campaign/list UI
5. reopen it
6. reselect it and launch if applicable

Acceptance:

- no crash
- bounded `[BMPFIX]` handling
- no stale/half-created material after navigation/reopen/reselect

### Display stress

Run once per candidate on a throwaway profile, on DX9 and DX11, windowed first and then
fullscreen. Launch one test game with the harness helpers (`reverse_engineering/BZRHarness.ps1`),
then:

```powershell
powershell -File reverse_engineering\Run-BZRDisplayStress.ps1 -Cycles 10 -ReportPath $env:TEMP\display-stress.json
```

Each cycle sends Alt-Tab, Alt-Enter, the fullscreen/windowed toggle key if the build has one
(`-ToggleVk <vk>`; skipped by default) and, with `-EditMode`, Shift-F9, waits, and reports per step: process exit
(CRASH), not responding for `-HangSeconds` (HANG), a new `.dmp` or new crash lines in
`openshim.log` (CRASH-LOG). The script never launches the game, caps at one process, closes it
with WM_CLOSE at the end or on timeout, and never force-kills it (AGENTS.md display-stack rule),
so a game that ignores WM_CLOSE must be closed by hand.

Shift-F9 only works in `/edit` mode (the editor). Launch the test game with `/edit` and pass `-EditMode`;
the script checks the running game's command line for `/edit` and refuses otherwise. Without `-EditMode`
the Shift-F9 step is skipped and the script says so.

Acceptance:

- 10 cycles complete with no CRASH, HANG or CRASH-LOG on the Alt-Tab, Alt-Enter and toggle steps
- the game still renders and responds to input afterwards, and exits cleanly
- with `-EditMode`, a failure on the Shift-F9 step is reported as `KNOWN-300`: it is the open editor task-mode crash
  (`Docs/Archive/2026/ROADMAP_CODE_VALIDATION_20261007.md`, item 300), not a new regression. It does not fail
  the gate (the run stops there with `Known300Stop` set, so run the remaining cycles on a relaunched game if needed), but any change in its behavior from the previous candidate needs explaining

### Mode-transition stress (unattended)

Run once per candidate, on DX9 and DX11, with Campaign Reimagined and the "Legacy Instant Action" addon
installed. It needs no input and can run while Windows is locked. One game process works through a plan of
CR missions, Instant Action maps, hosted one-player multiplayer games and main-menu idles, returning to the
main menu between loads, to catch stale pointers and use-after-free across mode transitions:

```powershell
powershell -File reverse_engineering\Run-BZRModeStress.ps1 -Renderer DX11
powershell -File reverse_engineering\Run-BZRModeStress.ps1 -Renderer DX9
```

`-FrameCapture "<frame>,<frame>"` takes a frame list (passed through as `OPENSHIM_FRAME_CAPTURE`); captures work on DX11 only.

The script takes `bzr_livetest.lock` (it refuses if the lock exists), runs `Assert-BZRSafeToLaunch`, and
launches the game windowed with `OPENSHIM_MODE_STRESS_PLAN`, `OPENSHIM_NEVER_ACTIVATE=1` and
`OPENSHIM_SOAK_TELEMETRY=1`. The native driver (`src/patches/mode_stress_driver.cpp`) replays the stock shell
button handlers from a frame listener and logs `[MODESTRESS] step i/n <kind> <arg> begin|launched|ready|end`.
It exits through the main-menu exit button after `[MODESTRESS] done`. On a timeout the script closes the game
with WM_CLOSE (`Stop-BZRGame`), then force-kills its own windowed process if that fails; if even that fails it
keeps the lock and config backups. The default plan is
`reverse_engineering/mode_stress_default.plan` (grammar in `include/mode_stress_plan.h`); pass `-PlanPath`
for another one.

An `mp_host <map.bzn> <seconds>` step hosts a multiplayer game in the same process, through the stock path:
it starts OpenShim's in-process no-sign-in LAN host, selects it as the server, waits for the network, calls
the stock Multiplayer button into the lobby, creates a game with the lobby Create button's direct branch,
picks the map in the game room, presses launch, holds for `<seconds>` after the sim loop runs, leaves the game
like the abort button, backs out of the room and lobby with their Back buttons, and stops the host. Each
stage fails as `[MODESTRESS] FAIL mp_host:<stage>` (`rows`, `no-auth-lan`, `host-start`, `select`,
`network`, `lobby`, `create`, `map`, `launch`, then the shared `load`/`leave` stages). Stock refuses a
one-player launch while Sync Join is on (CanLaunchGame `FUN_00573d00`) and ends a one-player game, so for a
plan with `mp_host` the script sets `OPENSHIM_DISABLE_SYNC_JOIN_DEFAULT_ON=1`, `multi.ini` `syncJoin=0` and
`openshim.ini` `[Network] NoAuthLan=1`, and restores both files afterwards. It does not cover a second
client joining; that stays with the two-client checks below.

A `ui <screen> <seconds>` step opens an OpenShim shell screen from the main menu and clicks each control its
registry row in `mode_stress_driver.cpp` (`kUiScreens`) lists. The clicks go into the stock shell mouse
entries the window procedure calls (`FUN_005d4fe0` press, `FUN_005d5030` release; rows
`ModeStressShellMousePress`/`Release`), so they take the stock `cUI_View` hit-test route; no handler is called
directly. A "hit" control only proves the route: every listed button's click slot is swapped for a recorder
for that one press and release and put back in the same frame, so a destructive button never runs. A "click"
control runs its real handler, clicked once while every other listed button records, and must open the
screen the row names. The step then backs out to the main
menu; `<seconds>` is its time limit. `ui campaign_reset` opens the first stock campaign that has progress
(the profile needs one), clicks RESET PROGRESS, hit-tests Restart (when built), Erase and Back, and clicks
Cancel; progress is never reset. Failures log `[MODESTRESS] FAIL ui:<screen>:<control>:<stage>`, with
control `-` for the step itself. Stages: `rows`, `wrapper`, `menu`, `open`, `find`, `type`, `rect`,
`inject`, `hit` (the click reached no listed button), `wrong-control`, `effect` (a click did not open its
screen), `left-screen`, `close` and `timeout`. A new screen joins with one registry row.

`qsave <seconds>` and `qload <seconds>` steps follow a `mission` or `ia` step (or each other) and run in its
mission, which then does not leave until the chain ends. They queue the same request as the QuickSave and
QuickLoad keys, so `[QuickSave] QuickSaveEnabled` must be on. `qsave` waits up to 15 s for `Save\quick.sav`'s
write time to change and logs `saved`; `qload` logs `load-requested`, waits for the sim loop to stop and run
again, and logs `reloaded`. Each then holds `<seconds>`. The runner backs up the player's `Save\quick.sav` and puts it back afterwards (or deletes the run's save when there was none). Failures log `[MODESTRESS] FAIL qsave:`/`qload:`.

A `luacheck <map.bzn> <seconds> <tag>` step automates a script-API check (#1316). The driver loads the map as an
Instant Action step (`include/mode_stress_plan.h` keeps the tag and nothing else changes natively); the map's
own mission Lua runs the check, for example an EXU `tests/runtime/*.lua` script, and prints `[<tag>] ... PASS`
lines. The runner reads the tag from the plan and fails the step as FAIL-CHECK when no such line falls inside
the step's window in any log the run wrote (attributed by timestamp, as the log scan does); a `FAIL`, assert or
Lua error line already fails it as FAIL-LOG, and a missing mission Lua as FAIL-FIXTURE. The report's step entry
carries `checkTag` and `checkPassLines`. No check mission ships yet, so the default plan has no `luacheck`
step; UNVERIFIED: which log a mission's `print` reaches and whether its lines carry a timestamp the runner can
attribute (a line with no timestamp counts for the step of the last timestamped line before it).

A `display <cycles>` step posts Alt+Enter to the game window twice per cycle (`WM_SYSKEYDOWN`/`UP`
`VK_RETURN` with the Alt context bit, as `Run-BZRDisplayStress.ps1 -InputMode Post` does), so the window ends
in the mode it started in. It runs on the main menu, or inside the running mission when it follows a
`mission` or `ia` step or sits in a `qsave`/`qload` chain (which may then go on after it). It logs `ready`,
then `toggle` for each post and `settled` 3 s later, and fails (`[MODESTRESS] FAIL display:`) when the
window's caption did not come or go, the window is gone, or the mission or main menu it ran on was lost.
On DX11 each toggle should also log `[DX11 Fullscreen] setFullscreen(...) applied`. It does not check the
window geometry; `Run-BZRDisplayStress.ps1` does.

Every log the game writes (`logs\*.log`/`*.txt` including `openshim.log`, `BZLogger.txt`,
`BZOgreLogfile.log`, `exu.log` and `openshim_crash.log`, plus the root `BZLogger.txt`) is snapshotted
before launch, and only the new content is scanned. Error, exception, fail, assert, crash, first-chance and
notable warning lines are de-duplicated, counted, and attributed to the step they happened in by
`[MODESTRESS]` markers and timestamps. Lines matched by `reverse_engineering/mode_stress_known_log_noise.txt`
are still printed with counts under "Allowlisted". Every rule there must say why its line is benign. The
report is `openshim_test_results\modestress_<renderer>_<stamp>\mode_stress_report.json`, with the new log
segments copied next to it. After you edit the allowlist, re-score a run without relaunching:
`Run-BZRModeStress.ps1 -AnalyzeOnly <report dir>`.

The patcher logs one `[PATCH-STATUS] name=<patch> state=applied|skipped|failed reason=<why>` line per patch
per apply pass. The report's `patchSites` section counts them and lists the failed names; the run fails as
FAIL-PATCH when any patch is `failed` or when the log has no such lines (fail closed). There is no allowlist
for this: a patch that cannot apply on a supported build is a release blocker, not noise.

Faction engine flames have regressed several times through stale sprite-table handles (#1120, #1124: CR's
`spritea.st` rows shift the table between missions, so a cached blue handle named `exhaust_r.0`). The script
turns faction jet flames on (`OPENSHIM_FACTION_JET_FLAMES=1`), and while `OPENSHIM_MODE_STRESS_PLAN` (or
`OPENSHIM_ASSERT_JET_FLAMES=1`) is set the shim logs one line per ODF per mission (24 at most):
`[FLAME-CHECK] odf=<x> faction=<f> final=<colour> handle=<h> sprite=<name> expected=<name|stock> result=ok|FAIL`.
`sprite` is read from the engine's live sprite table at the handle the routed flame manager draws with;
`expected` is the first candidate for that colour present in the table now. The line also fails when faction
flames are on, neither EXU nor the ODF overrides the colour, the ODF prefix is a/c/b and the craft kept the
stock flame. A `[FLAME-CHECK] unavailable` line (sprite table or lookup not bound) counts as a failure. Each
step's `flames` section has ok/fail counts and the failing lines. The script also hashes
`plugins\openshim.dll` before launch and after exit and records the shim's `[BUILD] OpenShim version=...
module=...` startup line, because a stale DLL (CR's bundled `mods\3686673790\openshim.dll`) once hid this
exact regression.

Acceptance:

- every step is PASS, the log has `[MODESTRESS] done`, and the game exits on its own
- no FAIL-CRASH (new `.dmp`, process exit or first-chance AV), FAIL-STALL (heartbeat gap or main-loop stall
  over `-StallFailSeconds`) or driver `[MODESTRESS] FAIL`
- no FAIL-PATCH: every expected patch site applied (`patchSites.failed` is 0)
- no FAIL-CHECK: every `luacheck` step logged at least one `[<tag>] ... PASS` line
- no FAIL-LEAK: a `mission` step in a campaign that is not Campaign Reimagined's (id not `cr_*`, e.g. the
  bundled Chronology `bzcmpgns`) built no resource from the CR Workshop folder (`3686673790`); a CR file with a
  stock mission name would replace the stock map
- no FAIL-FLAME: every `[FLAME-CHECK]` line is `result=ok`, and the run has at least one when a mission or
  Instant Action step reached ready
- no FAIL-DLL: `shimSha256` equals `shimSha256After`, and `shimBuild` names the DLL you deployed
- no FAIL-FIXTURE: every plan map resolves in the target install before launch (loose, Workshop or `.zfs`),
  and no log has `Could not load` / `No Lua script`. The harness stops the run at the first such line instead
  of waiting for the load timeout; fix the plan or the install, never the allowlist
- no FAIL-LOG: every flagged line is either fixed or added to the allowlist with a written reason, never a
  blanket pattern; review any change in allowlisted counts against the previous candidate

What the stress run covers per feature and patch is tracked in `Docs/STRESS_COVERAGE.md`. A new feature or patch adds its row there in the same PR (`scripts/check_stress_coverage.py`, CTest `stress_coverage_manifest_check`, fails otherwise).

#### Features-on stress

The default plan runs the default settings, so it never touches a feature that is off by default. Run this plan too, on DX11 and DX9. It clicks through the options hub, nine options pages and Customize Ship, then plays every faction's missions, Instant Action, a hosted game and QuickSave/QuickLoad with those features switched on and the ships painted:

```powershell
pwsh -File reverse_engineering\Run-BZRModeStress.ps1 -Renderer DX11 `
  -PlanPath reverse_engineering\mode_stress_features.plan `
  -IniOverlay reverse_engineering\mode_stress_features.ini `
  -MissionLua reverse_engineering\test_missions\lcbench_stress\features.lua
```

It needs the `lcbench` addon. Acceptance is the same as above. A feature that is off by default joins by adding its key to `mode_stress_features.ini`.

#### Qualification record

A GitHub release used to publish with only CI behind it, which is how 1.0.0.89 (its Skirmish hook broke every
Campaign Reimagined mission, #1276) reached players through OpenShimSetup and `install_linux.sh` while CR's
own release stress kept it off the Workshop (#1311). `release.yml` now publishes a `v<a.b.c.d>` tag only when
the tagged tree has `Docs/qualification/v<a.b.c.d>.json`, written from passing mode-stress runs of that
candidate:

```powershell
python scripts\check_release_qualification.py record --commit <candidate SHA> `
  --report openshim_test_results\modestress_DX11_<stamp> --report openshim_test_results\modestress_DX9_<stamp>
```

`record` refuses a run whose verdict is not PASS, a report without its `plan.txt`, runs of different DLL
versions and a set with no PASS `mission` step from a CR campaign (`cr_*`). Build the candidate with its
version already bumped, since each run's `[BUILD]` line must name the version the tag will carry. Commit the
record, then tag. The workflow's `qualification` job (`check_release_qualification.py check`) fails the
release when the record is missing, names another version, holds a non-PASS run or step, or when the tag
changes any file outside `Docs/` and `*.md` since the recorded commit: qualify a new candidate after a code,
patch-table or config change. The record keeps each run's DLL and exe SHA-256 for the audit trail, but the
gate compares commits, not DLL hashes, because the tag build relinks the DLLs and an MSVC link is not
byte-identical (PE timestamp, PDB GUID). A branch dispatch (dry run) needs no record, and neither does a `v<a.b.c.d>-test` tag: that is the test channel (#1310, `[Updater] Channel = test`), published as a prerelease, which GitHub's `releases/latest` (OpenShimSetup `--update`, `install_windows.ps1`, `install_linux.sh`) skips. Any other `v*` tag form fails the job. CTest
`release_qualification_tests` covers the script.

## Steam 2.2.301

Test the exact same release candidate files on the supported Steam executable.

Minimum smoke matrix:

- DX9 startup + mission launch + clean exit
- DX11 startup + mission launch + clean exit
- settings and keybindings controls
- save/load/restart
- raw mouse toggle with restart
- campaign/mod transition

Any Steam-specific signature/resolver failure is a release blocker unless the affected feature demonstrably fails closed and is intentionally unsupported.

## Multiplayer

Perform at least one real two-machine/two-client qualification. Do not use local-only rendering evidence as a substitute for network behavior.

### OpenShim host + OpenShim client

Verify:

- lobby creation/join
- map transition
- normal vehicle/object replication
- host controls
- no unexpected kick/timeout behavior
- return to lobby / second match where practical

### Mixed OpenShim + stock client

Verify both network tuning policies:

#### `GovernorTuning = OpenShim`

- OpenShim client remains interoperable with stock peer
- measured tuning does not create a new disconnect or throttle regression
- OpenShim host's relaxed auto-kick behavior is understood as intentional

#### `GovernorTuning = Stock`

- strict-parity path leaves stock governor and auto-kick values in control
- no stale OpenShim tuning survives a restart/config switch

### Multiplayer safety gate

While in a network game, verify `[SinglePlayer]` features remain inactive, especially:

- `AttackRevealPerceivedTeam`
- `AiOdfGameplayTuning` (includes bomber range)
- other feature-registry entries intended to hard-disable online

`SatelliteVisibilityFix` (Satellite Fog) is the exception that stays on: it is client-side rendering that only hides enemies from its own user, so it runs online by design.

Where a feature had been active in single-player immediately before entering multiplayer, verify its network transition cleanup restores any modified state.

## Lifecycle / stability

Exercise the release candidate through:

- game -> shell -> game
- save -> load
- mission restart
- mission transition
- shell/mod transition where applicable
- quit to desktop
- relaunch

Watch specifically for:

- stale Ogre entity/resource access
- chunk proxy teardown faults
- loader/shutdown hangs
- phantom BZR process after exit
- configuration migration loops
- stale first-person entity generations

## Release decision

A candidate is releasable when:

- all automated gates are green
- GOG and Steam smoke matrices pass
- the multiplayer matrix passes or any untested multiplayer surface is explicitly excluded from the release
- no new crash, hang, signature mismatch, or state leak remains unexplained
- the exact tested hashes match the files being uploaded to GitHub/Workshop
- `Docs/qualification/v<a.b.c.d>.json` is committed and names the tagged commit or a docs-only ancestor of it

If code changes after qualification, create a new candidate and rerun the affected matrix. Do not carry forward a release PASS across a changed DLL or patch table.
