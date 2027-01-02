# Legacy 1.5 HUD radar retry post-mutex verification (#1967) and combined main smoke

- **Result:** Pass (post-mutex Order A + Order B deferral + combined `origin/main` `c9084688c` smoke).
  - **Order A (`LegacyHud = 1`, post-mutex DLL `CC0DA1A49DD7`):** immediate install of all 1.5 HUD hooks (`target cam and command panel art replaced`, `status display replaced`, `radar backdrop replaced`) with clean exit and 0 faults.
  - **Order B (`OPENSHIM_TEST_INIT_DELAY_AT=ResolveBzrHooks 16000 ms`, EXU `SetRadarPresentation(true)`):** `g_radarBindMutex` path installed target cam + status display and deferred radar backdrop once (`radar backdrop deferred (LegacyHudRadarBackdropCall not stock); will retry`) with no mutex deadlock.
  - **Combined `origin/main` (`c9084688c`, DLL `EDABE41AD3B5`, `resources.version=9`):** clean launch, `simStarted=True`, `0` `[STALE-CONFIG]`, `0` Ogre exceptions, `enhancedResources=1`, `[TECHBLDG]` APC null guard + `[PILOTSPEED]` clamp active, clean `ExitProcess(0)`.
- **Setup:** GOG 2.2.301 (`C:\BZRTest\GOG4`), single player, DX11 (Order A/B + combined smoke) and DX9 (Order B probe), windowed background (`[NOACTIVATE]`), 4 runs.
- **Not covered:** Re-observing post-mutex Order B recovery (`SetRadarPresentation(false)` -> `radar backdrop replaced`) under `ResolveBzrHooks` 16 s delay was blocked by the pre-existing `ArtReady()` worker-thread texture creation bug below (recovery was previously verified twice on pre-mutex build `5C5E4AA6C8CD` in `2026-12-29-legacy-hud-radar-retry.md`).
- **PR, test mission:** #1971, `lcbench.bzn`

## Bugs

- **Open:** Pre-existing `legacy_hud.cpp` `ArtReady()` creates 23 Ogre materials/textures (`osh_l15_key_*.png`) on `PatchWorkerThread` when `ResolveBzrHooks` runs after Ogre initializes (`OPENSHIM_TEST_INIT_DELAY_AT=ResolveBzrHooks 16000 ms`), causing `DXGI_ERROR_DEVICE_REMOVED` / `nvwgf2um.dll+0x57317B` crash on DX11 and a hang on DX9. Needs follow-up to restrict `ArtReady()` to the main render thread.
