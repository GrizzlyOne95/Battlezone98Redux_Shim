#pragma once
// Pure policy for [Graphics] HdrOutput, HDR10 display output on DX11 (#1481):
// the setting parsers, the display decision, the transfer and gamut math, the
// highlight curve, and the HLSL the present pass runs (which repeats that
// math). Header-only so tests/dx11_hdr_output_policy_tests.cpp can check it
// without D3D, DXGI or Ogre. The runtime is src/patches/dx11_hdr_output.cpp;
// the design is Docs/DX11_HDR_DISPLAY_OUTPUT.md.
//
// The picture model. The game still renders an ordinary 8-bit SDR frame (the
// flip-model proxy, src/patches/dxgi_flip_model.cpp). At Present that frame
// is decoded to linear light, placed at "paper white" nits, moved from
// Rec.709 to Rec.2020 primaries and PQ-encoded into a 10-bit swap chain. So
// everything SDR (HUD, menus, shell, movies) sits at paper white and looks the
// way it does on an SDR monitor. Only where the DX11 Enhanced HDR pipeline saw
// scene light above SDR white (sun, explosions, bloom cores) is the pixel
// pushed above paper white, toward the display's peak.
#include <cmath>
#include <cstdlib>

namespace BZROpenShim
{
namespace HdrOutput
{
    // --- Settings ---------------------------------------------------------

    // Nits given to SDR white (HUD, menus, a lit white wall). 200 is the
    // common desktop-SDR-in-HDR level; ITU-R BT.2408 reference white is 203.
    constexpr float kDefaultPaperWhiteNits = 200.0f;
    constexpr float kMinPaperWhiteNits = 80.0f;
    constexpr float kMaxPaperWhiteNits = 500.0f;

    // Peak nits for highlights. 0 (the default) means "what the display
    // reports"; a display that reports nothing usable gets kFallbackPeakNits.
    constexpr float kAutoPeakNits = 0.0f;
    constexpr float kFallbackPeakNits = 1000.0f;
    constexpr float kMinReportedPeakNits = 250.0f;
    constexpr float kMaxPeakNits = 10000.0f;
    // Highlights never get more than this multiple of paper white, whatever
    // the display claims: the SDR image under them was graded for 1x.
    constexpr float kMaxHeadroom = 8.0f;

    // How the SDR frame is decoded. 2.2 matches what an SDR monitor does with
    // the same frame; 0 selects the piecewise sRGB curve Windows itself uses
    // for SDR windows on an HDR desktop (lighter shadows).
    constexpr float kDefaultSdrGamma = 2.2f;
    constexpr float kMinSdrGamma = 1.8f;
    constexpr float kMaxSdrGamma = 2.6f;

    // Scene light above SDR white at which a pixel has gained half of the
    // available headroom (see HighlightWeight).
    constexpr float kHighlightKnee = 3.0f;

    // Parses a finite float; false for null, blank, junk or trailing text.
    inline bool ParseFloat(const char* text, float& out)
    {
        if (!text)
            return false;
        while (*text == ' ' || *text == '\t')
            ++text;
        if (!*text)
            return false;
        char* end = nullptr;
        const float value = std::strtof(text, &end);
        if (end == text)
            return false;
        while (*end == ' ' || *end == '\t')
            ++end;
        if (*end || !std::isfinite(value))
            return false;
        out = value;
        return true;
    }

    inline float ParsePaperWhite(const char* text)
    {
        float value = 0.0f;
        if (!ParseFloat(text, value))
            return kDefaultPaperWhiteNits;
        if (value < kMinPaperWhiteNits)
            return kMinPaperWhiteNits;
        return value > kMaxPaperWhiteNits ? kMaxPaperWhiteNits : value;
    }

    // 0 or anything unreadable = auto.
    inline float ParsePeak(const char* text)
    {
        float value = 0.0f;
        if (!ParseFloat(text, value) || value <= 0.0f)
            return kAutoPeakNits;
        return value > kMaxPeakNits ? kMaxPeakNits : value;
    }

    // 0 = piecewise sRGB; anything unreadable = the default power curve.
    inline float ParseSdrGamma(const char* text)
    {
        float value = 0.0f;
        if (!ParseFloat(text, value))
            return kDefaultSdrGamma;
        if (value == 0.0f)
            return 0.0f;
        if (value < kMinSdrGamma)
            return kMinSdrGamma;
        return value > kMaxSdrGamma ? kMaxSdrGamma : value;
    }

    // The peak the highlights aim for: the configured value, else what the
    // display reports, else the fallback. Never below paper white.
    inline float ResolvePeakNits(float configuredPeak, float displayMaxLuminance, float paperWhite)
    {
        float peak = kFallbackPeakNits;
        if (configuredPeak > 0.0f)
            peak = configuredPeak;
        else if (std::isfinite(displayMaxLuminance) && displayMaxLuminance >= kMinReportedPeakNits)
            peak = displayMaxLuminance;
        if (peak > kMaxPeakNits)
            peak = kMaxPeakNits;
        return peak < paperWhite ? paperWhite : peak;
    }

    // Peak as a multiple of paper white, 1 to kMaxHeadroom.
    inline float Headroom(float paperWhite, float peak)
    {
        if (!(paperWhite > 0.0f) || !(peak > paperWhite))
            return 1.0f;
        const float ratio = peak / paperWhite;
        return ratio > kMaxHeadroom ? kMaxHeadroom : ratio;
    }

    // --- Swap chain and display decisions -----------------------------------

    // DXGI_FORMAT values, spelled as numbers so this header needs no SDK.
    constexpr unsigned kFormatR8G8B8A8Unorm = 28;
    constexpr unsigned kFormatB8G8R8A8Unorm = 87;
    constexpr unsigned kFormatR10G10B10A2Unorm = 24;
    constexpr unsigned kFormatR16G16Float = 34;

    // The 8-bit back-buffer formats the conversion pass knows how to read.
    // Anything else (sRGB views, 10-bit, float) keeps Ogre's own swap chain
    // format and HDR output stays off.
    constexpr bool IsConvertibleSdrFormat(unsigned dxgiFormat)
    {
        return dxgiFormat == kFormatR8G8B8A8Unorm || dxgiFormat == kFormatB8G8R8A8Unorm;
    }

    enum class Mode
    {
        // The display is not in HDR (or cannot take HDR10): the 10-bit swap
        // chain stays sRGB and the SDR frame is copied through unchanged.
        Passthrough,
        // HDR10: PQ transfer, Rec.2020 primaries.
        Hdr10,
    };

    // HDR10 only when the window's display is in HDR right now and the swap
    // chain accepted the HDR10 color space. Windows HDR off = Passthrough.
    constexpr Mode ChooseMode(bool displayHdrActive, bool hdr10ColorSpaceAccepted)
    {
        return displayHdrActive && hdr10ColorSpaceAccepted ? Mode::Hdr10 : Mode::Passthrough;
    }

    // The display is asked again when DXGI says its picture of the desktop is
    // stale (HDR toggled, monitor plugged), when the window moved to another
    // monitor, and otherwise never: both checks are cheap and run every
    // kProbeIntervalPresents presents.
    constexpr unsigned kProbeIntervalPresents = 30;
    constexpr bool ShouldCheckDisplay(unsigned presentsSinceCheck)
    {
        return presentsSinceCheck >= kProbeIntervalPresents;
    }
    constexpr bool ShouldReprobe(bool factoryCurrent, bool monitorChanged)
    {
        return !factoryCurrent || monitorChanged;
    }

    // A present pass that keeps failing (a view or the resolve copy cannot be
    // made) leaves the 10-bit back buffer unwritten: a black frame. After this
    // many in a row the swap chain is turned back into a plain 8-bit flip
    // chain, which needs no pass at all.
    constexpr unsigned kPresentFailuresBeforeSdr = 3;
    constexpr bool ShouldGiveUpOnHdr(unsigned consecutivePresentFailures)
    {
        return consecutivePresentFailures >= kPresentFailuresBeforeSdr;
    }

    // The highlight map only applies to the frame it was made for: same
    // target, same size, and submitted since the previous Present.
    constexpr bool HighlightMapUsable(bool submittedThisFrame, bool sameTarget,
                                      unsigned mapWidth, unsigned mapHeight,
                                      unsigned frameWidth, unsigned frameHeight)
    {
        return submittedThisFrame && sameTarget && mapWidth != 0 && mapHeight != 0 &&
               mapWidth == frameWidth && mapHeight == frameHeight;
    }

    // --- Transfer and gamut math (repeated in kShaderSource) ----------------

    // SMPTE ST 2084 (PQ) constants.
    constexpr float kPqM1 = 0.1593017578125f;
    constexpr float kPqM2 = 78.84375f;
    constexpr float kPqC1 = 0.8359375f;
    constexpr float kPqC2 = 18.8515625f;
    constexpr float kPqC3 = 18.6875f;
    constexpr float kPqMaxNits = 10000.0f;

    // Absolute luminance in nits -> PQ signal in [0, 1].
    inline float PqEncode(float nits)
    {
        float y = nits / kPqMaxNits;
        if (!(y > 0.0f))
            return 0.0f;
        if (y > 1.0f)
            y = 1.0f;
        const float p = std::pow(y, kPqM1);
        return std::pow((kPqC1 + kPqC2 * p) / (1.0f + kPqC3 * p), kPqM2);
    }

    // PQ signal in [0, 1] -> nits. Only the tests use it (round trip).
    inline float PqDecode(float signal)
    {
        if (!(signal > 0.0f))
            return 0.0f;
        if (signal > 1.0f)
            signal = 1.0f;
        const float p = std::pow(signal, 1.0f / kPqM2);
        const float numerator = p - kPqC1 > 0.0f ? p - kPqC1 : 0.0f;
        return kPqMaxNits * std::pow(numerator / (kPqC2 - kPqC3 * p), 1.0f / kPqM1);
    }

    // Linear Rec.709 -> linear Rec.2020 (ITU-R BT.2087). Rows sum to 1, so
    // white stays white.
    constexpr float kRec709ToRec2020[3][3] = {
        { 0.6274040f, 0.3292820f, 0.0433136f },
        { 0.0690970f, 0.9195400f, 0.0113612f },
        { 0.0163916f, 0.0880132f, 0.8955950f },
    };

    inline void Rec709ToRec2020(const float in[3], float out[3])
    {
        for (int row = 0; row < 3; ++row)
            out[row] = kRec709ToRec2020[row][0] * in[0] + kRec709ToRec2020[row][1] * in[1] +
                       kRec709ToRec2020[row][2] * in[2];
    }

    // Piecewise sRGB decode, one channel.
    inline float SrgbToLinear(float encoded)
    {
        if (!(encoded > 0.0f))
            return 0.0f;
        if (encoded <= 0.04045f)
            return encoded / 12.92f;
        return std::pow((encoded + 0.055f) / 1.055f, 2.4f);
    }

    // The SDR frame's decode: a pure power curve, or piecewise sRGB at 0.
    inline float DecodeSdr(float encoded, float sdrGamma)
    {
        if (!(encoded > 0.0f))
            return 0.0f;
        if (encoded > 1.0f)
            encoded = 1.0f;
        return sdrGamma > 0.0f ? std::pow(encoded, sdrGamma) : SrgbToLinear(encoded);
    }

    // --- Highlights -----------------------------------------------------------

    // How much of the headroom a pixel gets, from the scene's linear HDR
    // luminance (1.0 = SDR white, after exposure and bloom). Zero up to SDR
    // white with a zero slope there, so the boost fades in without an edge;
    // half at 1 + kHighlightKnee; approaches 1 for the sun.
    inline float HighlightWeight(float sceneLuminance)
    {
        if (!(sceneLuminance > 1.0f))
            return 0.0f;
        const float excess = sceneLuminance - 1.0f;
        const float e2 = excess * excess;
        return e2 / (e2 + kHighlightKnee * kHighlightKnee);
    }

    // The highlight map is made at the world/HUD seam, before the HUD. Where
    // the final frame is much darker than the tonemapped scene was (a HUD
    // panel, the map, a fade to black drawn over it) the boost is dropped:
    // 0 at half the scene's luminance or less, 1 at equal or brighter.
    inline float OverlayWeight(float finalLuminance, float sceneSdrLuminance)
    {
        if (!(sceneSdrLuminance > 1.0e-4f))
            return 0.0f;
        const float w = (finalLuminance / sceneSdrLuminance - 0.5f) * 2.0f;
        if (!(w > 0.0f))
            return 0.0f;
        return w > 1.0f ? 1.0f : w;
    }

    // What the decoded SDR pixel is multiplied by before paper white.
    inline float Boost(float headroom, float highlightWeight, float overlayWeight)
    {
        if (!(headroom > 1.0f))
            return 1.0f;
        return 1.0f + (headroom - 1.0f) * highlightWeight * overlayWeight;
    }

    // --- The shaders ---------------------------------------------------------
    //
    // One source, four entry points. VSMain is the usual three-vertex
    // fullscreen triangle. PSHighlightMap runs at the world/HUD seam (it
    // repeats the HDR pipeline's tonemap so its reference luminance matches
    // what the pipeline has just drawn). PSPassthrough and PSHdr10 run at
    // Present, from the 8-bit frame into the 10-bit back buffer.
    //
    // cbuffer: p0 = paper white nits, headroom, SDR gamma (0 = piecewise
    // sRGB), 1 when the highlight map is valid; p1 = bloom strength, exposure.
    constexpr char kShaderSource[] = R"OSHDR(
Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
SamplerState linearClamp : register(s0);

cbuffer HdrOutputParams : register(b0)
{
    float4 p0;
    float4 p1;
};

struct VSOut
{
    float4 pos : SV_POSITION;
    float2 uv : TEXCOORD0;
};

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

float3 AcesFilmic(float3 x)
{
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

// tex0 = the pipeline's linear FP16 scene, tex1 = its bloom chain mip 0.
// Out: x = highlight weight, y = the tonemapped scene's linear luminance.
float4 PSHighlightMap(VSOut i) : SV_TARGET
{
    float3 scene = max(tex0.SampleLevel(linearClamp, i.uv, 0.0).rgb, 0.0);
    float3 bloom = max(tex1.SampleLevel(linearClamp, i.uv, 0.0).rgb, 0.0);
    float3 hdr = (scene + bloom * p1.x) * p1.y;
    float3 mapped = AcesFilmic(hdr);
    float3 toe = 1.0 - saturate(hdr / 0.14);
    mapped = lerp(mapped, saturate(hdr), 0.45 * toe * toe);
    float excess = max(dot(hdr, kLuma) - 1.0, 0.0);
    float e2 = excess * excess;
    float weight = e2 / (e2 + 3.0 * 3.0);
    return float4(weight, dot(mapped, kLuma), 0.0, 1.0);
}

float3 SrgbToLinear(float3 c)
{
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, 2.4);
    return lerp(hi, lo, step(c, 0.04045));
}

float3 DecodeSdr(float3 c)
{
    c = saturate(c);
    if (p0.z > 0.0)
        return pow(c, p0.z);
    return SrgbToLinear(c);
}

float3 Rec709ToRec2020(float3 c)
{
    return float3(
        dot(c, float3(0.6274040, 0.3292820, 0.0433136)),
        dot(c, float3(0.0690970, 0.9195400, 0.0113612)),
        dot(c, float3(0.0163916, 0.0880132, 0.8955950)));
}

float3 PqEncode(float3 nits)
{
    float3 y = saturate(nits / 10000.0);
    float3 p = pow(y, 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375);
}

// tex0 = the finished 8-bit SDR frame, same size as the back buffer.
float4 PSPassthrough(VSOut i) : SV_TARGET
{
    return float4(tex0.Load(int3(int2(i.pos.xy), 0)).rgb, 1.0);
}

// tex0 = the finished 8-bit SDR frame, tex1 = the highlight map.
float4 PSHdr10(VSOut i) : SV_TARGET
{
    float3 sdr = tex0.Load(int3(int2(i.pos.xy), 0)).rgb;
    float3 lin = DecodeSdr(sdr);
    float boost = 1.0;
    if (p0.w > 0.5 && p0.y > 1.0)
    {
        float2 map = tex1.SampleLevel(linearClamp, i.uv, 0.0).xy;
        float finalLuma = dot(SrgbToLinear(saturate(sdr)), kLuma);
        float overlay = map.y > 1.0e-4 ? saturate((finalLuma / map.y - 0.5) * 2.0) : 0.0;
        boost = 1.0 + (p0.y - 1.0) * saturate(map.x) * overlay;
    }
    float3 nits = max(Rec709ToRec2020(lin * boost), 0.0) * p0.x;
    return float4(PqEncode(nits), 1.0);
}
)OSHDR";
}
}
