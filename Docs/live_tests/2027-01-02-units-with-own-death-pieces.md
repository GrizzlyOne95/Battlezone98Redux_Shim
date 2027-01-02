# Units that bring their own death pieces

- **Result:** Pass. With the Explosion Chunks mod loaded, OpenShim 1.0.0.103 as installed cut all ten killed units a second time (22 mesh cuts or gib sets). The branch build cut none of the nine whose ODF throws pieces, and still cut `bvraz`, which has no chunk ODF, and the camera pod. Same ten deaths, clean exit, no engine errors.
- **Setup:** GOG test copy, `ChunkMeshes`, `SkinnedGibs`, `FractureOnePiece` and `FracturePerPart` all 1. DLL SHA-256 `54E4CFF731BA` (branch) against `EB9566A1109F` (installed). The mod's files and the lcbench world in one addon folder. One run each.
- **Not covered:** ChunkMeshes on with gibs and fracture both off; DX9; multiplayer; ISDF Chronicles, which bundles some of the same files.
- **PR, test mission:** this PR, `lcbench_chunkpack/chunkpack.lua`
