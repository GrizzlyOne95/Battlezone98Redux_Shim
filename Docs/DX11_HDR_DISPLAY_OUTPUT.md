# DX11 HDR display output (`[Graphics] HdrOutput`)

Status: experimental, off by default, **not yet run in game or on an HDR
display** (issue #1481). The pure math is unit-tested. The shaders were
compiled once with Wine's HLSL compiler, not yet with Microsoft's, which is
the one the game uses at run time. Everything about how it looks is unverified
until the in-game checklist in the pull request has been walked.

## What it does

With `HdrOutput = 1` on DirectX 11, the game's finished picture is sent to the
display as HDR10 (10-bit, PQ transfer, Rec.2020 primaries) instead of 8-bit
sRGB.

- Menus, the shell, the HUD, movies and every ordinary pixel are placed at
  **paper white** (`HdrOutputPaperWhite`, 200 nits by default), so they look
  the way they do on an SDR monitor of that brightness.
- With **DX11 HDR & Bloom** on (`[DX11Enhanced] HdrPipeline = 1`), scene light
  that was brighter than SDR white before tonemapping (explosions, bloom
  cores, weapon flashes, the sun disc with `HdrSun = 1`) is lifted above paper
  white, up to the display's peak (`HdrOutputPeak`, 0 = ask the display).
- Without HDR & Bloom there is no scene light information, so nothing goes
  above paper white: the picture is a correct SDR picture in an HDR container.

When Windows HDR is off for the game's monitor, the same swap chain shows the
unchanged SDR picture. Turning Windows HDR on or off, or moving the window to
another monitor while the game runs, is followed within about half a second.

## Settings

| Key (`[Graphics]`) | Default | Notes |
| --- | --- | --- |
| `HdrOutput` | `0` | Options > Video > Display Output > HDR Display Output. Restart required. Env `OPENSHIM_HDR_OUTPUT=1` wins. |
| `HdrOutputPaperWhite` | `200` | 80 to 500 nits. Options > Video > Display Output > HDR Paper White. Live. |
| `HdrOutputPeak` | `0` | Nits; 0 = the display's reported peak, 1000 if it reports nothing usable. Highlights never exceed 8x paper white. Live. ini only. |
| `HdrOutputSdrGamma` | `2.2` | Decode gamma for the SDR picture, 1.8 to 2.6; 0 = piecewise sRGB (lighter shadows, how Windows shows SDR windows on an HDR desktop). Live. ini only. |

## How it works

1. **Swap chain** (`src/patches/dxgi_flip_model.cpp`). With `HdrOutput` on, the
   factory hook builds Ogre's swap chain as a flip-model chain with
   `R10G10B10A2_UNORM` buffers. Ogre never sees that: it keeps drawing into an
   8-bit proxy texture in the format it asked for (the same proxy mechanism the
   flip model already uses for MSAA), and `GetDesc` keeps reporting the 8-bit
   format. Exclusive fullscreen is not possible on a flip chain, so with
   `HdrOutput` on a fullscreen start is made windowed and borderless (unlike
   `DxgiFlipModel = 1` alone, which leaves an exclusive start on the stock
   swap chain).
2. **Display probe** (`src/patches/dx11_hdr_output.cpp`). The window's monitor
   is matched to a DXGI output and `IDXGIOutput6::GetDesc1` says whether it is
   in HDR (`G2084_NONE_P2020`) and what peak it reports. The swap chain's
   colour space is set to HDR10 only then; otherwise it is set to sRGB. The
   probe is repeated when `IDXGIFactory1::IsCurrent()` turns false or the
   window's monitor changes (checked every 30 presents, and at the first
   present after a resize).
3. **Highlight map.** Once per frame, at the world/HUD seam, the HDR pipeline
   hands over the linear FP16 scene and its bloom
   (`Dx11HdrOutputSubmitScene`, the one call added to
   `dx11_hdr_pipeline.cpp`). A fullscreen pass writes two numbers per pixel
   into an `R16G16_FLOAT` texture: how far the scene was above SDR white
   (`e^2 / (e^2 + 3^2)`, `e` = luminance above 1) and the luminance the
   pipeline's tonemap produced there. The call returns at once unless HDR10 is
   live.
4. **Present pass.** Instead of the proxy resolve, a fullscreen pass reads the
   8-bit frame and writes the back buffer:
   decode (gamma 2.2 or sRGB) -> multiply by the highlight boost
   -> Rec.709 to Rec.2020 -> multiply by paper white nits -> PQ encode.
   The boost is `1 + (headroom - 1) * weight * overlay`, where `headroom` is
   peak / paper white (at most 8) and `overlay` drops the boost wherever the
   final pixel is much darker than the tonemapped scene was, which is how HUD
   panels drawn over a bright explosion stay at SDR brightness. When the
   display is not in HDR the pass is an exact texel copy.

The math lives in `include/dx11_hdr_output_policy.h` with the HLSL that repeats
it, and is pinned by `tests/dx11_hdr_output_policy_tests.cpp`.

## Fail-closed behaviour

- Off (the default): no hook is installed for it and no code path changes.
- DX9: untouched; the options rows show as unavailable.
- The 10-bit flip chain is refused, the back buffer format is not plain 8-bit,
  or the shaders fail to compile: the game gets the swap chain it would have
  had without `HdrOutput`, and the log says why (`[HDR Output]`).
- The display is not in HDR, or refuses the HDR10 colour space: SDR passthrough.
- No highlight map for this frame (HDR & Bloom off, a menu, a size mismatch,
  or the pipeline tonemapped into some other render target than the frame
  being presented): everything stays at paper white.
- A resize that cannot rebuild the proxy, or a present pass that fails three
  frames in a row: the swap chain's buffers are re-made in the 8-bit format
  Ogre asked for and its colour space is set back to sRGB. From there it is
  an ordinary flip-model chain until the next start. If even that resize is
  refused the log says so at error level.

## Known limits

- **Untested in game.** Whether Ogre, the shell and other present-time hooks
  (FXAA, overlays, capture tools) are all content with the 10-bit chain behind
  the proxy is exactly what the first in-game run has to show.
- The highlight map is made before the HUD is drawn. A HUD element that is as
  bright as or brighter than the explosion under it (white text on a
  whiteout) takes the boost with it.
- The highlight map repeats the HDR pipeline's tonemap. A test fails if the
  two drift apart; effects added to the pipeline's composite shader after the
  tonemap inputs (not the case today) would need the same care.
- No HDR10 static metadata is set (`SetHDRMetaData`); Windows uses the
  display's own data.
- Screenshots and frame capture that read the game's own back buffer get the
  8-bit picture, so they should stay SDR. Not checked in game.
- Exclusive fullscreen is not available with `HdrOutput` on.
- scRGB (FP16) output is not offered. HDR10 is the format every HDR display
  and compositor takes.

## Render Scale: not planned

Issue #1481 also asked for a **Render Scale** row and named upscalers. HDR
display output is the only part of that issue that was built. On 2026-12-19
the issue was closed as not planned for the rest: there will be no Render
Scale row, and upscalers stay deferred. What stood in the way when the issue
was worked:

- Render scale has two possible shapes. Scaling the whole frame means Ogre
  must believe the window is a different size than it is, and how the mouse,
  the shell and the HUD map through that is unknown without the game.
  Scaling only the world means a scaled scene target and depth buffer inside
  the HDR pipeline, with every pass that reads them (SSAO, soft particles,
  shadows, refraction) agreeing on the scale. Neither can be judged from a
  build log; either would have to be developed against the running game.
- DLSS/FSR-class upscalers stay deferred, as the rendering roadmap already
  says (no motion vectors, jitter or history handling yet).
