// dx11_brightness_policy_tests.cpp
//
// Pins the pure parts of the DX11 Brightness post pass
// (include/dx11_brightness_policy.h, issue #1473): the [Graphics] Brightness
// parser, the "1.0 means the pass is off" rule, the gamma curve, and the
// formula the pass's HLSL repeats (read from the shipped source).

#include "dx11_brightness_policy.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include "test_check.h"

using OpenShimTest::Check;
using OpenShimTest::Require;
using namespace BZROpenShim::Brightness;

namespace
{
    bool Near(float a, float b, float tolerance = 1e-5f)
    {
        return std::fabs(a - b) <= tolerance;
    }

    void TestParsing()
    {
        // Absent, blank and unreadable values leave the image alone.
        CHECK(Parse(nullptr) == kDefault);
        CHECK(Parse("") == kDefault);
        CHECK(Parse("   ") == kDefault);
        CHECK(Parse("bright") == kDefault);
        CHECK(Parse("120%") == kDefault);
        CHECK(Parse("1.2x") == kDefault);
        CHECK(Parse("nan") == kDefault);
        CHECK(Parse("inf") == kDefault);

        // Plain numbers, with the spacing and trailing comment an ini allows.
        CHECK(Near(Parse("1.0"), 1.0f));
        CHECK(Near(Parse("1"), 1.0f));
        CHECK(Near(Parse("1.2"), 1.2f));
        CHECK(Near(Parse("  0.8  "), 0.8f));
        CHECK(Near(Parse("1.3 ; brighter"), 1.3f));
        CHECK(Near(Parse("1.4\r\n"), 1.4f));

        // Out-of-range numbers clamp instead of resetting.
        CHECK(Near(Parse("0.1"), kMinimum));
        CHECK(Near(Parse("0"), kMinimum));
        CHECK(Near(Parse("-1.5"), kMinimum));
        CHECK(Near(Parse("9"), kMaximum));
        CHECK(Near(Parse("0.5"), kMinimum));
        CHECK(Near(Parse("2.0"), kMaximum));

        // Every value the Options row offers is accepted as written.
        const char* const offered[] = { "0.7", "0.8", "0.9", "1.0", "1.1", "1.2", "1.3", "1.4", "1.5" };
        for (const char* text : offered)
            Check(Near(Parse(text), static_cast<float>(std::atof(text))), std::string("row value parses: ") + text);
    }

    void TestNeutral()
    {
        // The shipped default is neutral, so the pass never runs for it.
        CHECK(IsNeutral(kDefault));
        CHECK(IsNeutral(Parse("1.0")));
        CHECK(IsNeutral(Parse("")));
        CHECK(IsNeutral(1.004f));
        CHECK(IsNeutral(0.996f));
        // The nearest steps the Options row offers are not neutral.
        CHECK(!IsNeutral(Parse("1.1")));
        CHECK(!IsNeutral(Parse("0.9")));
        CHECK(!IsNeutral(kMinimum));
        CHECK(!IsNeutral(kMaximum));
    }

    void TestCurve()
    {
        CHECK(Near(Exponent(1.0f), 1.0f));
        CHECK(Near(Exponent(2.0f), 0.5f));
        CHECK(Near(Exponent(0.5f), 2.0f));

        const float levels[] = { kMinimum, 0.7f, 0.9f, 1.0f, 1.1f, 1.5f, kMaximum };
        for (float brightness : levels)
        {
            // Black stays black and white stays white: nothing clips.
            CHECK(Near(Apply(0.0f, brightness), 0.0f));
            CHECK(Near(Apply(1.0f, brightness), 1.0f));
            // Out-of-range input is clamped like the shader's saturate().
            CHECK(Near(Apply(-0.5f, brightness), 0.0f));
            CHECK(Near(Apply(1.5f, brightness), 1.0f));
            // Monotonic: the order of tones is kept.
            float previous = 0.0f;
            for (int step = 1; step <= 255; ++step)
            {
                const float value = Apply(static_cast<float>(step) / 255.0f, brightness);
                Check(value > previous, "curve is strictly increasing");
                Check(value >= 0.0f && value <= 1.0f, "curve stays in range");
                previous = value;
            }
        }

        // 1.0 is the identity on every 8-bit level.
        for (int step = 0; step <= 255; ++step)
        {
            const float x = static_cast<float>(step) / 255.0f;
            Check(Near(Apply(x, 1.0f), x, 1e-6f), "1.0 leaves the level alone");
        }

        // Above 1 brightens midtones, below 1 darkens them, more with distance.
        CHECK(Apply(0.5f, 1.2f) > 0.5f);
        CHECK(Apply(0.5f, 1.5f) > Apply(0.5f, 1.2f));
        CHECK(Apply(0.5f, 0.8f) < 0.5f);
        CHECK(Apply(0.5f, 0.7f) < Apply(0.5f, 0.8f));
        // Known points: 0.25 ^ (1/2) = 0.5, 0.5 ^ 2 = 0.25.
        CHECK(Near(Apply(0.25f, 2.0f), 0.5f));
        CHECK(Near(Apply(0.5f, 0.5f), 0.25f));
    }

    // The HLSL repeats the curve; the exponent reaches it from the header
    // through the constant buffer.
    void TestShaderContract()
    {
        std::ifstream file(OPENSHIM_BRIGHTNESS_SOURCE, std::ios::binary);
        Require(file.good(), "brightness source readable");
        std::stringstream buffer;
        buffer << file.rdbuf();
        const std::string source = buffer.str();
        CHECK(source.find("return float4(pow(saturate(center.rgb), curve.x), center.a);") != std::string::npos);
        CHECK(source.find("constants.curve[0] = Brightness::Exponent(g_Brightness);") != std::string::npos);
        // The pass is skipped at the default, and reads the documented key.
        CHECK(source.find("Brightness::IsNeutral(g_Brightness)") != std::string::npos);
        CHECK(source.find("constexpr char kIniSection[] = \"Graphics\";") != std::string::npos);
        CHECK(source.find("constexpr char kIniKey[] = \"Brightness\";") != std::string::npos);
        // Only ordinary 8-bit targets: the curve expects encoded colour.
        CHECK(source.find("DXGI_FORMAT_R8G8B8A8_UNORM_SRGB") == std::string::npos);
    }
}

int main()
{
    TestParsing();
    TestNeutral();
    TestCurve();
    TestShaderContract();
    if (OpenShimTest::ExitCode() == 0)
        std::printf("dx11_brightness_policy_tests: all checks passed\n");
    return OpenShimTest::ExitCode();
}
