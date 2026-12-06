#pragma once

// Last-frame screen-space ambient occlusion for the DX11 Enhanced renderer
// ([DX11Enhanced] ScreenSpaceAO, default off; ScreenSpaceAOStrength, default
// 1.0; ScreenSpaceAODirect, default 0.3 of the AO on the sun's diffuse).
// Render-only, so no multiplayer gate.
//
// The scene pass is the first pass of a frame that renders the main camera
// (not reflected): a compositor RTT viewport when the bloom/glow chain is on,
// else the main viewport. At its
// world/HUD seam (the first render queue group >= 60) it copies the bound
// scene depth, computes half-resolution AO with a depth-aware blur, and
// keeps the camera that drew it. On the next frame's scene pass it binds
// that AO (t34) and a current-view -> previous-clip matrix (t35) for the
// Enhanced base and terrain SM4 shaders, which apply it to ambient/IBL
// diffuse, specular occlusion and a ScreenSpaceAODirect share of the
// directional sun's diffuse. Every other pass unbinds the slots.
//
// OPENSHIM_SSAO_DEBUG=1 makes those shaders output the raw AO.
// OPENSHIM_DX11_ENHANCED_SSAO overrides the ini switch.
namespace BZROpenShim
{
    // Reads the settings once and logs the request. Plugin startup.
    void InitializeDx11Ssao();

    // Re-reads the switch, strength and sun share (options apply, live).
    void ReloadDx11SsaoConfig();

    // Releases the private D3D resources. Plugin shutdown.
    void ShutdownDx11Ssao();

    // World render-queue hook (bzr_hooks.cpp), render thread: registers the
    // scene listener on the current SceneManager. One branch when off.
    void Dx11SsaoRenderFrameTick();

    // Mission run-state seam (lifecycle_seams.cpp), both edges: forgets the
    // AO history and re-registers the listener on the next tick.
    void Dx11SsaoNotifyMissionRunStateChanged(bool running);
}
