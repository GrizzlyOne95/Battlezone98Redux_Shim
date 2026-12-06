#pragma once

// Pure parts of the DX11 Enhanced "Cinematic Look" post pass
// (include/dx11_cinematic_look.h): the per-world grade table, the setting
// parsers and a CPU reference of the per-pixel tone curve that the pass's
// HLSL mirrors (src/patches/dx11_cinematic_look.cpp). No Win32 or D3D11.
//
// Per pixel, on the encoded 8-bit scene colour x (sRGB, 0..1):
//   linear    l = srgb_to_linear(x)
//   scene     s = l / (1 - kInverseK * min(l, 0.999)) * kExposure
//   clarity   s *= exp(kClarityAmount * (log(Y + e) - log(mean + e)) * midtone(Y))
//             with Y = luma(s) and mean its blur (sigma kClaritySigma * width)
//   filmic    c = aces_narkowicz(s)
//   toe       c = lerp(c, l, kToeStrength * (1 - saturate(l / kToeEnd))^2)
//   grade     c = max(c * gain + lift, 0)^(1/gamma); c = luma + (c - luma) * saturation
//   out       linear_to_srgb(saturate(c))
// CAS sharpening runs on the five source taps before the curve.
//
// The toe is the fix for the prototype's crushed shadows: ACES after the
// exposure has a slope of about 0.18 at black, so the darkest areas lost two
// stops and went muddy (Venus hills). It blends back toward the original
// linear value below mid grey and is exactly zero from kToeEnd up.

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace BZROpenShim
{
namespace CinematicLook
{
    // ---- curve constants (prototype look D, minus bloom) --------------------
    inline constexpr float kInverseK = 0.70f;
    inline constexpr float kExposure = 0.82f;
    inline constexpr float kToeStrength = 0.60f;
    inline constexpr float kToeEnd = 0.18f;
    inline constexpr float kClarityAmount = 0.28f;
    inline constexpr float kClaritySigma = 0.012f; // fraction of the target width
    inline constexpr float kClarityEpsilon = 0.02f;
    // The clarity mean is blurred at 1/kLumaDownsample of the target size.
    inline constexpr unsigned kLumaDownsample = 8;
    inline constexpr int kMaxBlurRadius = 24; // low-resolution texels

    // ---- settings --------------------------------------------------------
    inline constexpr float kDefaultStrength = 1.0f;
    inline constexpr float kDefaultSharpen = 0.35f;

    // A number in [0, maximum]; blank, garbage or non-finite gives fallback,
    // out of range clamps.
    inline float ParseClamped(const char* text, float fallback, float maximum)
    {
        if (!text)
            return fallback;
        while (*text == ' ' || *text == '\t')
            ++text;
        if (!*text)
            return fallback;
        char* end = nullptr;
        const double value = std::strtod(text, &end);
        if (end == text || !std::isfinite(value))
            return fallback;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
            ++end;
        if (*end && *end != ';')
            return fallback;
        if (value < 0.0)
            return 0.0f;
        if (value > maximum)
            return maximum;
        return static_cast<float>(value);
    }

    // CinematicLookStrength: 0 = original, 1 = full look.
    inline float ParseStrength(const char* text) { return ParseClamped(text, kDefaultStrength, 1.0f); }
    // CinematicSharpen: CAS sharpness, 0 = off.
    inline float ParseSharpen(const char* text) { return ParseClamped(text, kDefaultSharpen, 1.0f); }

    // ---- per-world grade table ------------------------------------------------
    struct Grade
    {
        float gain[3];
        float lift[3];
        float gamma;
        float saturation;
    };

    struct WorldGrade
    {
        const char* worldCode; // terrain atlas prefix (planet_environment_core.h)
        const char* name;
        Grade grade;
    };

    inline constexpr Grade kNeutralGrade = { { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.0f, 0.0f }, 1.0f, 1.0f };

    // Tuned worlds. Every other world (Io, Titan, Ganymede, Elysium, Achilles,
    // custom sets) gets kNeutralGrade: tone curve, clarity and sharpen only.
    inline constexpr WorldGrade kWorldGrades[] = {
        { "mn", "Moon",   { { 0.99f, 1.00f, 1.04f }, { 0.000f, 0.002f, 0.006f }, 1.00f, 0.92f } },
        { "ma", "Mars",   { { 1.05f, 0.99f, 0.92f }, { 0.004f, 0.000f, 0.004f }, 1.00f, 1.06f } },
        { "ve", "Venus",  { { 1.05f, 1.02f, 0.90f }, { 0.004f, 0.003f, 0.000f }, 0.98f, 1.06f } },
        { "eu", "Europa", { { 0.95f, 1.00f, 1.08f }, { 0.000f, 0.003f, 0.010f }, 1.00f, 0.94f } },
    };

    // Case-insensitive; null, empty or unknown codes give the neutral grade.
    inline const WorldGrade* FindWorldGrade(const char* worldCode)
    {
        if (!worldCode || !*worldCode)
            return nullptr;
        for (const WorldGrade& entry : kWorldGrades)
        {
            const char* a = entry.worldCode;
            const char* b = worldCode;
            while (*a && *b && (*a | 0x20) == (*b | 0x20))
            {
                ++a;
                ++b;
            }
            if (!*a && !*b)
                return &entry;
        }
        return nullptr;
    }

    inline const Grade& GradeForWorld(const char* worldCode)
    {
        const WorldGrade* entry = FindWorldGrade(worldCode);
        return entry ? entry->grade : kNeutralGrade;
    }

    // ---- CPU reference of the shader maths --------------------------------
    inline float SrgbToLinear(float x)
    {
        return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
    }

    inline float LinearToSrgb(float x)
    {
        x = x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
        return x <= 0.0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
    }

    inline float InverseTonemap(float linear)
    {
        const float x = linear < 0.0f ? 0.0f : (linear > 0.999f ? 0.999f : linear);
        return linear / (1.0f - kInverseK * x);
    }

    inline float AcesNarkowicz(float x)
    {
        const float a = 2.51f, b = 0.03f, c = 2.43f, d = 0.59f, e = 0.14f;
        const float y = (x * (a * x + b)) / (x * (c * x + d) + e);
        return y < 0.0f ? 0.0f : (y > 1.0f ? 1.0f : y);
    }

    inline float ToeWeight(float linear)
    {
        float t = linear / kToeEnd;
        t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
        return kToeStrength * (1.0f - t) * (1.0f - t);
    }

    // One channel through inverse tonemap, exposure, ACES and the toe, with
    // no clarity (a flat area, where the local mean equals the pixel).
    inline float ToneLinear(float linear)
    {
        const float filmic = AcesNarkowicz(InverseTonemap(linear) * kExposure);
        return filmic + (linear - filmic) * ToeWeight(linear);
    }

    inline float Luma(const float c[3])
    {
        return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
    }

    // Applies grade to linear RGB in place.
    inline void ApplyGrade(const Grade& grade, float c[3])
    {
        for (int i = 0; i < 3; ++i)
        {
            const float v = c[i] * grade.gain[i] + grade.lift[i];
            c[i] = std::pow(v > 0.0f ? v : 0.0f, 1.0f / grade.gamma);
        }
        const float y = Luma(c);
        for (int i = 0; i < 3; ++i)
        {
            const float v = y + (c[i] - y) * grade.saturation;
            c[i] = v > 0.0f ? v : 0.0f;
        }
    }

    // Midtone weight of the clarity term: 1 at mid grey (0.18), 0 four stops away.
    inline float ClarityMidtone(float sceneLuma)
    {
        float t = std::fabs(std::log2((sceneLuma + 1e-4f) / 0.18f)) / 4.0f;
        t = t > 1.0f ? 1.0f : t;
        return 1.0f - t * t;
    }

    // Encoded sRGB in, encoded sRGB out, for a flat area (clarity neutral).
    inline void LookFlat(const Grade& grade, const float in[3], float out[3])
    {
        float c[3];
        for (int i = 0; i < 3; ++i)
            c[i] = ToneLinear(SrgbToLinear(in[i]));
        ApplyGrade(grade, c);
        for (int i = 0; i < 3; ++i)
            out[i] = LinearToSrgb(c[i]);
    }

    // Gaussian sigma of the clarity blur in low-resolution texels.
    inline float BlurSigmaTexels(unsigned targetWidth)
    {
        return kClaritySigma * static_cast<float>(targetWidth) / static_cast<float>(kLumaDownsample);
    }

    // 3 sigma, at least 1, at most kMaxBlurRadius.
    inline int BlurRadius(float sigma)
    {
        const int r = static_cast<int>(std::ceil(3.0f * sigma));
        return r < 1 ? 1 : (r > kMaxBlurRadius ? kMaxBlurRadius : r);
    }

    inline unsigned LowResolution(unsigned full)
    {
        const unsigned low = (full + kLumaDownsample - 1) / kLumaDownsample;
        return low ? low : 1;
    }
}
}
