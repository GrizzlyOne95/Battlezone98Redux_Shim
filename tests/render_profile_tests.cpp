// Renderer-profile resolution core tests. Pure logic: no engine, no game.
// Build+run via scripts/run_render_profile_tests.ps1.

#include "render_profile.h"

#include <cstdio>
#include <cstring>
#include <string>
#include "test_check.h"

using OpenShimTest::Check;

using namespace BZROpenShim::RenderProfiles;

namespace
{
    void ExpectEq(uint32_t actual, uint32_t expected, const char* what)
    {
        if (actual != expected)
        {
            OpenShimTest::Fail("%s (actual=%u expected=%u)", what, actual, expected);
        }
    }

    void ExpectReason(const ResolverResult& result, const char* needle)
    {
        if (std::strstr(result.reason, needle) == nullptr)
        {
            OpenShimTest::Fail("reason '%s' missing substring '%s'", result.reason, needle);
        }
    }

    ResolverInput Baseline()
    {
        ResolverInput input;
        input.requestedBackend = RendererBackend::Auto;
        input.detectedBackend = ActiveBackend::DX11;
        input.userProfile = Profile::Redux;
        input.contentOverridePresent = false;
        input.capabilityMask = CapabilitiesForBackend(ActiveBackend::DX11) |
                               static_cast<uint32_t>(CapIblResources) |
                               static_cast<uint32_t>(CapEnhancedResources);
        return input;
    }
}

void TestCleanReduxBaseline()
{
    std::printf("TestCleanReduxBaseline\n");
    const ResolverResult result = ResolveRenderProfile(Baseline());
    Check(!result.fellBack, "no fallback");
    ExpectEq(static_cast<uint32_t>(result.effectiveProfile), static_cast<uint32_t>(Profile::Redux), "profile");
    ExpectEq(static_cast<uint32_t>(result.effectiveBackend), static_cast<uint32_t>(ActiveBackend::DX11), "backend");
}

void TestContentOverrideWinsOverUser()
{
    std::printf("TestContentOverrideWinsOverUser\n");
    ResolverInput input = Baseline();
    input.userProfile = Profile::Redux;
    input.contentOverridePresent = true;
    input.contentOverride = ContentRequest::Enhanced;
    const ResolverResult result = ResolveRenderProfile(input);
    ExpectEq(static_cast<uint32_t>(result.effectiveProfile), static_cast<uint32_t>(Profile::Enhanced), "enhanced wins");

    ResolverInput inverse = Baseline();
    inverse.userProfile = Profile::Enhanced;
    inverse.contentOverridePresent = true;
    inverse.contentOverride = ContentRequest::Redux;
    const ResolverResult inverseResult = ResolveRenderProfile(inverse);
    ExpectEq(static_cast<uint32_t>(inverseResult.effectiveProfile), static_cast<uint32_t>(Profile::Redux), "redux override wins over user enhanced");
    Check(!inverseResult.fellBack, "override is intent honored, not a fallback");
}

void TestInheritFollowsUserPreference()
{
    std::printf("TestInheritFollowsUserPreference\n");
    ResolverInput input = Baseline();
    input.userProfile = Profile::Enhanced;
    input.contentOverridePresent = true;
    input.contentOverride = ContentRequest::Inherit;
    const ResolverResult result = ResolveRenderProfile(input);
    ExpectEq(static_cast<uint32_t>(result.effectiveProfile), static_cast<uint32_t>(Profile::Enhanced), "inherit -> user enhanced");

    ResolverInput absent = Baseline();
    absent.userProfile = Profile::Retro;
    absent.contentOverridePresent = false;
    const ResolverResult absentResult = ResolveRenderProfile(absent);
    ExpectEq(static_cast<uint32_t>(absentResult.effectiveProfile), static_cast<uint32_t>(Profile::Retro), "absent override -> user retro");
}

void TestDx9EnhancedAlwaysFallsBackToRedux()
{
    std::printf("TestDx9EnhancedAlwaysFallsBackToRedux\n");
    // Policy: DX9 is the legacy/stock backend (Stock and Retro only). An
    // Enhanced request never becomes effective there, even with the
    // mandatory resource set verified.
    ResolverInput dx9 = Baseline();
    dx9.requestedBackend = RendererBackend::Auto;
    dx9.detectedBackend = ActiveBackend::DX9;
    dx9.userProfile = Profile::Enhanced;
    dx9.capabilityMask = CapabilitiesForBackend(ActiveBackend::DX9) |
                         static_cast<uint32_t>(CapEnhancedResources);

    const ResolverResult legacy = ResolveRenderProfile(dx9);
    ExpectEq(static_cast<uint32_t>(legacy.effectiveProfile), static_cast<uint32_t>(Profile::Redux), "dx9 user enhanced -> redux");
    Check(legacy.fellBack, "dx9 enhanced reports fallback");
    Check(std::strstr(legacy.reason, "requires DX11") != nullptr, "dx9 enhanced reason names DX11");
    Check(!ProfileRequirementsMet(Profile::Enhanced, dx9.capabilityMask), "shared gate rejects enhanced on dx9 caps");

    dx9.contentOverridePresent = true;
    dx9.contentOverride = ContentRequest::Enhanced;
    const ResolverResult requested = ResolveRenderProfile(dx9);
    ExpectEq(static_cast<uint32_t>(requested.effectiveProfile), static_cast<uint32_t>(Profile::Redux), "dx9 content enhanced -> redux");
    Check(requested.fellBack, "dx9 content enhanced reports fallback");

    // Retro stays available on DX9; so does Redux.
    dx9.contentOverridePresent = false;
    dx9.userProfile = Profile::Retro;
    const ResolverResult retro = ResolveRenderProfile(dx9);
    ExpectEq(static_cast<uint32_t>(retro.effectiveProfile), static_cast<uint32_t>(Profile::Retro), "dx9 retro stays effective");
    Check(!retro.fellBack, "dx9 retro is not a fallback");
    Check(ProfileRequirementsMet(Profile::Retro, dx9.capabilityMask), "shared gate allows retro on dx9");

    // DX11 with the same resources still honors Enhanced.
    ResolverInput dx11 = Baseline();
    dx11.detectedBackend = ActiveBackend::DX11;
    dx11.userProfile = Profile::Enhanced;
    dx11.capabilityMask = CapabilitiesForBackend(ActiveBackend::DX11) |
                          static_cast<uint32_t>(CapEnhancedResources);
    ExpectEq(static_cast<uint32_t>(ResolveRenderProfile(dx11).effectiveProfile), static_cast<uint32_t>(Profile::Enhanced), "dx11 enhanced stays effective");
}

void TestSchemeLayerLossFallsBackWithReason()
{
    std::printf("TestSchemeLayerLossFallsBackWithReason\n");
    ResolverInput input = Baseline();
    input.userProfile = Profile::Enhanced;
    input.capabilityMask &= ~static_cast<uint32_t>(CapSchemeRewrite);
    const ResolverResult result = ResolveRenderProfile(input);
    ExpectEq(static_cast<uint32_t>(result.effectiveProfile), static_cast<uint32_t>(Profile::Redux), "falls back to redux");
    Check(result.fellBack, "fallback reported");
    ExpectReason(result, "scheme policy layer inactive");
}

void TestRequestedBackendMismatchIsReportedNotApplied()
{
    std::printf("TestRequestedBackendMismatchIsReportedNotApplied\n");
    ResolverInput input = Baseline();
    input.requestedBackend = RendererBackend::DX9; // player picked DX9, session on DX11
    const ResolverResult result = ResolveRenderProfile(input);
    ExpectEq(static_cast<uint32_t>(result.effectiveBackend), static_cast<uint32_t>(ActiveBackend::DX11), "session backend unchanged");
    Check(result.fellBack, "restart-required divergence reported");
    ExpectReason(result, "restart required");
}

void TestOverrideClearReturnsToUser()
{
    std::printf("TestOverrideClearReturnsToUser\n");
    ResolverInput during = Baseline();
    during.userProfile = Profile::Redux;
    during.contentOverridePresent = true;
    during.contentOverride = ContentRequest::Enhanced;
    ExpectEq(static_cast<uint32_t>(ResolveRenderProfile(during).effectiveProfile),
             static_cast<uint32_t>(Profile::Enhanced), "mission override active");

    ResolverInput after = during;
    after.contentOverridePresent = false;
    ExpectEq(static_cast<uint32_t>(ResolveRenderProfile(after).effectiveProfile),
             static_cast<uint32_t>(Profile::Redux), "user preference restored");
}

void TestInvalidInputsResolveDeterministically()
{
    printf("TestInvalidInputsResolveDeterministically\n");
    ResolverInput garbage = Baseline();
    garbage.userProfile = static_cast<Profile>(99);
    garbage.contentOverridePresent = true;
    garbage.contentOverride = static_cast<ContentRequest>(77);
    garbage.requestedBackend = static_cast<RendererBackend>(42);
    garbage.detectedBackend = static_cast<ActiveBackend>(9);
    const ResolverResult result = ResolveRenderProfile(garbage);
    ExpectEq(static_cast<uint32_t>(result.effectiveProfile), static_cast<uint32_t>(Profile::Redux), "garbage profile -> redux");
    ExpectEq(static_cast<uint32_t>(result.effectiveBackend), static_cast<uint32_t>(ActiveBackend::DX9), "garbage backend -> dx9 baseline");
    Check(result.fellBack, "corrupt state explained");
}

void TestSchemePolicyMapping()
{
    std::printf("TestSchemePolicyMapping\n");
    char buffer[64] = {};

    Check(BuildMaterialSchemeForProfile(Profile::Redux, "high-pssm", buffer, sizeof(buffer)), "redux build");
    Check(std::string(buffer) == "high-pssm", "redux passthrough");
    Check(BuildMaterialSchemeForProfile(Profile::Enhanced, "high-pssm", buffer, sizeof(buffer)), "enhanced build");
    Check(std::string(buffer) == "en-high-pssm", "enhanced prefix");
    Check(BuildMaterialSchemeForProfile(Profile::Retro, "low-noshadow", buffer, sizeof(buffer)), "retro build");
    Check(std::string(buffer) == "og-low-noshadow", "retro prefix");

    Check(IsModernMaterialScheme("medium"), "medium is modern");
    Check(!IsModernMaterialScheme("en-medium"), "prefixed not modern");
    Check(!IsModernMaterialScheme("my-cool-mod"), "custom not modern");

    ExpectEq(static_cast<uint32_t>(ProfileForMaterialScheme("en-high")), static_cast<uint32_t>(Profile::Enhanced), "classify en");
    ExpectEq(static_cast<uint32_t>(ProfileForMaterialScheme("og-high")), static_cast<uint32_t>(Profile::Retro), "classify og");
    ExpectEq(static_cast<uint32_t>(ProfileForMaterialScheme("high")), static_cast<uint32_t>(Profile::Redux), "classify modern");

    Check(NormalizeModernMaterialScheme("en-medium-pssm") == "medium-pssm", "strip en prefix");
    Check(NormalizeModernMaterialScheme("og-low") == "low", "strip og prefix");
    Check(NormalizeModernMaterialScheme("") == DefaultModernMaterialScheme(), "empty -> default");
    Check(NormalizeModernMaterialScheme("", "lowest") == "lowest", "empty -> lastModern");
    Check(NormalizeModernMaterialScheme("weird") == DefaultModernMaterialScheme(), "unknown -> default");
}

// The explicit viewport reapply (boot, ini reload, EXU request) must follow
// the same fail-open rule as the setMaterialScheme hook: a scheme that is
// neither engine-native nor ours is left alone, and the Glow compositor is
// only ever switched off by Retro or switched back on after Retro.
void TestViewportReapplyFailsOpen()
{
    std::printf("TestViewportReapplyFailsOpen\n");

    for (const Profile profile : { Profile::Redux, Profile::Enhanced, Profile::Retro })
    {
        const ViewportReapplyDecision custom = DecideViewportSchemeReapply(profile, "my-cool-mod", "high-pssm");
        Check(custom.foreignScheme && !custom.rewriteScheme, "a custom scheme is left alone");
        const ViewportReapplyDecision empty = DecideViewportSchemeReapply(profile, "", "high-pssm");
        Check(empty.foreignScheme && !empty.rewriteScheme, "an empty scheme is left alone");
        const ViewportReapplyDecision ogreDefault = DecideViewportSchemeReapply(profile, "Default", {});
        Check(ogreDefault.foreignScheme && !ogreDefault.rewriteScheme, "Ogre's Default scheme is left alone");
    }

    ViewportReapplyDecision d = DecideViewportSchemeReapply(Profile::Enhanced, "high-pssm", {});
    Check(!d.foreignScheme && d.rewriteScheme && std::string(d.scheme) == "en-high-pssm", "enhanced prefixes a native base");
    d = DecideViewportSchemeReapply(Profile::Enhanced, "en-high-pssm", {});
    Check(!d.foreignScheme && !d.rewriteScheme, "already enhanced: nothing to write");
    d = DecideViewportSchemeReapply(Profile::Redux, "en-medium-noshadow", {});
    Check(d.rewriteScheme && std::string(d.scheme) == "medium-noshadow", "redux strips our prefix");
    d = DecideViewportSchemeReapply(Profile::Redux, "high-pssm", {});
    Check(!d.foreignScheme && !d.rewriteScheme, "redux on a native base: nothing to write");
    d = DecideViewportSchemeReapply(Profile::Retro, "medium-noshadow", {});
    Check(d.rewriteScheme && std::string(d.scheme) == "og-medium-noshadow", "retro prefixes a native base");
    d = DecideViewportSchemeReapply(Profile::Enhanced, "og-low", {});
    Check(d.rewriteScheme && std::string(d.scheme) == "en-low", "retro to enhanced swaps the prefix");
    d = DecideViewportSchemeReapply(Profile::Enhanced, "en-weird", "medium-pssm");
    Check(d.rewriteScheme && std::string(d.scheme) == "en-medium-pssm", "our prefix on an unknown base falls back to the last modern base");

    ExpectEq(static_cast<uint32_t>(DecideGlowCompositor(Profile::Retro, false)), static_cast<uint32_t>(GlowAction::Disable), "retro disables glow");
    ExpectEq(static_cast<uint32_t>(DecideGlowCompositor(Profile::Retro, true)), static_cast<uint32_t>(GlowAction::Disable), "retro keeps glow off");
    ExpectEq(static_cast<uint32_t>(DecideGlowCompositor(Profile::Redux, true)), static_cast<uint32_t>(GlowAction::Restore), "leaving retro restores glow");
    ExpectEq(static_cast<uint32_t>(DecideGlowCompositor(Profile::Enhanced, true)), static_cast<uint32_t>(GlowAction::Restore), "enhanced after retro restores glow");
    ExpectEq(static_cast<uint32_t>(DecideGlowCompositor(Profile::Redux, false)), static_cast<uint32_t>(GlowAction::LeaveAlone), "redux leaves the engine's glow alone");
    ExpectEq(static_cast<uint32_t>(DecideGlowCompositor(Profile::Enhanced, false)), static_cast<uint32_t>(GlowAction::LeaveAlone), "enhanced leaves the engine's glow alone");
}

void TestMandatoryResourceLossFallsBackToRedux()
{
    std::printf("TestMandatoryResourceLossFallsBackToRedux\n");
    // A deployment whose mandatory Enhanced resource set failed validation
    // (any one program/shader/texture missing or empty) must degrade
    // Enhanced to Redux even though the scheme layer itself is healthy.
    ResolverInput input = Baseline();
    input.userProfile = Profile::Enhanced;
    input.capabilityMask &= ~static_cast<uint32_t>(CapEnhancedResources);
    const ResolverResult result = ResolveRenderProfile(input);
    ExpectEq(static_cast<uint32_t>(result.effectiveProfile),
             static_cast<uint32_t>(Profile::Redux), "falls back to redux");
    Check(result.fellBack, "fallback reported");
    ExpectReason(result, "resource");

    // Same contract for a mission override: content cannot resurrect the
    // missing files.
    input.contentOverridePresent = true;
    input.contentOverride = ContentRequest::Enhanced;
    const ResolverResult overrideResult = ResolveRenderProfile(input);
    ExpectEq(static_cast<uint32_t>(overrideResult.effectiveProfile),
             static_cast<uint32_t>(Profile::Redux), "override cannot bypass resource gate");
}

void TestOptionalIblIsIndependentOfEnhancedGate()
{
    std::printf("TestOptionalIblIsIndependentOfEnhancedGate\n");
    // IBL is an OPTIONAL extra: its absence removes only the CapIblResources
    // bit and must NOT gate the profile.
    ResolverInput input = Baseline();
    input.userProfile = Profile::Enhanced;
    input.capabilityMask &= ~static_cast<uint32_t>(CapIblResources);
    const ResolverResult result = ResolveRenderProfile(input);
    ExpectEq(static_cast<uint32_t>(result.effectiveProfile),
             static_cast<uint32_t>(Profile::Enhanced), "enhanced survives ibl loss");
    Check(!result.fellBack, "ibl loss is not a fallback");
}

void TestProfileRequirementsMetSharedGate()
{
    std::printf("TestProfileRequirementsMetSharedGate\n");
    const uint32_t full = static_cast<uint32_t>(CapSchemeRewrite) |
                          static_cast<uint32_t>(CapEnhancedResources) |
                          static_cast<uint32_t>(CapObjectEnhanced);
    const uint32_t noResources = static_cast<uint32_t>(CapSchemeRewrite) |
                                 static_cast<uint32_t>(CapObjectEnhanced);
    const uint32_t noDx11 = static_cast<uint32_t>(CapSchemeRewrite) |
                            static_cast<uint32_t>(CapEnhancedResources);
    const uint32_t noScheme = static_cast<uint32_t>(CapEnhancedResources);

    // The shared gate used by BOTH ResolveRenderProfile and the runtime's
    // SupportsRenderProfile must keep the two in exact agreement.
    Check(ProfileRequirementsMet(Profile::Enhanced, full), "enhanced needs scheme, resources and DX11");
    Check(!ProfileRequirementsMet(Profile::Enhanced, noResources), "enhanced rejects missing resources");
    Check(!ProfileRequirementsMet(Profile::Enhanced, noScheme), "enhanced rejects missing scheme layer");
    Check(!ProfileRequirementsMet(Profile::Enhanced, noDx11), "enhanced rejects missing DX11 capability");
    Check(ProfileRequirementsMet(Profile::Retro, noResources), "retro needs only scheme layer");
    Check(!ProfileRequirementsMet(Profile::Retro, noScheme), "retro rejects missing scheme layer");
    Check(ProfileRequirementsMet(Profile::Redux, 0u), "redux always available");
}

void TestStableAbiRoundTrip()
{
    std::printf("TestStableAbiRoundTrip\n");
    ExpectEq(Abi::kRequestInherit, 0u, "inherit abi value frozen");
    ExpectEq(Abi::kRequestRetro, 1u, "retro abi value frozen");
    ExpectEq(Abi::kRequestRedux, 2u, "redux abi value frozen");
    ExpectEq(Abi::kRequestEnhanced, 3u, "enhanced abi value frozen");

    Profile profile = Profile::Redux;
    Check(Abi::ProfileFromAbi(Abi::kProfileEnhanced, profile), "parse enhanced");
    ExpectEq(static_cast<uint32_t>(profile), static_cast<uint32_t>(Profile::Enhanced), "parsed value");

    uint32_t abi = 0;
    Check(Abi::ProfileToAbi(Profile::Retro, abi) && abi == Abi::kProfileRetro, "roundtrip retro");
    Check(!Abi::ProfileFromAbi(42u, profile), "reject unknown profile");
    ContentRequest request = ContentRequest::Inherit;
    Check(!Abi::RequestFromAbi(999u, request), "reject unknown request");
    Check(Abi::RequestFromAbi(3u, request) && request == ContentRequest::Enhanced, "parse request enhanced");

    // Request-status values are frozen ABI: AppliedLive=0 keeps the
    // "success" reading older companions may assume; the others must not
    // collide with it.
    ExpectEq(Abi::kRequestStatusAppliedLive, 0u, "applied-live frozen");
    ExpectEq(Abi::kRequestStatusStoredDeferred, 1u, "stored-deferred frozen");
    ExpectEq(Abi::kRequestStatusRejectedValue, 2u, "rejected-value frozen");
    ExpectEq(Abi::kRequestStatusUnsupportedBuild, 3u, "unsupported-build frozen");
}

void TestParseTrnFogBreak()
{
    std::printf("TestParseTrnFogBreak\n");
    auto nearEq = [](float a, float b) {
        const float d = a - b;
        return d > -1e-4f && d < 1e-4f;
    };
    Check(nearEq(ParseTrnFogBreak(""), 0.50f), "empty defaults to 0.50");
    Check(nearEq(ParseTrnFogBreak("[NormalView]\nFogBreak=30\n"), 0.30f), "venus 30 -> 0.30");
    Check(nearEq(ParseTrnFogBreak("[NormalView]\r\n  fogbreak = 60 ; moon\r\n"), 0.60f), "case-insensitive + comment");
    Check(nearEq(ParseTrnFogBreak("[Other]\nFogBreak=20\n[NormalView]\nFogStart=100\n"), 0.50f), "ignores other sections");
    Check(nearEq(ParseTrnFogBreak("[NormalView]\nFogBreak=0\n"), 0.01f), "clamps low to 0.01");
    Check(nearEq(ParseTrnFogBreak("[NormalView]\nFogBreak=100\n"), 0.99f), "clamps high to 0.99");
    Check(nearEq(ParseTrnFogBreak("[NormalView]\nFogBreak=-15\n"), 0.01f), "negative clamps to 0.01");

    const char* kIoTrn =
        "[NormalView]\n"
        "FogBreak=50\n"
        "ShadowLuma=35\n"
        "GroundFogTop=40\n"
        "GroundFogBottom=10\n"
        "GroundFogStart=55\n"
        "wave=1\n"
        "[Size]\n"
        "MinX=-1280\n"
        "MinZ=98560\n"
        "Width=2560\n"
        "Depth=1280\n"
        "[Size]\n"
        "Width=9999\n"
        "[TextureType1] Lava Pool\n"
        "FlatColor= 96\n"
        "SolidA0 = io11sA0.map\n"
        "SolidA1 = io11sA1.map\n"
        "CapTo0_A0 = io10cA0.map\n";
    const LegacyTrnVisuals v = ParseLegacyTrnVisuals(kIoTrn);
    Check(nearEq(v.fogBreak, 0.50f), "io fogBreak 0.50");
    Check(nearEq(v.shadowLuma, 0.35f), "shadowLuma 35 -> 0.35");
    Check(v.groundFogEnabled, "groundFog enabled when top > bottom > 0");
    Check(nearEq(v.groundFogTop, 40.0f) && nearEq(v.groundFogBottom, 10.0f) && nearEq(v.groundFogStart, 55.0f),
          "groundFog bounds parsed");
    Check(v.waveCategory == 1, "wave=1 parsed");
    Check(nearEq(v.sizeMinX, -1280.0f) && nearEq(v.sizeMinZ, 98560.0f), "[Size] origin parsed");
    Check(nearEq(v.sizeWidth, 2560.0f) && nearEq(v.sizeDepth, 1280.0f), "first [Size] wins");

    const LegacyTrnVisuals stockZero = ParseLegacyTrnVisuals("[NormalView]\nShadowLuma=0\nGroundFogTop=0\n");
    Check(nearEq(stockZero.shadowLuma, 0.0f), "ShadowLuma=0 keeps carAmbient fallback sentinel");
    Check(!stockZero.groundFogEnabled, "GroundFogTop=0 disables ground fog");
    Check(stockZero.waveCategory == -1, "missing Wave defaults to -1");
}

void TestLegacyWaveCornerMask()
{
    // Two zones east-west (128 x 64 cells), zone by zone, each row-major.
    constexpr int kCellsX = 128, kCellsZ = 64;
    std::vector<uint8_t> mat(static_cast<size_t>(kCellsX) * kCellsZ * 2, 0);
    auto setCell = [&](int x, int z, unsigned entry) {
        const int zone = x / 64;
        const size_t index = static_cast<size_t>(zone) * 64 * 64 + static_cast<size_t>(z) * 64 + (x % 64);
        mat[index * 2] = static_cast<uint8_t>(entry & 0xFF);
        mat[index * 2 + 1] = static_cast<uint8_t>(entry >> 8);
    };
    // Solid material 1 (base 1, next 1) at cells (64..65, 0); a 1->0
    // transition at (66, 0) does not wave.
    setCell(64, 0, 0x1100);
    setCell(65, 0, 0x1103);
    setCell(66, 0, 0x1000);
    const std::vector<uint8_t> mask = BuildLegacyWaveCornerMask(mat.data(), mat.size(), 2, 1, 1);
    Check(mask.size() == static_cast<size_t>(kCellsX + 1) * (kCellsZ + 1), "corner grid is cells + 1");
    auto at = [&](int x, int z) { return mask[static_cast<size_t>(z) * (kCellsX + 1) + x]; };
    Check(at(65, 0) == 255, "corner between two waving edge cells is full");
    Check(at(64, 0) == 128 && at(66, 0) == 128, "corner beside one still cell is half");
    Check(at(65, 1) == 128, "corner above two waving cells, below none, is half");
    Check(at(64, 1) == 64, "corner touching one of four waving cells is a quarter");
    Check(at(67, 0) == 0 && at(10, 10) == 0, "transition and plain cells stay still");
    Check(BuildLegacyWaveCornerMask(mat.data(), mat.size() - 2, 2, 1, 1).empty(), "size mismatch refused");
    Check(BuildLegacyWaveCornerMask(mat.data(), mat.size(), 2, 1, 2).empty(), "no waving cells gives no mask");
}

int main()
{
    TestCleanReduxBaseline();
    TestContentOverrideWinsOverUser();
    TestInheritFollowsUserPreference();
    TestDx9EnhancedAlwaysFallsBackToRedux();
    TestSchemeLayerLossFallsBackWithReason();
    TestMandatoryResourceLossFallsBackToRedux();
    TestOptionalIblIsIndependentOfEnhancedGate();
    TestProfileRequirementsMetSharedGate();
    TestRequestedBackendMismatchIsReportedNotApplied();
    TestOverrideClearReturnsToUser();
    TestInvalidInputsResolveDeterministically();
    TestSchemePolicyMapping();
    TestViewportReapplyFailsOpen();
    TestStableAbiRoundTrip();
    TestParseTrnFogBreak();
    TestLegacyWaveCornerMask();

    if (OpenShimTest::FailureCount() != 0)
    {
        std::printf("\nrender_profile_tests FAILED (%d)\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("\nrender_profile_tests passed\n");
    return 0;
}
