# Legacy 1.5 HUD radar backdrop deferred bind and retry (#1967)

- **Result:** Pass.
  - **Order B (EXU radar presentation ON before OpenShim binds `LegacyHud`, via `OPENSHIM_TEST_INIT_DELAY_AT=ResolveBzrHooks` `16000` ms):** `lcbench.lua` called `exu.SetRadarPresentation(true, 30, 8)` (`ok=true`), NOPing `0x00494069` before OpenShim bound. When OpenShim initialized `[Display] LegacyHud = 1`, `[LEGACYHUD] 23 legacy 1.5 HUD materials ready`, `[LEGACYHUD] target cam and command panel art replaced`, and `[LEGACYHUD] status display replaced` all installed immediately while `[LEGACYHUD] radar backdrop deferred (LegacyHudRadarBackdropCall not stock); will retry` logged once with no spam. After `lcbench.lua` called `exu.SetRadarPresentation(false)` (`ok=true`) at `t=10s` / `t=12s`, OpenShim logged `[LEGACYHUD] radar backdrop replaced` within 500 ms (476 ms in run 1) with no restart and no faults (verified across 2 consecutive runs).
  - **Order A (usual order, `LegacyHud` binds first):** `[LEGACYHUD] target cam and command panel art replaced`, `[LEGACYHUD] status display replaced`, and `[LEGACYHUD] radar backdrop replaced` installed immediately with no deferral and no faults.
- **Setup:** GOG 2.2.301, single player, DX11, windowed background (`[NOACTIVATE]`), DLL SHA-256 `5C5E4AA6C8CD` + branch `scripts/patches.json` + GOG `mods\3686673790\exu.dll`, 3 runs (1 Order A, 2 Order B). All modified game files, `openshim.ini`, `openshim_community.key`, and `Save\*` restored by hash.
- **Not covered:**
  - EXU taking over and restoring OpenShim's already-installed radar hook in Order A (GOG's installed `mods\3686673790\exu.dll` predates ExtraUtilities PR #250, so it declined `0x00494069` when OpenShim bound first).
  - Visual screenshot diff of the Order B before/after transition (`OPENSHIM_FRAME_CAPTURE` did not capture frames when `ResolveBzrHooks` was delayed past mission start).
  - Toggling `LegacyHud` ON via the in-game Options UI mid-mission, Steam/Proton, multiplayer.
- **PR, test mission:** #1967, `lcbench.bzn` (inline Lua fixture calling `exu.SetRadarPresentation`)
