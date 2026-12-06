// dx11_cinematic_look_tests.cpp
//
// Pins the pure parts of the cinematic look post pass
// (include/dx11_cinematic_look_policy.h): the setting parsers, the per-world
// grade table, the tone curve with its shadow toe, the clarity blur sizing,
// and the formulas the pass's HLSL repeats (read from the shipped source).

#include "dx11_cinematic_look_policy.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include "test_check.h"

using OpenShimTest::Check;
using OpenShimTest::Require;
using namespace BZROpenShim::CinematicLook;

namespace
{
    bool Near(float a, float b, float tolerance = 1e-4f)
    {
        return std::fabs(a - b) <= tolerance;
    }

    bool SameGrade(const Grade& a, const Grade& b)
    {
        for (int i = 0; i < 3; ++i)
            if (a.gain[i] != b.gain[i] || a.lift[i] != b.lift[i])
                return false;
        return a.gamma == b.gamma && a.saturation == b.saturation;
    }

    void TestParsing()
    {
        CHECK(ParseStrength(nullptr) == kDefaultStrength);
        CHECK(ParseStrength("") == kDefaultStrength);
        CHECK(ParseStrength("  ") == kDefaultStrength);
        CHECK(ParseStrength("abc") == kDefaultStrength);
        CHECK(ParseStrength("0.5x") == kDefaultStrength);
        CHECK(Near(ParseStrength(" 0.5 "), 0.5f));
        CHECK(ParseStrength("0") == 0.0f);
        CHECK(ParseStrength("-1") == 0.0f);
        CHECK(ParseStrength("3") == 1.0f);
        CHECK(kDefaultStrength == 1.0f);

        CHECK(ParseSharpen(nullptr) == kDefaultSharpen);
        CHECK(ParseSharpen("nan") == kDefaultSharpen);
        CHECK(Near(ParseSharpen("0.8"), 0.8f));
        CHECK(ParseSharpen("0") == 0.0f);
        CHECK(ParseSharpen("2") == 1.0f);
        CHECK(Near(kDefaultSharpen, 0.35f));
    }

    void TestGradeTable()
    {
        CHECK(sizeof(kWorldGrades) / sizeof(kWorldGrades[0]) == 4);

        const Grade& moon = GradeForWorld("mn");
        CHECK(Near(moon.gain[0], 0.99f) && Near(moon.gain[1], 1.0f) && Near(moon.gain[2], 1.04f));
        CHECK(Near(moon.lift[2], 0.006f) && Near(moon.saturation, 0.92f) && moon.gamma == 1.0f);

        const Grade& mars = GradeForWorld("ma");
        CHECK(Near(mars.gain[0], 1.05f) && Near(mars.gain[1], 0.99f) && Near(mars.gain[2], 0.92f));
        CHECK(Near(mars.saturation, 1.06f) && mars.gamma == 1.0f);

        const Grade& venus = GradeForWorld("ve");
        CHECK(Near(venus.gain[0], 1.05f) && Near(venus.gain[1], 1.02f) && Near(venus.gain[2], 0.90f));
        CHECK(Near(venus.gamma, 0.98f) && Near(venus.saturation, 1.06f));

        const Grade& europa = GradeForWorld("eu");
        CHECK(Near(europa.gain[0], 0.95f) && Near(europa.gain[1], 1.0f) && Near(europa.gain[2], 1.08f));
        CHECK(Near(europa.lift[2], 0.010f) && Near(europa.saturation, 0.94f));

        // Case-insensitive, like the atlas names it comes from.
        CHECK(&GradeForWorld("MA") == &mars);
        CHECK(FindWorldGrade("Eu") != nullptr);

        // Every untuned world, and no world at all, is neutral.
        for (const char* code : { "io", "ti", "ga", "el", "ac", "xx", "m", "mna", "" })
        {
            CHECK(FindWorldGrade(code) == nullptr);
            CHECK(SameGrade(GradeForWorld(code), kNeutralGrade));
        }
        CHECK(SameGrade(GradeForWorld(nullptr), kNeutralGrade));
        CHECK(kNeutralGrade.gamma == 1.0f && kNeutralGrade.saturation == 1.0f);
    }

    void TestToneCurve()
    {
        CHECK(ToneLinear(0.0f) == 0.0f);
        // Monotonic over the whole input range.
        float previous = -1.0f;
        bool monotonic = true;
        for (int i = 0; i <= 2048; ++i)
        {
            const float v = ToneLinear(i / 2048.0f);
            monotonic = monotonic && v >= previous && v <= 1.0f;
            previous = v;
        }
        CHECK(monotonic);

        // The prototype curve crushed blacks to under a quarter of their
        // value; the toe keeps more than half.
        const float x = 0.002f;
        const float filmicOnly = AcesNarkowicz(InverseTonemap(x) * kExposure);
        CHECK(filmicOnly / x < 0.25f);
        CHECK(ToneLinear(x) / x > 0.6f);
        CHECK(ToneLinear(x) <= x);

        // At and above the toe end the curve is the prototype's exactly.
        for (float v : { kToeEnd, 0.3f, 0.6f, 0.9f })
            CHECK(ToneLinear(v) == AcesNarkowicz(InverseTonemap(v) * kExposure));
        CHECK(ToeWeight(kToeEnd) == 0.0f);
        CHECK(Near(ToeWeight(0.0f), kToeStrength));

        // Inverse tonemap: identity at 0, 1/(1-K) at display white.
        CHECK(InverseTonemap(0.0f) == 0.0f);
        CHECK(Near(InverseTonemap(0.5f), 0.5f / (1.0f - 0.35f)));

        // sRGB transfer round trip.
        for (float v : { 0.0f, 0.02f, 0.2f, 0.5f, 1.0f })
            CHECK(Near(LinearToSrgb(SrgbToLinear(v)), v, 1e-4f));
    }

    void TestLook()
    {
        // Neutral: black stays black, white stays at or under white, mid grey
        // stays grey and close to where it was.
        float out[3];
        const float black[3] = { 0.0f, 0.0f, 0.0f };
        LookFlat(kNeutralGrade, black, out);
        CHECK(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f);
        const float white[3] = { 1.0f, 1.0f, 1.0f };
        LookFlat(kNeutralGrade, white, out);
        CHECK(out[0] <= 1.0f && out[0] > 0.9f);
        const float grey[3] = { 0.5f, 0.5f, 0.5f };
        LookFlat(kNeutralGrade, grey, out);
        CHECK(Near(out[0], out[1], 1e-5f) && Near(out[1], out[2], 1e-5f));
        CHECK(out[0] > 0.4f && out[0] < 0.6f);

        // World grades tint grey the intended way.
        LookFlat(GradeForWorld("ma"), grey, out);
        CHECK(out[0] > out[2]);
        LookFlat(GradeForWorld("ve"), grey, out);
        CHECK(out[0] > out[2]);
        LookFlat(GradeForWorld("eu"), grey, out);
        CHECK(out[2] > out[0]);
        LookFlat(GradeForWorld("mn"), grey, out);
        CHECK(out[2] > out[0]);

        // Saturation below 1 pulls a colour toward its luma.
        float c[3] = { 0.3f, 0.2f, 0.1f };
        const float spread = c[0] - c[2];
        Grade desaturate = kNeutralGrade;
        desaturate.saturation = 0.5f;
        ApplyGrade(desaturate, c);
        CHECK(Near(c[0] - c[2], spread * 0.5f, 1e-5f));
    }

    void TestClarity()
    {
        CHECK(Near(ClarityMidtone(0.18f), 1.0f, 1e-3f));
        CHECK(ClarityMidtone(0.18f * 16.0f) == 0.0f);
        CHECK(ClarityMidtone(0.18f / 17.0f) == 0.0f);
        CHECK(ClarityMidtone(0.36f) > 0.9f);

        // Sigma 1.2% of the width, in 1/8-resolution texels.
        CHECK(Near(BlurSigmaTexels(3840), 5.76f));
        CHECK(BlurRadius(BlurSigmaTexels(3840)) == 18);
        CHECK(BlurRadius(BlurSigmaTexels(1600)) == 8);
        CHECK(BlurRadius(0.0f) == 1);
        CHECK(BlurRadius(100.0f) == kMaxBlurRadius);
        CHECK(LowResolution(3840) == 480);
        CHECK(LowResolution(1081) == 136);
        CHECK(LowResolution(1) == 1);
    }

    // The HLSL repeats the curve formulas; the parameters reach it from the
    // header through the constant buffer.
    void TestShaderContract()
    {
        std::ifstream file(OPENSHIM_CINEMATIC_LOOK_SOURCE, std::ios::binary);
        Require(file.good(), "cinematic look source readable");
        std::stringstream buffer;
        buffer << file.rdbuf();
        const std::string source = buffer.str();
        CHECK(source.find("saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14))") != std::string::npos);
        CHECK(source.find("l / (1.0 - curve.x * min(l, 0.999)) * curve.y") != std::string::npos);
        CHECK(source.find("saturate(abs(log2((y + 1.0e-4) / 0.18)) / 4.0)") != std::string::npos);
        CHECK(source.find("float3 toe = 1.0 - saturate(l / curve.w);") != std::string::npos);
        CHECK(source.find("c = lerp(c, l, curve.z * toe * toe);") != std::string::npos);
        CHECK(source.find("k.curve[0] = Look::kInverseK;") != std::string::npos);
        CHECK(source.find("k.curve[2] = Look::kToeStrength;") != std::string::npos);
    }
}

int main()
{
    TestParsing();
    TestGradeTable();
    TestToneCurve();
    TestLook();
    TestClarity();
    TestShaderContract();
    if (OpenShimTest::ExitCode() == 0)
        std::printf("dx11_cinematic_look_tests: all checks passed\n");
    return OpenShimTest::ExitCode();
}
