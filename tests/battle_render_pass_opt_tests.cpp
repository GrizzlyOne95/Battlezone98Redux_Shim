#include "battle_render_pass_opt.h"
#include "test_check.h"

#include <cstdio>
#include <cstring>

using namespace openshim::renderopt;
using OpenShimTest::Check;

int main()
{
    // 1. Half-rate far shadow cascades
    {
        ShadowCascadeCadence<8> cadence;
        const uintptr_t mainCam = 0x1000u;
        const uintptr_t light = 0x2000u;
        const uintptr_t texCam0 = 0x3000u;
        const uintptr_t texCam1 = 0x3010u;
        const uintptr_t texCam2 = 0x3020u;
        const float pos[3] = { 10.0f, 5.0f, 20.0f };

        // Cascade 0 never skips
        for (uint32_t f = 1u; f <= 10u; ++f)
            Check(!cadence.ShouldSkipCascade(texCam0, mainCam, light, 0u, f, pos), "cascade 0 never skips");

        // First sighting of cascade 1 & 2 always updates (frame 10)
        Check(!cadence.ShouldSkipCascade(texCam1, mainCam, light, 1u, 10u, pos), "cascade 1 first frame updates");
        Check(!cadence.ShouldSkipCascade(texCam2, mainCam, light, 2u, 10u, pos), "cascade 2 first frame updates");

        // Over 4 consecutive frames (12, 13, 14, 15):
        // cascade 1 updates on even frames (12, 14 -> 2/4 = half rate)
        // cascade 2 updates on frame % 4 == 1 (13 -> 1/4 = quarter rate)
        Check(!cadence.ShouldSkipCascade(texCam1, mainCam, light, 1u, 12u, pos), "cascade 1 updates on even frame 12");
        Check(cadence.ShouldSkipCascade(texCam2, mainCam, light, 2u, 12u, pos), "cascade 2 skips on frame 12");

        Check(cadence.ShouldSkipCascade(texCam1, mainCam, light, 1u, 13u, pos), "cascade 1 skips on odd frame 13");
        Check(!cadence.ShouldSkipCascade(texCam2, mainCam, light, 2u, 13u, pos), "cascade 2 updates on frame 13 (mod 4 == 1)");

        Check(!cadence.ShouldSkipCascade(texCam1, mainCam, light, 1u, 14u, pos), "cascade 1 updates on even frame 14");
        Check(cadence.ShouldSkipCascade(texCam2, mainCam, light, 2u, 14u, pos), "cascade 2 skips on frame 14");

        Check(cadence.ShouldSkipCascade(texCam1, mainCam, light, 1u, 15u, pos), "cascade 1 skips on odd frame 15");
        Check(cadence.ShouldSkipCascade(texCam2, mainCam, light, 2u, 15u, pos), "cascade 2 skips on frame 15 (quarter rate)");

        Check(!cadence.ShouldSkipCascade(texCam2, mainCam, light, 2u, 17u, pos), "cascade 2 updates again on frame 17 (mod 4 == 1)");

        // Camera teleport > 25m forces immediate update even on a skip frame
        const float jumped[3] = { 100.0f, 5.0f, 20.0f };
        Check(!cadence.ShouldSkipCascade(texCam1, mainCam, light, 1u, 19u, jumped), "camera jump forces update");

        // Light change forces immediate update
        Check(!cadence.ShouldSkipCascade(texCam2, mainCam, 0x2999u, 2u, 18u, jumped), "light change forces update");

        // Reset clears state
        cadence.Reset();
        Check(!cadence.ShouldSkipCascade(texCam1, mainCam, light, 1u, 21u, pos), "post-reset updates");
    }

    // 2. Debris / chunk mesh classification
    {
        Check(IsGlowOccluderMaterialName("MN_DETAIL_ATLAS", 15), "terrain atlas stays in the glow pass");
        Check(IsGlowOccluderMaterialName("bs_detail_atlas", 15), "lower-case terrain atlas stays in the glow pass");
        Check(!IsGlowOccluderMaterialName("ordnanceRed", 11), "ordnance may skip the glow pass");
        Check(!IsGlowOccluderMaterialName(nullptr, 0), "no name is not terrain");
        Check(IsDebrisMeshName("chunk1.mesh", 11), "chunk1.mesh is debris");
        Check(IsDebrisMeshName("CHUNK2.MESH", 11), "CHUNK2.MESH is debris");
        Check(IsDebrisMeshName("chunks/stock_chunk1.mesh", 24), "path/stock_chunk1.mesh is debris");
        Check(IsDebrisMeshName("openshim_chunk_avtank_0.mesh", 28), "openshim_chunk is debris");
        Check(IsDebrisMeshName("openshim_casing.mesh", 20), "openshim_casing is debris");
        Check(IsDebrisMeshName("debris01.mesh", 13), "debris01 is debris");
        Check(IsDebrisMeshName("avtank_chunk3.mesh", 18), "avtank_chunk3 is debris");

        Check(!IsDebrisMeshName("avtank.mesh", 11), "avtank is not debris");
        Check(!IsDebrisMeshName("ibrecy.mesh", 11), "ibrecy is not debris");
        Check(!IsDebrisMeshName("npscr1.mesh", 11), "npscr1 is scrap, not debris");
        Check(!IsDebrisMeshName("", 0), "empty is not debris");
    }

    // 3. Non-emissive glow pass classification + cache
    {
        const float one[3] = { 1.0f, 1.0f, 1.0f };
        const float zero[3] = { 0.0f, 0.0f, 0.0f };

        // BZBase default: ambient=1, diffuse=1, selfIllum=0, texture=black.png -> non-emissive
        Check(PassIsNonEmissiveInGlow(one, one, zero, 1, "black.png", 9), "BZBase black.png is non-emissive");
        Check(PassIsNonEmissiveInGlow(one, one, zero, 1, "textures/BLACK.PNG", 18), "path/BLACK.PNG is non-emissive");

        // All-zero colour -> non-emissive even with a texture
        Check(PassIsNonEmissiveInGlow(zero, zero, zero, 1, "avtank_e.dds", 12), "zero RGB is non-emissive");

        // Real emissive texture -> emissive (must NOT skip)
        Check(!PassIsNonEmissiveInGlow(one, one, zero, 1, "avtank_e.dds", 12), "avtank_e.dds is emissive");

        // Non-zero selfIllum -> emissive (must NOT skip)
        Check(!PassIsNonEmissiveInGlow(one, one, one, 1, "black.png", 9), "non-zero selfIllum is emissive");

        // No texture units with non-zero diffuse -> emissive (solid color glow)
        Check(!PassIsNonEmissiveInGlow(one, one, zero, 0, nullptr, 0), "untextured lit pass kept");

        MaterialGlowCache<64> cache;
        bool val = true;
        Check(!cache.Lookup(0x5000u, val), "miss before store");
        cache.Store(0x5000u, false);
        Check(cache.Lookup(0x5000u, val) && !val, "hit returns stored false");
        cache.Reset();
        Check(!cache.Lookup(0x5000u, val), "miss after reset");
    }

    if (OpenShimTest::FailureCount() != 0)
    {
        std::printf("battle_render_pass_opt_tests FAILED (%d)\n", OpenShimTest::FailureCount());
        return 1;
    }
    std::printf("battle_render_pass_opt_tests passed\n");
    return 0;
}
