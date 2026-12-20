// dx11_volumetric_fog_tests.cpp
// Pins the pure math and policy in include/dx11_volumetric_fog_policy.h.

#include "dx11_volumetric_fog_policy.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace
{
    using namespace BZROpenShim::VolumetricFog;

    int g_failures = 0;

    void Check(bool cond, const char* msg)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL: %s\n", msg);
            ++g_failures;
        }
    }

    bool Approx(float a, float b, float eps = 1.0e-4f)
    {
        return std::fabs(a - b) <= eps;
    }

    void TestSliceRoundTrip()
    {
        Check(Approx(SliceNormToDepth(0.0f), kFroxelNear), "slice 0 -> near");
        Check(Approx(SliceNormToDepth(1.0f), kFroxelFar), "slice 1 -> far");
        for (int i = 0; i <= 64; ++i)
        {
            const float s = static_cast<float>(i) / 64.0f;
            const float d = SliceNormToDepth(s);
            const float s2 = DepthToSliceNorm(d);
            Check(Approx(s, s2, 1.0e-4f), "slice->depth->slice round trip");
        }
        // Exponential distribution must give >= 30 slices in the first 32 m for crisp headlights.
        const float sliceAt32m = DepthToSliceNorm(32.0f) * static_cast<float>(kFroxelDepth);
        Check(sliceAt32m >= 30.0f && sliceAt32m <= 50.0f, "high slice density near camera");
    }

    void TestFogMediumGating()
    {
        // Moon / space: FOG_NONE -> inactive.
        FogMedium none = ComputeWorldFogMedium(kFogNone, 0.0f, 300.0f, 0.01f, 0.5f, 0.5f, 0.5f);
        Check(!none.active, "FOG_NONE stays inactive");

        // Black sky / airless linear fog -> inactive.
        FogMedium moon = ComputeWorldFogMedium(kFogLinear, 10.0f, 250.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        Check(!moon.active, "pure black fog stays inactive (Moon)");

        // Collapsed linear range -> inactive.
        FogMedium collapsed = ComputeWorldFogMedium(kFogLinear, 200.0f, 200.0f, 0.0f, 0.7f, 0.5f, 0.3f);
        Check(!collapsed.active, "collapsed linear fog range stays inactive");

        // Mars dusty haze -> active, moderate density.
        FogMedium mars = ComputeWorldFogMedium(kFogLinear, 40.0f, 260.0f, 0.0f, 0.65f, 0.42f, 0.28f);
        Check(mars.active, "Mars linear fog active");
        Check(mars.baseDensity > 0.003f && mars.baseDensity < 0.015f, "Mars density in sane range");

        // Titan thick fog (shorter range) -> denser than Mars.
        FogMedium titan = ComputeWorldFogMedium(kFogLinear, 10.0f, 110.0f, 0.0f, 0.55f, 0.48f, 0.30f);
        Check(titan.active, "Titan linear fog active");
        Check(titan.baseDensity > mars.baseDensity, "shorter fog range yields higher volumetric density");
    }

    void TestPhaseFunction()
    {
        // Numerical integration over solid angle (2*pi * integral_{-1}^1 P(u) du) must equal ~1.
        constexpr int kSteps = 2000;
        double integral = 0.0;
        const double du = 2.0 / kSteps;
        for (int i = 0; i < kSteps; ++i)
        {
            const float u = static_cast<float>(-1.0 + (i + 0.5) * du);
            integral += 2.0 * kPi * PhaseSunDualLobe(u) * du;
        }
        Check(std::fabs(integral - 1.0) < 0.01, "dual-lobe phase integrates to ~1.0");
        Check(PhaseSunDualLobe(1.0f) > PhaseSunDualLobe(0.0f) * 5.0f, "strong forward scatter toward sun");
        Check(PhaseSunDualLobe(-1.0f) > 0.008f, "non-zero back-scatter when sun is behind camera");
    }

    void TestShadowMatrixBias()
    {
        const float id[16] = {
            1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            0, 0, 0, 1
        };
        float out[16]{};
        BuildShadowTextureMatrix(id, id, out);
        // NDC (-1, 1, 0.5, 1) -> UV (0, 0, 0.5, 1)
        const float u = out[0] * (-1.0f) + out[1] * 1.0f + out[2] * 0.5f + out[3];
        const float v = out[4] * (-1.0f) + out[5] * 1.0f + out[6] * 0.5f + out[7];
        const float z = out[8] * (-1.0f) + out[9] * 1.0f + out[10] * 0.5f + out[11];
        Check(Approx(u, 0.0f) && Approx(v, 0.0f) && Approx(z, 0.5f), "NDC top-left maps to UV (0,0)");
    }

    void TestLocalLightPacking()
    {
        const float camPos[3] = { 0.0f, 5.0f, 0.0f };
        const float camFwd[3] = { 0.0f, 0.0f, -1.0f };
        RawLocalLight raw[3]{};

        // Light 0: player headlight right in front.
        raw[0].kind = kLightSpot;
        raw[0].pos[0] = 0.0f; raw[0].pos[1] = 5.0f; raw[0].pos[2] = -2.0f;
        raw[0].dir[0] = 0.0f; raw[0].dir[1] = 0.0f; raw[0].dir[2] = -1.0f;
        raw[0].color[0] = 1.0f; raw[0].color[1] = 0.95f; raw[0].color[2] = 0.85f;
        raw[0].range = 80.0f; // clamped to 55
        raw[0].cosInner = 0.95f;
        raw[0].cosOuter = 0.80f;

        // Light 1: explosion 20 m ahead.
        raw[1].kind = kLightPoint;
        raw[1].pos[0] = 5.0f; raw[1].pos[1] = 6.0f; raw[1].pos[2] = -20.0f;
        raw[1].color[0] = 2.0f; raw[1].color[1] = 1.0f; raw[1].color[2] = 0.3f;
        raw[1].range = 30.0f;

        // Light 2: far behind camera -> culled.
        raw[2].kind = kLightPoint;
        raw[2].pos[0] = 0.0f; raw[2].pos[1] = 5.0f; raw[2].pos[2] = 100.0f;
        raw[2].color[0] = 1.0f; raw[2].color[1] = 1.0f; raw[2].color[2] = 1.0f;
        raw[2].range = 20.0f;

        PackedVolumetricLight packed[kMaxLocalLights]{};
        const size_t n = PackLocalLights(raw, 3, camPos, camFwd, packed);
        Check(n == 2, "culls far-behind light, keeps headlight + explosion");
        Check(packed[0].colorKind[3] == 1.0f, "nearby headlight ranks first");
        Check(Approx(packed[0].posRange[3], 55.0f), "headlight range clamped to 55m");
        Check(packed[1].colorKind[3] == 0.0f, "explosion packed as point light");
    }

    void TestTemporalReset()
    {
        const float p0[3] = { 0, 0, 0 };
        const float p1[3] = { 1, 0, 0 };
        const float pJump[3] = { 50, 0, 0 };
        const float f0[3] = { 0, 0, -1 };
        const float f1[3] = { 0.1f, 0, -0.995f };
        const float fFlip[3] = { 0, 0, 1 };
        Check(!ShouldResetTemporalHistory(p0, p1, f0, f1), "normal motion keeps history");
        Check(ShouldResetTemporalHistory(p0, pJump, f0, f0), "teleport resets history");
        Check(ShouldResetTemporalHistory(p0, p0, f0, fFlip), "180-deg camera flip resets history");
    }

    void TestSunInscatterColor()
    {
        // isdfms15: dark purple fog (0.251, 0.196, 0.471 sRGB) under bright white sun (1.15).
        FogMedium purple = ComputeWorldFogMedium(kFogLinear, 100.0f, 275.0f, 0.0f, 0.251f, 0.196f, 0.471f);
        Check(purple.active, "purple fog active");
        const float whiteSun[3] = { 1.15f, 1.15f, 1.15f };
        float sunCol[3]{};
        ComputeSunInscatterColor(purple.linearColor, whiteSun, sunCol);
        // Must stay bounded to purple fog luminance (not ~1.15 white blow-out) and preserve purple hue (B > R > G).
        Check(sunCol[2] < 0.30f, "purple fog sun in-scatter stays bounded to fog luminance");
        Check(sunCol[2] > sunCol[0] * 2.5f && sunCol[0] > sunCol[1], "purple fog keeps strong blue/purple hue");

        // misn05 (Mars): warm orange fog (0.749, 0.478, 0.345 sRGB) under neutral sun (0.604).
        FogMedium mars = ComputeWorldFogMedium(kFogLinear, 175.0f, 540.0f, 0.0f, 0.749f, 0.478f, 0.345f);
        const float marsSun[3] = { 0.604f, 0.604f, 0.604f };
        ComputeSunInscatterColor(mars.linearColor, marsSun, sunCol);
        Check(sunCol[0] > 0.50f && sunCol[0] < 0.70f, "Mars peak sun in-scatter stays near baseline (~0.60)");
        Check(sunCol[0] > sunCol[1] && sunCol[1] > sunCol[2], "Mars keeps warm orange hue");

        // Coloured sun tints neutral fog shafts.
        const float neutralFog[3] = { 0.4f, 0.4f, 0.4f };
        const float warmSun[3] = { 1.0f, 0.5f, 0.2f };
        ComputeSunInscatterColor(neutralFog, warmSun, sunCol);
        Check(sunCol[0] > sunCol[1] * 1.8f && sunCol[1] > sunCol[2] * 2.0f, "coloured sun tints neutral fog");

        // Zero sun produces zero in-scatter.
        const float zeroSun[3] = { 0.0f, 0.0f, 0.0f };
        ComputeSunInscatterColor(mars.linearColor, zeroSun, sunCol);
        Check(sunCol[0] == 0.0f && sunCol[1] == 0.0f && sunCol[2] == 0.0f, "zero sun gives zero in-scatter");
    }
}

int main()
{
    TestSliceRoundTrip();
    TestFogMediumGating();
    TestPhaseFunction();
    TestShadowMatrixBias();
    TestLocalLightPacking();
    TestTemporalReset();
    TestSunInscatterColor();
    if (g_failures == 0)
    {
        std::printf("dx11_volumetric_fog_tests: all checks passed\n");
        return 0;
    }
    return 1;
}
