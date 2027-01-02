# SkipNonEmissiveGlow near/large occluders and mod terrain (#1979)

- **Result:** Pass (A/B). With `[Fixes] SkipNonEmissiveGlow = 1` on `isdfms12.bzn` looking across `ibcrate1` crates silhouetted over glowing `i12lava`: baseline `1.0.0.103` (`EB9566A1109F`) bled bright red lava glow straight through the upper crates (5,503 crop pixels differing >15, max channel diff 187/255); PR #1986 cleanly occluded the lava behind the crates while preserving glow on unoccluded lava at the edges. Verified on full-resolution `1600x900` crops.
- **Setup:** GOG 2.2.301, single player, DX11, windowed background (`[NOACTIVATE]`), `OPENSHIM_FRAME_CAPTURE=60,120`, `OPENSHIM_FRAME_CAPTURE_SIZE=1600x900`, `OPENSHIM_FRAME_CAPTURE_STEP_MS=50`, 2 runs (A/B). All modified files and `Save\*` restored by hash.
- **Not covered:** Distant small entity skip ratio measurement, DX9/OpenGL, multiplayer.
- **PR, test mission:** #1986, `isdfms12.bzn` (temporary `CameraObject` probe over `ibcrate1` + `i12lava`)
