# Satellite drag box takes units past the tenth of a category

- **Result:** Pass (A/B). Spawned 13 friendly `avtank` units around the player (10 slotted + 3 slotless) and performed a real foreground `SendInput` drag across the satellite view (`1600x900`). With `ExtendedUnitCap = 1`, `openshim.log` logged `[RTS] satellite drag select: 0 person(s), 0 gun tower(s), 3 unit(s) without a slot added`, and `BZLogger.txt` reported `total=13 selected=13 slotted=10 slotless=3`. With `ExtendedUnitCap = 0`, `openshim.log` logged `[OVERFLOW] ExtendedUnitCap off` with no slotless units added, and `BZLogger.txt` reported `total=13 selected=10 slotted=10 slotless=0`.
- **Setup:** GOG 2.2.301 (`Instance3` copy, independent `plugins\`), single player, DX11, foreground windowed (`1600x900`, `RawMouseInput = 0`, `OPENSHIM_TEST_SATELLITE_VIEW=1`), DLL `D3C7D36D88E2`, 2 runs (A/B) after 1 fixture-fix run (`SetVector` needed for `BuildObject`).
- **Not covered:** Defense/Utility slotless categories, co-op with host `ExtendedUnitCap`, DX9/OpenGL, Shift-drag additive selection.
- **PR, test mission:** #1958, `lcbench.bzn` with temporary probe Lua (`SetVector` 13-tank grid).
