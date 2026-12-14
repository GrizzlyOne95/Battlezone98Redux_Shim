#pragma once

// "Brightness" post pass for the Direct3D 11 renderer ([Graphics] Brightness,
// default 1.0 = no change, issue #1473). Render-only, so no multiplayer gate.
//
// Redux removed the stock brightness slider and has no gamma control. This
// pass puts one back for the 3D scene: at the world/HUD seam of the main
// viewport (the first render queue group >= 60, where FXAA, the HDR resolve
// and the Cinematic Look run; after all three) it raises the encoded 8-bit
// scene colour to 1 / Brightness. Screen-space UI, text and the HUD are drawn
// afterwards and keep their colours. It works in every render profile; it
// does nothing on Direct3D 9, which has no such seam. The curve lives in
// include/dx11_brightness_policy.h.
//
// At 1.0 (the default, and an absent key) the pass does not run, and until
// the setting first leaves 1.0 in a session no listener is registered and no
// D3D resource is created.
namespace BZROpenShim
{
    // Reads the setting once and logs a non-default request. Plugin startup.
    void InitializeDx11Brightness();

    // Re-reads the setting (options apply, live).
    void ReloadDx11BrightnessConfig();

    // Unregisters the listener and releases the private D3D resources.
    void ShutdownDx11Brightness();

    // World render-queue hook (bzr_hooks.cpp), render thread: registers the
    // scene listener on the current SceneManager. One branch at 1.0.
    void Dx11BrightnessRenderFrameTick();

    // Mission run-state seam (lifecycle_seams.cpp), both edges: re-registers
    // the listener on the next tick (a new world can reuse the address).
    void Dx11BrightnessNotifyMissionRunStateChanged(bool running);

    // Scene seam, render thread. Called by the FXAA scene listener after its
    // pass and the Cinematic Look, and by this feature's own listener when
    // the FXAA scene pass is not armed. Runs at most once per main-viewport
    // frame.
    void RunDx11BrightnessAtSceneBoundary(unsigned queueGroup);
}
