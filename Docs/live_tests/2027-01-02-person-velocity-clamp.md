# Person::Simulate velocity clamp (#1974)

- **Result:** Pass (A/B). Applied `SetVelocity(pilot, SetVector(30000, 0, 40000))` (50,000 m/s along `(3, 0, 4)`) to an `aspilo` pilot with `PilotFpsAim = 0`:
  - **OFF (`OPENSHIM_DISABLE_PERSON_VELOCITY_CLAMP=1`):** pilot remained at `49,999.00 m/s` on `POST_01` and catapulted off-map (`pos=(13275.9, 2.3, 16871.6)` by `POST_10`).
  - **ON (default):** `[PILOTSPEED] installed Person::Simulate velocity clamp (max=1000 m/s) at PersonVtable slot 15`; normal movement (`5.74 m/s`) was untouched; extreme velocity logged `[WARN] [PILOTSPEED] Person ... (odf=aspilo): speed 50000.0 m/s clamped to 1000 m/s before step` and clamped on `POST_01` to `(599.94, 0.00, 799.92)` (`999.90 m/s`, preserving `(3, 0, 4)` direction) with pilot staying in-bounds.
- **Setup:** GOG 2.2.301, single player, DX11, windowed background (`[NOACTIVATE]`), PR #1989 DLL `A53C435DA8F4`, 2 runs (A/B). All modified files and `Save\*` restored by hash.
- **Not covered:** High-`objDrag` magnet mine catch-up loop live in multiplayer, non-finite `NaN`/`Inf` injection live (covered by `person_velocity_clamp_tests`), `PilotFpsAim = 1` live combination.
- **PR, test mission:** #1989, `lcbench.bzn` (temporary probe Lua)
