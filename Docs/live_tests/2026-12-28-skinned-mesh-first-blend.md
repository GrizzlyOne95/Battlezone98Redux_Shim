# First blend of a CPU-skinned mesh (giant stretched sheet)

- **Result:** Pass. A recorder read back the vertices of all 24 `sgmloc00` missiles (ordnance `porcupin`) in the scene from #1945. Old build: exactly 1 of 24 had bad vertices in 2 of 2 runs (and in every earlier recorded run). Fixed build: 0 of 24 in 3 of 3 runs. The missile was bad because it was the first to use its mesh. When its values were huge (up to 1e38) it drew as the giant sheet; when they were zero it was invisible, which is why the sheet came and went.
- **Setup:** ISDF Chronicles `isdfms16` with a staged fight, frame capture at 33 ms steps, old and fixed builds run alternately. Recorder builds: old `61C6D17F8921`, fixed `C9165E2C7F14`. The fixed build without the recorder, `6736CD9722D3`, ran twice with no sheet in the captured frames. Turning the feature off with `OPENSHIM_DISABLE_DX11_SKIN_SOURCE_SHADOW_FIX=1` on an old build also gave 0 of 24, in 2 of 2 runs.
- **Not covered:** the old build drew no visible sheet in the final alternating batch (its bad vertices were all zero), so that comparison rests on the vertex data; the sheet was captured on old builds in earlier runs. DX9, Steam, multiplayer, other skinned meshes.
- **PR, test mission:** Fixes #1945, `isdfms16`

## Bugs

- **Fixed:** the first CPU-skinned entity of a mesh is blended from a buffer that was never unmapped, #1945
