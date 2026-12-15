#pragma once

// HDR10 display output for the DX11 renderer (src/patches/dx11_hdr_output.cpp,
// policy in dx11_hdr_output_policy.h, design in Docs/DX11_HDR_DISPLAY_OUTPUT.md).
// Off by default:
//
//   [Graphics]
//   HdrOutput = 0
//   HdrOutputPaperWhite = 200
//   HdrOutputPeak = 0
//   HdrOutputSdrGamma = 2.2
//
// OPENSHIM_HDR_OUTPUT=1 turns it on for one launch (the environment wins over
// the ini). The switch is read once at startup; the three tunables re-read
// live from the options page.
//
// This module owns no hook. The flip-model module (dxgi_flip_model.cpp) owns
// the swap chain and calls in here: when HdrOutput is on it creates the real
// swap chain as 10-bit, keeps Ogre drawing into an 8-bit proxy, and at Present
// hands both to Dx11HdrOutputPresent, which writes the proxy into the back
// buffer as HDR10 (or unchanged when the display is not in HDR). The DX11
// Enhanced HDR pipeline calls Dx11HdrOutputSubmitScene once per frame so real
// scene highlights can go above SDR white.

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;
struct ID3D11RenderTargetView;
struct ID3D11ShaderResourceView;
struct IDXGISwapChain;
struct HWND__;

namespace BZROpenShim
{
    // [Graphics] HdrOutput / OPENSHIM_HDR_OUTPUT. Reads the ini on the first
    // call and keeps the answer for the process.
    bool Dx11HdrOutputRequested();

    // Re-reads HdrOutputPaperWhite, HdrOutputPeak and HdrOutputSdrGamma. The
    // next presented frame uses them. Safe when the feature is off.
    void ReloadDx11HdrOutputConfig();

    // --- Called by dxgi_flip_model.cpp on the render thread ----------------

    // Builds the shaders and state objects on `device`. False means HDR
    // output cannot run on this device, and the caller must not create the
    // 10-bit swap chain.
    bool Dx11HdrOutputPrepare(ID3D11Device* device);

    // The 10-bit flip swap chain now exists: asks the window's display
    // whether it is in HDR and sets the swap chain's color space to match.
    // Called again after each resize, where it only puts the color space
    // back and leaves the display question to the next present. Never calls
    // GetDesc, GetBuffer, Present or ResizeBuffers on `chain` (the caller
    // hooks those and holds its lock).
    void Dx11HdrOutputAttach(IDXGISwapChain* chain, HWND__* window);

    // Writes `proxy` (the finished 8-bit frame, single- or multisampled) into
    // `backBuffer` (the 10-bit swap-chain buffer). Every piece of D3D state
    // it touches is put back. False means nothing usable was written.
    bool Dx11HdrOutputPresent(ID3D11DeviceContext* context, IDXGISwapChain* chain,
                              ID3D11Texture2D* backBuffer, ID3D11Texture2D* proxy, HWND__* window);

    // HDR output is over for this swap chain (the proxy could not be
    // rebuilt, or the present pass keeps failing): puts the color space back
    // to plain sRGB and drops what was sized for it. The caller then turns
    // the buffers back to 8-bit.
    void Dx11HdrOutputFallBackToSdr(IDXGISwapChain* chain);

    // The swap chain is gone (device loss, window recreation). Drops what
    // was sized for it; the shaders stay for the next one.
    void Dx11HdrOutputDetach();

    // --- Called by dx11_hdr_pipeline.cpp at the world/HUD seam ---------------

    // `tonemapTarget` is where the pipeline has just drawn its tonemapped
    // scene; `sceneHdr` and `bloom` are the linear inputs of that draw.
    // Records, per pixel, how far the scene was above SDR white. Returns at
    // once unless HDR10 is live. Restores every piece of D3D state it touches.
    void Dx11HdrOutputSubmitScene(ID3D11DeviceContext* context, ID3D11RenderTargetView* tonemapTarget,
                                  ID3D11ShaderResourceView* sceneHdr, ID3D11ShaderResourceView* bloom,
                                  unsigned width, unsigned height, float bloomStrength, float exposure);

    // The highlight map as a second render target for the pipeline's own
    // tonemap draw, so the map sees exactly what that draw composed (fog,
    // reflections, auto-exposure, heat haze). Null unless HDR10 is live and
    // `tonemapTarget` is a single-sample `width` x `height` target. The view
    // is AddRef'd: the caller draws, calls Dx11HdrOutputCommitMap, then
    // releases it. When this returns null, call Dx11HdrOutputSubmitScene.
    ID3D11RenderTargetView* Dx11HdrOutputAcquireMapTarget(ID3D11DeviceContext* context,
                                                          ID3D11RenderTargetView* tonemapTarget,
                                                          unsigned width, unsigned height);

    // The map acquired above has been drawn for `tonemapTarget`.
    void Dx11HdrOutputCommitMap(ID3D11RenderTargetView* tonemapTarget, ID3D11RenderTargetView* mapTarget);

    // Stops the scene submissions. The present pass keeps running: the swap
    // chain outlives the plugin's shutdown sequence, like the flip-model
    // proxy it reads.
    void ShutdownDx11HdrOutput();
}
