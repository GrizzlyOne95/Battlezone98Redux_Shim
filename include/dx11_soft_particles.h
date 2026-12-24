#pragma once
// Soft particles for the DX11 Enhanced renderer ([DX11Enhanced] SoftParticles,
// default off). Render-only, so no multiplayer gate.
//
// World sprites (smoke, dust, explosions, fire: render queue group 50, the
// stock Effect_fragment and Campaign Reimagined CR_Effect_fragment pixel
// shaders) fade out over the last couple of metres before the opaque surface
// behind them, instead of ending in a hard line where they cut into terrain,
// buildings or units. Policy and the shader text patch:
// include/dx11_soft_particles_policy.h.
namespace BZROpenShim
{
    // Reads the switch once and logs the request. Plugin startup.
    void InitializeDx11SoftParticles();
    // Options menu: VolumetricFog applies live and needs the sprite fog scale
    // with it. SoftParticles itself stays as read at startup.
    void ReloadDx11SoftParticlesConfig();
    // Releases the private D3D resources. Plugin shutdown.
    void ShutdownDx11SoftParticles();
    // World render-queue hook (bzr_hooks.cpp), render thread: registers the
    // scene listener on the current SceneManager. One branch when off.
    void Dx11SoftParticlesRenderFrameTick();
    // Frame start, outside any render traversal (RunDeferredSceneMutations):
    // patches the sprite pixel shaders. One branch when off.
    void Dx11SoftParticlesFrameStartedTick();
    // Mission run-state seam (lifecycle_seams.cpp): re-checks the shaders (a
    // mod's programs are re-parsed on mission load) and the listener.
    void Dx11SoftParticlesNotifyMissionRunStateChanged();
}
