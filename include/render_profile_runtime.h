#pragma once

// Runtime surface of the OpenShim-owned renderer-profile subsystem. The pure
// decision core lives in render_profile.h/cpp; this layer owns process state,
// openshim.ini persistence, backend observation, the game viewport scheme
// takeover, companion-DLL exports, and lifecycle integration.

#include "render_profile.h"

namespace BZROpenShim::RenderProfiles
{
    // Captures the process command line into an internal fixed buffer. MUST be
    // called from DllMain (DLL_PROCESS_ATTACH), i.e. before game main can run:
    // stock's command-line parser strtok()s the GetCommandLineA() buffer in
    // place, destroying tokens after the first argument for any later reader.
    // The backend-selection seam reads this snapshot instead of the live PEB.
    void CaptureCommandLineSnapshot();

    // Snapshot taken by CaptureCommandLineSnapshot(); nullptr when capture has
    // not happened yet (callers may fall back to GetCommandLineA).
    const char* GetCapturedCommandLine();

    // Defined by the bootstrap startup seam.
    const char* RequestedBackendName(RendererBackend backend);

    // Seam A arming entry point. MUST be called from DllMain
    // (DLL_PROCESS_ATTACH) — process init is single-threaded then, which makes
    // the IAT swap race-free. Loader-lock-bounded by contract: executable
    // identity checks plus one protected pointer swap; no filesystem, no CRT
    // containers, no waits, no .text reads (SteamStub-safe). The backend
    // transport itself is executed later, on the game thread, from inside the
    // intercepted startup Ogre::ConfigFile::load — strictly before stock reads
    // "Render System=", exactly once per process. Idempotent.
    //
    // Returns true when the seam was armed. Any validation miss fails closed:
    // nothing is hooked and backend selection is pure stock behavior.
    bool InstallStartupBackendSeam();

    // Loads [Graphics] Renderer/RenderProfile from openshim.ini, starts backend
    // observation, evaluates the resolver, installs the viewport scheme-policy
    // takeover when the supported build is present, and validates the deployed
    // Enhanced renderer-resource set. Safe to call before the compatibility
    // gate: address-dependent work fails closed on unsupported builds.
    void InitializeOgreRenderProfiles();

    // Arm the named Ogre resource-group import before the expensive patch
    // sweep. Only swaps an identity-checked import here; resource registration
    // runs later on the caller thread when Modable is actually initialised.
    void InstallEnhancedResourceBootstrap();

    // True once the OpenShimEnhanced resource group is registered and its
    // canonical program resolved, i.e. OSE_* programs can be referenced by
    // materials parsed from now on. Any thread.
    bool AreEnhancedResourcesReady();

    // Re-reads openshim.ini and re-resolves. Called by the settings UI after a
    // lossless ini write (ShimSettingApplyGroup::RenderProfile).
    void ReloadRenderProfileConfig();

    // Parses legacy TRN visual parameters ([NormalView] FogBreak, ShadowLuma,
    // GroundFogTop/Bottom/Start, Wave + [TextureType<Wave>] Solid* tiles) from
    // the opened .trn. Safe from any thread (consumed on the render thread).
    void NotifyRetroTrnOpened(const wchar_t* path);

    // Supplies the opened *_detail_atlas.csv text so [NormalView] Wave=<N>
    // tiles can be mapped to their atlas UV rectangles for vertex waves.
    // Safe from any thread.
    void NotifyTerrainAtlasCsvText(std::string_view csvText);

    // Authoritative mission-lifecycle seam: clears any content override so it
    // cannot leak into unrelated subsequent content. Wired into
    // ResetMissionHookOverridesFromBridge(); also exported for companions.
    void ClearContentRenderProfileOverride(const char* context);

    // Applies the effective profile to currently active viewports (scheme
    // rewrite + Glow compositor assertion). Returns true when at least one
    // active viewport was found and processed. THREADING CONTRACT: mutates
    // Ogre state, so it must only run on the game/render thread. Off-thread
    // requesters set s_reapplyPending instead; the viewport scheme hook drains
    // it here on the engine's thread at its next setMaterialScheme call.
    bool ReapplyEffectiveProfileToViewports(const char* context);

    // Synchronous, SEH-guarded identification of Ogre's ACTIVE render system
    // by pointer identity (Root::getRenderSystem vs getRenderSystemByName).
    // Module presence is never used: RenderSystem_Direct3D11.dll is loaded in
    // -renderer:dx9 processes too. Returns 0 = not ready, 1 = Direct3D11,
    // 2 = Direct3D9, 3 = OpenGL, 4 = unrecognized, -1 = transient fault.
    // Read-only; safe from any thread once OgreMain.dll is loaded.
    int IdentifyActiveRenderSystem();

    namespace Exports
    {
        uint32_t GetRenderApiVersion();
        uint32_t RequestRenderProfile(uint32_t abiRequest);
        uint32_t GetUserRenderProfile();
        uint32_t GetRequestedContentRenderProfile();
        uint32_t GetEffectiveRenderProfile();
        uint32_t GetActiveBackend();
        uint32_t GetRenderCapabilities();
        int SupportsRenderProfile(uint32_t abiProfile);

        // Arms the DX11 shell-safety guards (shaderless-draw guard, enhanced
        // scheme fallback, native-input guards) now, instead of waiting for
        // the engine's first Viewport::setMaterialScheme call, which the
        // shell does not make before a mission loads. Call it on the engine
        // thread before a shell screen builds a 3D model (vehicle preview).
        // Each install self-gates on the DX11 observation and settles after
        // success; this entry point runs them at most a few times per process
        // so shell clicks cannot spend the in-mission retry budgets.
        // A no-op on DX9/GL and before the backend is identified.
        void EnsureShellRenderGuards() noexcept;
    }
}
