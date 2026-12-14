#pragma once

namespace BZROpenShim
{
    // Opt-in DXGI flip-model presentation for Ogre's D3D11 render window
    // (src/patches/dxgi_flip_model.cpp). Off by default:
    //
    //   [Graphics]
    //   DxgiFlipModel = 0
    //
    // OPENSHIM_DXGI_FLIP_MODEL=1 turns it on for one launch (the environment
    // wins over the ini). OPENSHIM_DXGI_FLIP_LATENCY (1-3, default 1) sets the
    // maximum frame latency. Any swap chain the rewrite cannot build is created
    // exactly as Ogre asked; DX9 is untouched.
    //
    // The same factory hook serves [Graphics] BorderlessFullscreen (default 0,
    // OPENSHIM_BORDERLESS_FULLSCREEN): DX11 fullscreen becomes a borderless,
    // non-topmost window over the monitor Ogre places it on, with or without
    // flip model.
    //
    // It also serves [Graphics] HdrOutput (default 0, OPENSHIM_HDR_OUTPUT,
    // include/dx11_hdr_output.h): a flip chain with 10-bit buffers behind an
    // 8-bit proxy, converted to HDR10 at Present.
    void InitializeDxgiFlipModel();

    // True when dxgi_flip_model owns this swap chain for flip-model or
    // borderless fullscreen (where the swap chain stays windowed and covers
    // the monitor rather than using DXGI exclusive fullscreen target modes).
    bool IsDxgiBorderlessManagedSwapChain(void* swapChain);
}
