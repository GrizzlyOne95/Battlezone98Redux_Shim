#pragma once

// Mandatory deployed Enhanced renderer-resource set validation.
//
// Split out of src/patches/ogre_render_profile.cpp so the file-set contract
// is unit-testable without the game (tests/render_profile_resources_tests.cpp
// builds real directory trees and removes/invalidates single files). The
// runtime wrapper only adds the game-directory join and log formatting.

#include <filesystem>
#include <string>

namespace BZROpenShim::RenderProfiles
{
    // Compiled expectation for the deployed renderer-resource set. Bump
    // whenever resources/renderer/** changes in a way that must not pair with
    // an older DLL (winmm.dll+patches.json rule, extended to renderer assets).
    // 2: Enhanced payload became canonical (PSSM v2, the N.V diffuse repair,
    //    detail-map modulation, detail-derived normals). A v1 deployment next
    //    to a v2 DLL renders the superseded lighting, so the pairing must fail.
    // 3: DX11 legacy material compatibility payload
    //    (openshim_dx11_fixedfunc.program/.hlsl: OSE_FixedFunc_* SM4
    //    emulation plus OSE_Compat_* family adapters). A v2 deployment next
    //    to a v3 DLL would enable the compat probe with missing shader
    //    assets, so the pairing must fail closed instead.
    // 4: reactive surface include and object-local vertex interpolant.
    // 5: stock BZBase/BZTerrainBase redirect imports (openshim_stock_*.import)
    //    and per-planet IBL maps (openshim_env_<world>_*.dds). A v4 deployment
    //    next to a v5 DLL would silently drop stock materials back to Redux
    //    shading and every planet to the neutral environment.
    // 6: single-player player paint (teamMap units, mask payload).
    // 7: neutral teamMap openshim_team_off.dds became uncompressed A8R8G8B8
    //    (#1350; a content change that shipped without the bump). A v6
    //    deployment still carries the 4x4 BC4 (ATI1) file, which Ogre's D3D9
    //    path refuses through D3DX, so every en-high entity creation threw
    //    (3026 exceptions in one 2026-12-12 co-op session). A v6 payload next
    //    to a v7 DLL must fail validation (Enhanced declines) instead of
    //    pairing, until the updater/installer refreshes the set.
    // 8: player paint patterns (teamPatternMap unit, teamPal0..3 uniforms in
    //    OSE_BaseIBLHigh*, openshim_pattern_camo.dds, pilot suit masks).
    // 9: opt-in per-texel ORM PBR for object materials (#1976: ormMap and
    //    pbrAlbedoMap units, pbrParams uniform in OSE_BaseIBLHigh*/EN*, neutral
    //    openshim_orm_default.dds, $pbr/$pbrBaseColor variables in BZBase).
    constexpr char kEnhancedResourcesVersion[] = "9";

    // Repository-relative name of the mandatory resource directory, as laid
    // out under the game install.
    constexpr const char* kEnhancedResourceDirRel = "openshim\\renderer\\enhanced";
    constexpr const char* kEnhancedResourceVersionFile = "resources.version";

    // True when `marker` (the raw bytes of resources.version, no trimming)
    // is exactly `expected`. Exposed so the comparison can be tested with
    // multi-character versions: a length-insensitive compare accepts any
    // marker that is a prefix of the expectation, which would let a stale
    // "1" deployment validate against a "12" DLL.
    bool VersionMarkerMatches(const char* marker, size_t markerLength,
                              const char* expected);

    // Number of mandatory payload files verified by ValidateDeployedResourceSetAt.
    size_t RequiredEnhancedResourceCount();

    // Mandatory file name at [0, RequiredEnhancedResourceCount()).
    const char* RequiredEnhancedResourceAt(size_t index);

    // Validates the version marker plus every mandatory payload file in
    // `resourceDir` (the openshim\renderer\enhanced directory itself):
    // marker must match kEnhancedResourcesVersion exactly, every listed file
    // must exist as a non-empty regular file. On failure returns false and
    // fills `outProblem` with a short ASCII description naming the first
    // offending item; on success returns true and clears `outProblem`.
    bool ValidateDeployedResourceSetAt(const std::filesystem::path& resourceDir,
                                       std::string& outProblem);
}
