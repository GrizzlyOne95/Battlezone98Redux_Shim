# Chunk proxy payload mesh group isolation (#1975)

- **Result:** Pass (A/B). Placed a 10 MB decoy `chunk1.mesh` (copy of `ivvoyprb.mesh`) in `addon\lcbench\chunk1.mesh` with `[Gameplay] ChunkMeshes = 1` and destroyed 4 `avtank` units. Baseline `1.0.0.103` (`EB9566A1109F`) resolved `chunk1/chunk1.mesh` from `Modable` onto the decoy (`OGRE EXCEPTION: Cannot locate resource ivvoyprb.skeleton in resource group Modable... Unable to load skeleton ivvoyprb.skeleton for Mesh chunk1/chunk1.mesh`). PR #1987 loaded `chunk1/chunk1.mesh` cleanly from `OpenShimChunkPayloads` with 0 Ogre errors and no `ivvoyprb` reference.
- **Setup:** GOG 2.2.301 (`C:\BZRTest\GOG4`), single player, DX11, windowed background (`[NOACTIVATE]`), 2 runs (A/B). Temporary decoy mesh, Lua probe, and `Save\*` restored by hash.
- **Not covered:** DX9 renderer, `CreateShimOwnedStockMeshObject` (`intro_cockpit` / `producer_rally_points`) fallback path, multiplayer.
- **PR, test mission:** #1987, `lcbench.bzn` (temporary `addon\lcbench\chunk1.mesh` + probe Lua)
