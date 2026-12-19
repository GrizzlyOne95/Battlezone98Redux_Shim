#pragma once

// OpenShim renderer-profile ownership model.
//
// OpenShim owns renderer CAPABILITY and POLICY state: which backend is active,
// which visual profile (Retro/Redux/Enhanced) is effective, and why any
// fallback happened. EXU owns content INTENT and forwards it across the
// optional winmm bridge; Campaign Reimagined owns art direction and simply
// requests profiles where desired. Requested state and effective state are
// deliberately distinct: nothing here silently conflates what someone asked
// for with what the process can actually honor.
//
// The resolution core in src/engine/render_profile.cpp is intentionally free
// of Win32/Ogre dependencies so the decision table stays unit-testable
// (tests/render_profile_tests.cpp, scripts/run_render_profile_tests.ps1).
//
// Stable companion-DLL ABI values live at the bottom of this file; they mirror
// the pattern used by OpenShimGetBzrDistribution/OpenShimSetBZRNetNickname and
// must never be renumbered once EXU learns them.

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace BZROpenShim::RenderProfiles
{
    // User-selectable backend preference. Auto means "use whatever the game
    // picks this session" and is the safe default; explicit selections are
    // restart-scoped preferences recorded in openshim.ini, not live switches.
    enum class RendererBackend : uint8_t
    {
        Auto = 0,
        DX9 = 1,
        DX11 = 2,
    };

    // The backend actually observed in the process. Never Auto.
    enum class ActiveBackend : uint8_t
    {
        DX9 = 0,
        DX11 = 1,
    };

    // Rendering policy layered over the selected backend.
    //
    // Redux preserves stock Battlezone 98 Redux rendering behavior as closely
    // as practical on the selected backend; it is the compatibility baseline.
    //
    // Enhanced is the canonical OpenShim graphics upgrade and is DX11-only
    // (linear lighting, enhanced terrain/object shader paths, modern PSSM
    // behavior, contribution-ranked light selection). DX9 is the legacy,
    // stable, stock backend (fixes only; Redux and Retro): an Enhanced
    // request on DX9 always degrades to Redux with a reason.
    //
    // Retro deliberately reproduces a more classic Battlezone presentation via
    // the og-* material scheme family. It inherits whatever those schemes
    // define; see Docs/OPENSHIM_RENDER_PROFILE_ARCHITECTURE.md for its current
    // experimental status.
    enum class Profile : uint8_t
    {
        Retro = 0,
        Redux = 1,
        Enhanced = 2,
    };

    // Content-facing request space (EXU bridge ABI). Inherit means "follow the
    // user's openshim.ini preference"; anything else is a mission/session-
    // scoped override that OpenShim clears on the authoritative mission
    // lifecycle seam so it can never leak into unrelated content.
    enum class ContentRequest : uint8_t
    {
        Inherit = 0,
        Retro = 1,
        Redux = 2,
        Enhanced = 3,
    };

    // Per-feature Enhanced capability bits (stable ABI order). Append-only:
    // never renumber or remove an existing bit once companions ship.
    enum EnhancedCapability : uint32_t
    {
        CapNone = 0u,
        CapSchemeRewrite = 1u << 0,   // profile-driven en-/og- scheme policy active
        CapNormalSharpening = 1u << 1, // distance-faded normal-map sharpening
        CapLinearLighting = 1u << 2,   // linear-space lighting/colorspace path
        CapTerrainEnhanced = 1u << 3,  // enhanced terrain shader family
        CapObjectEnhanced = 1u << 4,   // enhanced object/base shader family
        CapModernPssm = 1u << 5,       // cascade blending/comparison PCF/bias strategy
        CapLightSelection = 1u << 6,   // contribution-ranked enhanced light ordering
        CapIblResources = 1u << 7,     // neutral IBL/BRDF-LUT resource set resolvable

        // MANDATORY Enhanced renderer-resource set verified on disk (programs,
        // shader sources, textures under openshim\renderer\enhanced). This is
        // the hard gate: without it Enhanced cannot render as designed and
        // must fall back to Redux regardless of backend. Distinct from
        // CapIblResources, which reflects the OPTIONAL image-based lighting
        // extras whose absence only disables IBL-specific visuals.
        CapEnhancedResources = 1u << 8,
    };

    struct ResolverInput
    {
        RendererBackend requestedBackend = RendererBackend::Auto;
        ActiveBackend detectedBackend = ActiveBackend::DX9;

        Profile userProfile = Profile::Redux;

        bool contentOverridePresent = false;
        ContentRequest contentOverride = ContentRequest::Inherit;

        // Capability mask for the DETECTED backend plus resource validation
        // results; produced by CapabilitiesForBackend() optionally OR'd with
        // runtime resource findings before resolution.
        uint32_t capabilityMask = 0;
    };

    struct ResolverResult
    {
        ActiveBackend effectiveBackend = ActiveBackend::DX9;
        Profile effectiveProfile = Profile::Redux;

        // True when something had to give: either the requested backend was
        // not the active one this session, or the winning profile could not
        // be honored and degraded to Redux. Never set for a clean match.
        bool fellBack = false;

        // Human-readable fallback reason; empty when fellBack is false.
        // Always ASCII, bounded, suitable for one log line / UI status.
        char reason[160] = {};
    };

    // Pure resolution core. Hard compatibility/safety constraints win first
    // (an impossible backend request is reported, an unhonorable profile
    // falls back to Redux with a reason), then the EXU content override wins
    // over the user's openshim.ini preference. Invalid enum inputs resolve
    // deterministically to their documented resting values instead of UB.
    ResolverResult ResolveRenderProfile(const ResolverInput& input);

    // Capability sets. These encode what each backend can honor TODAY given
    // the shipped renderer resources; runtime resource problems REMOVE bits
    // (they are never added here). DX9 reports its frozen legacy set; DX11
    // reports the full modern set minus anything resource validation dropped.
    uint32_t CapabilitiesForBackend(ActiveBackend backend);

    inline bool HasCapability(uint32_t mask, EnhancedCapability cap) noexcept
    {
        return (mask & static_cast<uint32_t>(cap)) != 0u;
    }

    // Enhanced is only honorable when ALL hard requirements hold: the scheme
    // policy layer must be installed, the mandatory resource set verified, AND
    // the backend must be DX11 (DX9 runs Stock/Retro only).
    // Retro requires only the scheme layer. Shared by the resolver and the
    // runtime's SupportsRenderProfile so both can never disagree.
    inline bool ProfileRequirementsMet(Profile profile, uint32_t mask) noexcept
    {
        switch (profile)
        {
        case Profile::Enhanced:
            // CapObjectEnhanced is DX11-only, so DX9 can never honor Enhanced.
            return HasCapability(mask, CapSchemeRewrite) &&
                   HasCapability(mask, CapEnhancedResources) &&
                   HasCapability(mask, CapObjectEnhanced);
        case Profile::Retro:
            return HasCapability(mask, CapSchemeRewrite);
        case Profile::Redux:
        default:
            return true;
        }
    }

    // --- material-scheme policy (shared by the runtime hook and tests) -----

    // The engine's native quality schemes. Everything else is either prefixed
    // by us (en-/og-) or foreign (custom mods), and foreign schemes must fail
    // open untouched.
    bool IsModernMaterialScheme(std::string_view scheme);

    // Quality tiers (SchemePrune::kTier* bits) the engine has set on a
    // viewport this session; 0 until the first one.
    uint32_t SeenQualityTierMask();

    // Scheme families (SchemePrune::kFamily*: plain, en-, og-) the engine's
    // viewports have drawn with this session; 0 until the first one.
    uint32_t SeenSchemeFamilyMask();

    // Strips a recognized en-/og- prefix and validates the remainder against
    // the known modern families; empty/unknown input yields lastModern when
    // provided (mirrors the engine habit of reasserting the previous quality),
    // otherwise kDefaultModernScheme.
    std::string_view NormalizeModernMaterialScheme(std::string_view scheme,
                                                   std::string_view lastModern = {});

    std::string_view DefaultModernMaterialScheme();

    // Policy mapping: which prefix (if any) the effective profile adds.
    // Redux -> none ("high-pssm"), Enhanced -> "en-", Retro -> "og-".
    // Returns the composed scheme into outScheme; false when the modern base
    // was unrecognized (caller must pass the original through unchanged).
    bool BuildMaterialSchemeForProfile(Profile profile,
                                       std::string_view modernBase,
                                       char* outScheme,
                                       size_t outCapacity);

    // Classifies a full scheme name back to its owning profile; unknown or
    // unprefixed modern names report Redux (the engine-native baseline).
    Profile ProfileForMaterialScheme(std::string_view scheme);

    // What an explicit reapply may do to one viewport's scheme. Mirrors the
    // setMaterialScheme hook's fail-open rule: the engine's native bases and
    // our own prefixes carry the policy; a foreign scheme (a mod's own name,
    // an unconfigured viewport's "Default", an empty name) is reported and
    // left exactly as found. `scheme` is meaningful only when rewriteScheme
    // is set.
    struct ViewportReapplyDecision
    {
        bool rewriteScheme = false;
        bool foreignScheme = false;
        char scheme[48] = {};
    };
    ViewportReapplyDecision DecideViewportSchemeReapply(Profile effective,
                                                        std::string_view current,
                                                        std::string_view lastModern);

    // The Glow compositor. Retro owns its off state (legacy CR/EXU behaviour)
    // and re-asserts it because the engine re-enables Glow when it rebuilds a
    // viewport. Any other profile only restores what Retro suppressed; it
    // never asserts a state the engine chose on its own.
    enum class GlowAction : uint8_t
    {
        LeaveAlone = 0,
        Disable = 1,
        Restore = 2,
    };
    GlowAction DecideGlowCompositor(Profile effective, bool suppressedByRetro);

    // Legacy BZ 1.5 TRN visual parameters that Redux parses into unused globals.
    // All fields default to exact BZ 1.5 ReadTerrainIni / CreateTerrainTextureNames
    // values so missing keys are strict no-ops.
    struct LegacyTrnVisuals
    {
        float fogBreak = 0.50f;         // [NormalView] FogBreak (0.01..0.99)
        float shadowLuma = 0.0f;        // [NormalView] ShadowLuma (0 = fall back to carAmbient)
        float groundFogTop = 0.0f;      // [NormalView] GroundFogTop (world Y)
        float groundFogBottom = 0.0f;   // [NormalView] GroundFogBottom (world Y)
        float groundFogStart = 60.0f;   // [NormalView] GroundFogStart (world distance)
        bool groundFogEnabled = false;  // true when top > 0 && top > bottom
        int waveCategory = -1;          // [NormalView] Wave (-1 = none, 0..15 = MAT category)
        // [Size] terrain extent in world units (Width/Depth are multiples of
        // 1280, one zone of 64 by 64 cells of 20 units each).
        float sizeMinX = 0.0f;
        float sizeMinZ = 0.0f;
        float sizeWidth = 0.0f;
        float sizeDepth = 0.0f;
    };

    // Terrain cell size and cells per zone side of the .mat/.hg2 grid.
    constexpr float kLegacyTerrainCellSize = 20.0f;
    constexpr int kLegacyTerrainZoneCells = 64;

    // Builds the 1.5 wave weight per terrain grid corner from a .mat file
    // (one little-endian uint16 per cell, stored zone by zone, each zone
    // row-major, south first). A cell waves when its base and next material
    // both equal waveMat (1.5 BuildTerrainPolys); a corner's weight is the
    // share of its up-to-four cells that wave, as 0..255. Every copy of a
    // corner vertex then gets the same offset, so cells never split apart.
    // Returns an empty vector when the sizes do not match the file.
    std::vector<uint8_t> BuildLegacyWaveCornerMask(const uint8_t* matBytes,
                                                   size_t matSize,
                                                   int zonesX,
                                                   int zonesZ,
                                                   int waveMat);

    LegacyTrnVisuals ParseLegacyTrnVisuals(std::string_view trnText);

    // Convenience wrapper returning ParseLegacyTrnVisuals(trnText).fogBreak.
    float ParseTrnFogBreak(std::string_view trnText);

    // --- stable companion-DLL ABI ------------------------------------------
    //
    // Mirrored independently by ExtraUtilities' src/OpenShimBridge.h; do not
    // link companions against these headers and do not renumber.
    namespace Abi
    {
        constexpr uint32_t kRenderApiVersion = 1;

        // Content request space (OpenShimRequestRenderProfile argument).
        constexpr uint32_t kRequestInherit = 0u;
        constexpr uint32_t kRequestRetro = 1u;
        constexpr uint32_t kRequestRedux = 2u;
        constexpr uint32_t kRequestEnhanced = 3u;

        // Profile getter results (OpenShimGet*RenderProfile).
        constexpr uint32_t kProfileUnknown = 0u;
        constexpr uint32_t kProfileRetro = 1u;
        constexpr uint32_t kProfileRedux = 2u;
        constexpr uint32_t kProfileEnhanced = 3u;

        // OpenShimRequestRenderProfile results. Semantics are TRUTHFUL
        // application states, never viewport-existence guesses:
        //   AppliedLive      - the engine-thread deferred-apply drain has run
        //                      WITH this request's publish epoch included and
        //                      found viewports to apply to.
        //   StoredDeferred   - request accepted and stored; the engine-thread
        //                      hook has not yet performed the apply pass (no
        //                      drain ran yet, or none found a viewport).
        //   RejectedValue    - the ABI value is not a known ContentRequest.
        //   UnsupportedBuild - stored for coherence, but this profile can
        //                      never drive rendering on the current build
        //                      (scheme-policy layer inactive); Enhanced/Retro
        //                      requests on unsupported builds receive this.
        // Callers must treat any unknown nonzero value as not-applied.
        constexpr uint32_t kRequestStatusAppliedLive = 0u;
        constexpr uint32_t kRequestStatusStoredDeferred = 1u; // awaiting engine-thread apply
        constexpr uint32_t kRequestStatusRejectedValue = 2u;
        constexpr uint32_t kRequestStatusUnsupportedBuild = 3u;

        bool ProfileToAbi(Profile profile, uint32_t& outValue);
        bool ProfileFromAbi(uint32_t value, Profile& outProfile);
        bool RequestFromAbi(uint32_t value, ContentRequest& outRequest);
    }
}
