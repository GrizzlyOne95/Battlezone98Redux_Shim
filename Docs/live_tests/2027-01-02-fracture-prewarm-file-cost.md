# Fracture prewarm: cost of cached parts in a battle

- **Result:** Pass. Mean time per part loaded from the cache (`[FRACTURE] reused ... prepareMs`) 17.5, 6.7 and 4.6 ms with 1.0.0.103; 3.0, 1.1, 1.9, 1.1 and 1.0 ms with the change. Prewarm share of the main thread (HitchLog samples) 14.1%, 4.5% and 2.7% before, about 2% or less after. All runs exit with code 0.
- **Setup:** ISDF Chronicles, `ChunkMeshes`, `FracturePerPart`, `GpuSkinning` and `HitchLog` on, about 40 craft fighting for 57 s. DLL `4827487ce1aa` for the last run; the four before it also held a memory-query change that was dropped because it showed no gain. Old and new runs alternated.
- **Not covered:** DX9, Steam, Proton, multiplayer, leaving the game while a batch is being read, authored gib packs. The old runs got faster from run to run as Windows kept the scan results, so the gain is largest on files not opened recently.
- **PR, test mission:** #PRNUM, `isdfms07`
