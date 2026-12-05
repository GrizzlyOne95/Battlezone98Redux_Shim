#pragma once

// DX11 Enhanced special refraction ([DX11Enhanced] SpecialRefraction,
// OPENSHIM_DX11_ENHANCED_REFRACTION; Docs/DX11_ENHANCED_SPECIAL_REFRACTION.md).
// Render-only: a screen-space shimmer over friendly Phantom VIR units and a
// heat-haze bubble around RED Field units. Never writes gameplay, sim or
// network state. Inert unless the key is on, the active render system is
// Direct3D 11 and the effective render profile is Enhanced.
namespace BZROpenShim
{
    // Reads the switch once and logs the request. Plugin startup.
    void InitializeDx11EnhancedRefraction();

    // Stops the pass and releases its private D3D resources.
    void ShutdownDx11EnhancedRefraction();

    // World render-queue hook (bzr_hooks.cpp), render thread: registers the
    // scene-boundary listener on the current SceneManager, and runs the
    // opt-in flag trace (OPENSHIM_DX11_ENHANCED_REFRACTION_FLAG_TRACE=1).
    void Dx11EnhancedRefractionRenderFrameTick();

    // Mission run-state seam (lifecycle_seams.cpp), both edges: the next tick
    // re-registers the listener even if the new world's SceneManager reuses
    // the old address.
    void Dx11EnhancedRefractionNotifyMissionRunStateChanged(bool running);

    // Runs the pass at most once per main-viewport render, at the first
    // render queue group of the world/UI seam. The FXAA scene listener calls
    // this before its own pass so the refraction is always anti-aliased with
    // the scene, whichever listener Ogre fires first. Render thread.
    void RunDx11EnhancedRefractionAtSceneBoundary(unsigned queueGroup);
}
