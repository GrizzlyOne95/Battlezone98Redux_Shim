// dx11_hdr_output_policy_tests.cpp
//
// Pins the pure parts of [Graphics] HdrOutput, HDR10 display output on DX11
// (include/dx11_hdr_output_policy.h, #1481): the setting parsers, the peak
// and headroom rules, the swap chain and display decisions, the PQ and
// Rec.2020 math, the highlight curve, and that the HLSL the present pass
// runs repeats the same numbers. The last test reads the shipped HDR
// pipeline source: the highlight map repeats that pipeline's tonemap, and
// must be updated when the tonemap changes.
//
// What this does not do: run the HLSL. The C++ functions here mirror the
// shader; the shader is tied to them by exact text only, and its picture
// is checked in game.

#include "dx11_hdr_output_policy.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include "test_check.h"

#ifndef OPENSHIM_HDR_PIPELINE_SOURCE
#error "tests/CMakeLists.txt must define OPENSHIM_HDR_PIPELINE_SOURCE (path of src/patches/dx11_hdr_pipeline.cpp)"
#endif

using OpenShimTest::Require;
using namespace BZROpenShim::HdrOutput;

namespace
{
    bool Near(float a, float b, float tolerance = 1e-4f)
    {
        return std::fabs(a - b) <= tolerance;
    }

    bool Contains(const std::string& haystack, const char* needle)
    {
        return haystack.find(needle) != std::string::npos;
    }

    void TestParsing()
    {
        float value = -1.0f;
        CHECK(!ParseFloat(nullptr, value));
        CHECK(!ParseFloat("", value));
        CHECK(!ParseFloat("   ", value));
        CHECK(!ParseFloat("abc", value));
        CHECK(!ParseFloat("200nits", value));
        CHECK(!ParseFloat("nan", value));
        CHECK(!ParseFloat("inf", value));
        CHECK(value == -1.0f);
        CHECK(ParseFloat(" 250 ", value) && value == 250.0f);
        CHECK(ParseFloat("2.2\t", value) && Near(value, 2.2f));

        // Paper white: default on junk, clamped to the supported range.
        CHECK(ParsePaperWhite(nullptr) == kDefaultPaperWhiteNits);
        CHECK(ParsePaperWhite("") == kDefaultPaperWhiteNits);
        CHECK(ParsePaperWhite("bright") == kDefaultPaperWhiteNits);
        CHECK(ParsePaperWhite("200") == 200.0f);
        CHECK(ParsePaperWhite("10") == kMinPaperWhiteNits);
        CHECK(ParsePaperWhite("-50") == kMinPaperWhiteNits);
        CHECK(ParsePaperWhite("5000") == kMaxPaperWhiteNits);
        CHECK(kDefaultPaperWhiteNits >= kMinPaperWhiteNits && kDefaultPaperWhiteNits <= kMaxPaperWhiteNits);

        // Peak: 0, negative and junk all mean "ask the display".
        CHECK(ParsePeak(nullptr) == kAutoPeakNits);
        CHECK(ParsePeak("0") == kAutoPeakNits);
        CHECK(ParsePeak("-1") == kAutoPeakNits);
        CHECK(ParsePeak("auto") == kAutoPeakNits);
        CHECK(ParsePeak("1000") == 1000.0f);
        CHECK(ParsePeak("99999") == kMaxPeakNits);

        // SDR gamma: 0 keeps its meaning (piecewise sRGB), junk is the default.
        CHECK(ParseSdrGamma(nullptr) == kDefaultSdrGamma);
        CHECK(ParseSdrGamma("srgb") == kDefaultSdrGamma);
        CHECK(ParseSdrGamma("0") == 0.0f);
        CHECK(Near(ParseSdrGamma("2.4"), 2.4f));
        CHECK(ParseSdrGamma("1") == kMinSdrGamma);
        CHECK(ParseSdrGamma("9") == kMaxSdrGamma);
        CHECK(ParseSdrGamma("-2.2") == kMinSdrGamma);
    }

    void TestPeakAndHeadroom()
    {
        // A configured peak wins over the display.
        CHECK(ResolvePeakNits(800.0f, 1000.0f, 200.0f) == 800.0f);
        // Auto uses what the display reports.
        CHECK(ResolvePeakNits(kAutoPeakNits, 1000.0f, 200.0f) == 1000.0f);
        CHECK(ResolvePeakNits(kAutoPeakNits, 450.0f, 200.0f) == 450.0f);
        // A display that reports nothing usable gets the fallback.
        CHECK(ResolvePeakNits(kAutoPeakNits, 0.0f, 200.0f) == kFallbackPeakNits);
        CHECK(ResolvePeakNits(kAutoPeakNits, 80.0f, 200.0f) == kFallbackPeakNits);
        CHECK(ResolvePeakNits(kAutoPeakNits, std::nanf(""), 200.0f) == kFallbackPeakNits);
        CHECK(ResolvePeakNits(kAutoPeakNits, INFINITY, 200.0f) == kFallbackPeakNits);
        // Never above the PQ ceiling, never below paper white.
        CHECK(ResolvePeakNits(kAutoPeakNits, 50000.0f, 200.0f) == kMaxPeakNits);
        CHECK(ResolvePeakNits(150.0f, 1000.0f, 300.0f) == 300.0f);

        CHECK(Near(Headroom(200.0f, 1000.0f), 5.0f));
        CHECK(Near(Headroom(200.0f, 450.0f), 2.25f));
        CHECK(Headroom(200.0f, 200.0f) == 1.0f);
        CHECK(Headroom(200.0f, 100.0f) == 1.0f);
        CHECK(Headroom(0.0f, 1000.0f) == 1.0f);
        CHECK(Headroom(80.0f, 10000.0f) == kMaxHeadroom);
    }

    void TestDecisions()
    {
        // Only the two plain 8-bit back-buffer formats are converted.
        CHECK(IsConvertibleSdrFormat(kFormatR8G8B8A8Unorm));
        CHECK(IsConvertibleSdrFormat(kFormatB8G8R8A8Unorm));
        CHECK(!IsConvertibleSdrFormat(kFormatR10G10B10A2Unorm));
        CHECK(!IsConvertibleSdrFormat(kFormatR16G16Float));
        CHECK(!IsConvertibleSdrFormat(29)); // R8G8B8A8_UNORM_SRGB
        CHECK(!IsConvertibleSdrFormat(91)); // B8G8R8A8_UNORM_SRGB
        CHECK(!IsConvertibleSdrFormat(10)); // R16G16B16A16_FLOAT
        CHECK(!IsConvertibleSdrFormat(0));
        // The numbers are DXGI_FORMAT values; the runtime casts them.
        CHECK(kFormatR8G8B8A8Unorm == 28 && kFormatB8G8R8A8Unorm == 87);
        CHECK(kFormatR10G10B10A2Unorm == 24 && kFormatR16G16Float == 34);

        // HDR10 needs both the display in HDR and the color space accepted.
        CHECK(ChooseMode(true, true) == Mode::Hdr10);
        CHECK(ChooseMode(true, false) == Mode::Passthrough);
        CHECK(ChooseMode(false, true) == Mode::Passthrough);
        CHECK(ChooseMode(false, false) == Mode::Passthrough);

        CHECK(!ShouldCheckDisplay(0));
        CHECK(!ShouldCheckDisplay(kProbeIntervalPresents - 1));
        CHECK(ShouldCheckDisplay(kProbeIntervalPresents));
        CHECK(ShouldCheckDisplay(kProbeIntervalPresents + 100));

        // Black frames are not shown for long: three failed passes in a row
        // and the swap chain goes back to 8-bit.
        CHECK(!ShouldGiveUpOnHdr(0));
        CHECK(!ShouldGiveUpOnHdr(kPresentFailuresBeforeSdr - 1));
        CHECK(ShouldGiveUpOnHdr(kPresentFailuresBeforeSdr));
        CHECK(kPresentFailuresBeforeSdr >= 1 && kPresentFailuresBeforeSdr <= 10);

        CHECK(!ShouldReprobe(true, false));
        CHECK(ShouldReprobe(false, false));
        CHECK(ShouldReprobe(true, true));
        CHECK(ShouldReprobe(false, true));

        // The highlight map: this frame, this target, this size, or nothing.
        CHECK(HighlightMapUsable(true, true, 1920, 1080, 1920, 1080));
        CHECK(!HighlightMapUsable(false, true, 1920, 1080, 1920, 1080));
        CHECK(!HighlightMapUsable(true, false, 1920, 1080, 1920, 1080));
        CHECK(!HighlightMapUsable(true, true, 1280, 720, 1920, 1080));
        CHECK(!HighlightMapUsable(true, true, 1920, 1080, 1920, 1200));
        CHECK(!HighlightMapUsable(true, true, 0, 0, 0, 0));
    }

    void TestPq()
    {
        // Published ST 2084 points.
        CHECK(PqEncode(0.0f) == 0.0f);
        CHECK(PqEncode(-5.0f) == 0.0f);
        CHECK(Near(PqEncode(100.0f), 0.5081f, 5e-4f));
        CHECK(Near(PqEncode(203.0f), 0.5807f, 5e-4f));
        CHECK(Near(PqEncode(1000.0f), 0.7518f, 5e-4f));
        CHECK(Near(PqEncode(10000.0f), 1.0f, 1e-5f));
        CHECK(Near(PqEncode(50000.0f), 1.0f, 1e-5f));

        // Monotonic, and the round trip holds across the range.
        float previous = 0.0f;
        for (float nits : { 0.01f, 0.1f, 1.0f, 10.0f, 80.0f, 200.0f, 500.0f, 1000.0f, 4000.0f, 10000.0f })
        {
            const float signal = PqEncode(nits);
            CHECK(signal > previous);
            previous = signal;
            CHECK(Near(PqDecode(signal), nits, nits * 0.01f + 1e-3f));
        }
        CHECK(PqDecode(0.0f) == 0.0f);
        CHECK(Near(PqDecode(2.0f), kPqMaxNits, 1.0f));

        // The constants as ST 2084 defines them.
        CHECK(Near(kPqM1, 2610.0f / 16384.0f, 1e-7f));
        CHECK(Near(kPqM2, 2523.0f / 4096.0f * 128.0f, 1e-5f));
        CHECK(Near(kPqC1, 3424.0f / 4096.0f, 1e-7f));
        CHECK(Near(kPqC2, 2413.0f / 4096.0f * 32.0f, 1e-5f));
        CHECK(Near(kPqC3, 2392.0f / 4096.0f * 32.0f, 1e-5f));
        CHECK(Near(kPqC1, kPqC3 - kPqC2 + 1.0f, 1e-5f));
    }

    void TestGamut()
    {
        // Rows sum to 1: grey stays grey, white stays white.
        for (int row = 0; row < 3; ++row)
            CHECK(Near(kRec709ToRec2020[row][0] + kRec709ToRec2020[row][1] + kRec709ToRec2020[row][2], 1.0f, 1e-5f));
        const float white[3] = { 1.0f, 1.0f, 1.0f };
        float out[3] = {};
        Rec709ToRec2020(white, out);
        CHECK(Near(out[0], 1.0f, 1e-5f) && Near(out[1], 1.0f, 1e-5f) && Near(out[2], 1.0f, 1e-5f));

        // Rec.709 primaries land inside Rec.2020: no negative components, and
        // pure red is no longer pure.
        const float red[3] = { 1.0f, 0.0f, 0.0f };
        Rec709ToRec2020(red, out);
        CHECK(Near(out[0], 0.627404f, 1e-5f) && out[1] > 0.0f && out[2] > 0.0f);
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 3; ++column)
                CHECK(kRec709ToRec2020[row][column] > 0.0f);

        // Luminance is preserved: Rec.709 luma of the input equals Rec.2020
        // luma of the output.
        const float colour[3] = { 0.8f, 0.3f, 0.1f };
        Rec709ToRec2020(colour, out);
        const float luma709 = 0.2126f * colour[0] + 0.7152f * colour[1] + 0.0722f * colour[2];
        const float luma2020 = 0.2627f * out[0] + 0.6780f * out[1] + 0.0593f * out[2];
        CHECK(Near(luma709, luma2020, 1e-3f));
    }

    void TestSdrDecode()
    {
        CHECK(SrgbToLinear(0.0f) == 0.0f);
        CHECK(SrgbToLinear(-1.0f) == 0.0f);
        CHECK(Near(SrgbToLinear(1.0f), 1.0f, 1e-6f));
        CHECK(Near(SrgbToLinear(0.5f), 0.21404f, 1e-4f));
        CHECK(Near(SrgbToLinear(0.04045f), 0.04045f / 12.92f, 1e-7f));

        CHECK(DecodeSdr(0.0f, 2.2f) == 0.0f);
        CHECK(DecodeSdr(-0.5f, 2.2f) == 0.0f);
        CHECK(Near(DecodeSdr(1.0f, 2.2f), 1.0f, 1e-6f));
        CHECK(Near(DecodeSdr(2.0f, 2.2f), 1.0f, 1e-6f));
        CHECK(Near(DecodeSdr(0.5f, 2.2f), std::pow(0.5f, 2.2f), 1e-6f));
        CHECK(Near(DecodeSdr(0.5f, 0.0f), SrgbToLinear(0.5f), 1e-7f));
        // The power curve keeps shadows darker than piecewise sRGB does.
        CHECK(DecodeSdr(0.1f, 2.2f) < DecodeSdr(0.1f, 0.0f));

        // SDR white lands on paper white: PQ(paper white), not PQ(peak).
        const float whiteNits = DecodeSdr(1.0f, kDefaultSdrGamma) * Boost(5.0f, 0.0f, 1.0f) * kDefaultPaperWhiteNits;
        CHECK(Near(whiteNits, kDefaultPaperWhiteNits, 1e-3f));
    }

    void TestHighlights()
    {
        // Nothing at or under SDR white, half at the knee, toward 1 beyond.
        CHECK(HighlightWeight(0.0f) == 0.0f);
        CHECK(HighlightWeight(0.5f) == 0.0f);
        CHECK(HighlightWeight(1.0f) == 0.0f);
        CHECK(HighlightWeight(std::nanf("")) == 0.0f);
        CHECK(Near(HighlightWeight(1.0f + kHighlightKnee), 0.5f, 1e-6f));
        CHECK(HighlightWeight(1.05f) < 0.001f); // fades in without an edge
        CHECK(HighlightWeight(100.0f) > 0.99f);
        CHECK(HighlightWeight(1.0e6f) <= 1.0f);
        float previous = 0.0f;
        for (float luminance = 1.0f; luminance < 40.0f; luminance += 0.5f)
        {
            const float weight = HighlightWeight(luminance);
            CHECK(weight >= previous && weight <= 1.0f);
            previous = weight;
        }

        // Overlay: a pixel the HUD darkened loses the boost.
        CHECK(OverlayWeight(0.8f, 0.8f) == 1.0f);
        CHECK(OverlayWeight(1.0f, 0.8f) == 1.0f);
        CHECK(OverlayWeight(0.4f, 0.8f) == 0.0f);
        CHECK(OverlayWeight(0.0f, 0.8f) == 0.0f);
        CHECK(Near(OverlayWeight(0.6f, 0.8f), 0.5f, 1e-5f));
        CHECK(OverlayWeight(0.5f, 0.0f) == 0.0f);
        CHECK(OverlayWeight(0.5f, std::nanf("")) == 0.0f);

        // Boost: 1 without headroom or weight, the full headroom at 1 and 1.
        CHECK(Boost(1.0f, 1.0f, 1.0f) == 1.0f);
        CHECK(Boost(0.5f, 1.0f, 1.0f) == 1.0f);
        CHECK(Boost(5.0f, 0.0f, 1.0f) == 1.0f);
        CHECK(Boost(5.0f, 1.0f, 0.0f) == 1.0f);
        CHECK(Near(Boost(5.0f, 1.0f, 1.0f), 5.0f, 1e-6f));
        CHECK(Near(Boost(5.0f, 0.5f, 1.0f), 3.0f, 1e-6f));

        // End to end at the defaults on a 1000 nit display: the brightest
        // highlight reaches the peak and nothing passes it.
        const float headroom = Headroom(kDefaultPaperWhiteNits,
            ResolvePeakNits(kAutoPeakNits, 1000.0f, kDefaultPaperWhiteNits));
        const float brightest = DecodeSdr(1.0f, kDefaultSdrGamma) * Boost(headroom, 1.0f, 1.0f) * kDefaultPaperWhiteNits;
        CHECK(Near(brightest, 1000.0f, 1e-2f));
    }

    std::string ReadFile(const char* path)
    {
        std::ifstream in(path, std::ios::binary);
        std::ostringstream buffer;
        buffer << in.rdbuf();
        return buffer.str();
    }

    void TestShaderContract()
    {
        const std::string shader(kShaderSource);
        // Small enough for one MSVC string literal (16380 byte limit).
        CHECK(shader.size() < 16000);

        for (const char* entry : { "VSOut VSMain(", "float4 PSHighlightMap(", "float4 PSPassthrough(", "float4 PSHdr10(" })
            CHECK(Contains(shader, entry));

        // The PQ constants and the gamut matrix, as the header has them.
        CHECK(Contains(shader, "pow(y, 0.1593017578125)"));
        CHECK(Contains(shader, "(0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375"));
        CHECK(Contains(shader, "nits / 10000.0"));
        CHECK(Contains(shader, "float3(0.6274040, 0.3292820, 0.0433136)"));
        CHECK(Contains(shader, "float3(0.0690970, 0.9195400, 0.0113612)"));
        CHECK(Contains(shader, "float3(0.0163916, 0.0880132, 0.8955950)"));

        // The highlight knee and the overlay rule.
        char knee[64];
        std::snprintf(knee, sizeof(knee), "e2 / (e2 + %.1f * %.1f)", kHighlightKnee, kHighlightKnee);
        CHECK(Contains(shader, knee));
        CHECK(Contains(shader, "saturate((finalLuma / map.y - 0.5) * 2.0)"));
        CHECK(Contains(shader, "1.0 + (p0.y - 1.0) * saturate(map.x) * overlay"));

        // SDR decode: power curve when p0.z > 0, piecewise sRGB otherwise.
        CHECK(Contains(shader, "return pow(c, p0.z);"));
        CHECK(Contains(shader, "pow((c + 0.055) / 1.055, 2.4)"));

        CHECK(Contains(shader, "return lerp(hi, lo, step(c, 0.04045));"));
        // The order: boost in linear Rec.709, then gamut, then paper white
        // (p0.x), then PQ. Luma is Rec.709 luma.
        CHECK(Contains(shader, "float3 nits = max(Rec709ToRec2020(lin * boost), 0.0) * p0.x;"));
        CHECK(Contains(shader, "return float4(PqEncode(nits), 1.0);"));
        CHECK(Contains(shader, "static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);"));
        // The highlight test is only taken with a valid map (p0.w) and real
        // headroom (p0.y).
        CHECK(Contains(shader, "if (p0.w > 0.5 && p0.y > 1.0)"));

        // Passthrough copies the frame untouched: an exact texel load, no
        // sampling, no math.
        CHECK(Contains(shader, "return float4(tex0.Load(int3(int2(i.pos.xy), 0)).rgb, 1.0);"));

        // The highlight map repeats the HDR pipeline's tonemap. Both sources
        // must carry the same three lines; if the pipeline's change, change
        // PSHighlightMap with them.
        const std::string pipeline = ReadFile(OPENSHIM_HDR_PIPELINE_SOURCE);
        Require(!pipeline.empty(), "could not read " OPENSHIM_HDR_PIPELINE_SOURCE);
        for (const char* line : {
                 "return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));",
                 "float3 mapped = AcesFilmic(hdr);",
                 "float3 toe = 1.0 - saturate(hdr / 0.14);",
                 "mapped = lerp(mapped, saturate(hdr), 0.45 * toe * toe);" })
        {
            CHECK(Contains(shader, line));
            CHECK(Contains(pipeline, line));
        }

        // The map composes scene and bloom the way the pipeline's tonemap
        // does: bloom strength (p1.x) on the bloom, exposure (p1.y) on the sum.
        CHECK(Contains(shader, "float3 hdr = (scene + bloom * p1.x) * p1.y;"));
        // With volumetric fog, SSR and auto-exposure off (their defaults) the
        // pipeline composite reduces to the same scene + bloom, times exposure.
        // With them on, the pipeline writes the map itself from its final
        // composite (PSTonemapCompositeHdrMap); PSHighlightMap is the fallback.
        // The scene is clamped after the fog, not before: a fog-corrected sprite
        // is negative until the fog adds the haze back (#1754).
        CHECK(Contains(pipeline, "float3 hdr = scene.rgb;"));
        CHECK(Contains(pipeline, "    hdr = max(hdr, 0.0);"));
        CHECK(Contains(pipeline, "hdr += max(bloom, 0.0) * bloomParams.z;"));
        CHECK(Contains(pipeline, "float expScale = bloomParams.w;"));
        CHECK(Contains(pipeline, "hdr *= expScale;"));
        CHECK(Contains(pipeline, "float4 bloomParams;     // threshold, knee, bloomStrength, exposure"));
        CHECK(Contains(pipeline, "g_Runtime.width, g_Runtime.height, g_BloomStrength, g_Exposure);"));

        // Both map writers weigh the excess over SDR white the same way.
        for (const char* line : {
                 "float excess = max(dot(hdr, kLuma) - 1.0, 0.0);",
                 "float e2 = excess * excess;",
                 "float weight = e2 / (e2 + 3.0 * 3.0);" })
        {
            CHECK(Contains(shader, line));
            CHECK(Contains(pipeline, line));
        }
        CHECK(Contains(pipeline, "Dx11HdrOutputAcquireMapTarget(ctx, g_OrigRtv.Get(), g_Runtime.width, g_Runtime.height)"));
        CHECK(Contains(pipeline, "if (!hdrMapWritten)"));

        // And the pipeline hands its tonemap inputs over, once.
        const char* call = "Dx11HdrOutputSubmitScene(";
        const size_t first = pipeline.find(call);
        CHECK(first != std::string::npos);
        CHECK(first != std::string::npos && pipeline.find(call, first + 1) == std::string::npos);
    }
}

int main()
{
    TestParsing();
    TestPeakAndHeadroom();
    TestDecisions();
    TestPq();
    TestGamut();
    TestSdrDecode();
    TestHighlights();
    TestShaderContract();
    if (OpenShimTest::ExitCode() == 0)
        std::printf("dx11_hdr_output_policy_tests: all checks passed\n");
    return OpenShimTest::ExitCode();
}
