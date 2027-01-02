# BZRHarness DLL / renderer version mismatch guard (#1965)

- **Result:** Pass. `Test-BZRRendererVersionCheck.ps1` and `Test-BZRLaunchLockPerInstall.ps1` passed. Against real local installs: `Start-BZRGameProcess` refused `C:\BZRCoop\instances\Instance2\Battlezone 98 Redux` before spawn (`winmm.dll 1.0.0.102` vs `plugins\openshim.dll 1.0.0.103`), `Assert-BZRMatchingRendererFiles` passed on matched `Instance3` (`1.0.0.96` + 9 `OSE_LegacyTerrainWaveParams` entries) and Main GOG (`1.0.0.103` + 2 entries), and `Start-BZRGameProcess` launched and exited Main GOG cleanly.
- **Setup:** GOG 2.2.301 + `Instance2` + `Instance3`, windowed background (`BZR_FORCE_WINDOWED=1`), commit `8022eaa52`, 1 live launch + 3 install guard checks.
- **Not covered:** Live launch refusal against a `<1.0.0.97` DLL paired with post-1.0.0.97 2-param renderer files on disk (covered by `Test-BZRRendererVersionCheck.ps1`).
- **PR, test mission:** #1984, `/nointro` main menu smoke
