# Skirmish slow-load mission-source check

- **Result:** Pass. Fresh `multst01.bzn` spawned player `bvtank` + `bvrecy` and AI `svrecy` (plus FFA `avrecy`); QuickSave (`Ctrl+Home`) wrote `Save\quick.sav` (210,706 bytes); loading `Save\quick.sav` logged `[SKIRMISH] loaded game (team 2 producer present, mission time 2 s): no spawn` and `[SAVESIDE] objective "skirmish.otf" has its text back` without double-spawning; a subsequent fresh `multst01.bzn` spawned normally again.
- **Setup:** GOG 2.2.301, DX11, windowed background (`OPENSHIM_NEVER_ACTIVATE=1`, `OPENSHIM_SKIRMISH_TEST_MAP=multst01`), DLL SHA-256 `4C6523D830A2`, 3 runs (fresh `.bzn` + QuickSave, `Save\quick.sav` load, fresh `.bzn`).
- **Not covered:** An artificially >10 s slow `.bzn` load exceeding `kLoadedGameTime`, pause-menu Restart button (exercised fresh `.bzn` load instead), or a save where the AI already lost all producers before reload.
- **PR, test mission:** #1956, `multst01.bzn` / `Save\quick.sav`
