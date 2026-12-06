#pragma once

// "Cinematic Look" post pass for the DX11 Enhanced renderer
// ([DX11Enhanced] CinematicLook, default off). Render-only, so no
// multiplayer gate.
//
// At the world/HUD seam of the main viewport (the first render queue group
// >= 60, where FXAA and special refraction run; after FXAA when FXAA is on)
// it regrades the 8-bit scene colour: inverse tonemap + exposure + ACES with
// a shadow toe, a per-world lift/gamma/gain/saturation grade, midtone local
// contrast (clarity) and a CAS sharpen. Screen-space UI, text and the HUD are
// drawn afterwards and stay ungraded. The curve and the grade table live in
// include/dx11_cinematic_look_policy.h.
//
// Settings: CinematicLookStrength (0..1, a lerp toward the original, default
// 1.0) and CinematicSharpen (CAS sharpness 0..1, default 0.35). Absent keys
// use those defaults. OPENSHIM_DX11_CINEMATIC_LOOK overrides the switch.
// Test-only: OPENSHIM_CINEMATIC_LOOK_DEBUG_ALTERNATE=1 grades every other
// frame, so two consecutive frame captures make an off/on pair.
namespace BZROpenShim
{
    // Reads the settings once and logs the request. Plugin startup.
    void InitializeDx11CinematicLook();

    // Re-reads the switch, strength and sharpen amount (options apply, live).
    void ReloadDx11CinematicLookConfig();

    // Unregisters the listener and releases the private D3D resources.
    void ShutdownDx11CinematicLook();

    // World render-queue hook (bzr_hooks.cpp), render thread: registers the
    // scene listener on the current SceneManager and picks the world grade.
    // One branch when off.
    void Dx11CinematicLookRenderFrameTick();

    // Mission run-state seam (lifecycle_seams.cpp), both edges: re-registers
    // the listener on the next tick (a new world can reuse the address).
    void Dx11CinematicLookNotifyMissionRunStateChanged(bool running);

    // Scene seam, render thread. Called by the FXAA scene listener right
    // after its pass, and by this feature's own listener when the FXAA scene
    // pass is not armed. Runs at most once per main-viewport frame.
    void RunDx11CinematicLookAtSceneBoundary(unsigned queueGroup);
}
