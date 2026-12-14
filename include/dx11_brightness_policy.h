#pragma once

// Pure parts of the DX11 "Brightness" post pass (include/dx11_brightness.h):
// the setting parser and a CPU reference of the per-pixel curve the pass's
// HLSL repeats (src/patches/dx11_brightness.cpp). No Win32 or D3D11.
//
// The setting is a gamma curve on the encoded 8-bit scene colour x (0..1):
//   out = x ^ (1 / brightness)
// 1.0 leaves the image alone, above 1 lifts shadows and midtones, below 1
// darkens them. Black stays black and white stays white, so nothing clips.

#include <cmath>
#include <cstdlib>

namespace BZROpenShim
{
namespace Brightness
{
    inline constexpr float kDefault = 1.0f;
    inline constexpr float kMinimum = 0.5f;
    inline constexpr float kMaximum = 2.0f;
    // Closer to 1.0 than this is "no change": the pass is skipped, so the
    // default costs nothing and leaves every pixel untouched.
    inline constexpr float kNeutralEpsilon = 0.005f;

    // [Graphics] Brightness. Blank, garbage or non-finite gives 1.0 (no
    // change); any number clamps to kMinimum..kMaximum, so 0 is the darkest
    // step, as the Options row shows it (ShimSettingIndexFromText).
    inline float Parse(const char* text)
    {
        if (!text)
            return kDefault;
        while (*text == ' ' || *text == '\t')
            ++text;
        if (!*text)
            return kDefault;
        char* end = nullptr;
        const double value = std::strtod(text, &end);
        if (end == text || !std::isfinite(value))
            return kDefault;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
            ++end;
        if (*end && *end != ';')
            return kDefault;
        if (value < kMinimum)
            return kMinimum;
        if (value > kMaximum)
            return kMaximum;
        return static_cast<float>(value);
    }

    inline bool IsNeutral(float brightness)
    {
        return std::fabs(brightness - kDefault) < kNeutralEpsilon;
    }

    // The exponent the shader raises the encoded colour to.
    inline float Exponent(float brightness)
    {
        return 1.0f / brightness;
    }

    // One encoded channel through the curve.
    inline float Apply(float encoded, float brightness)
    {
        const float x = encoded < 0.0f ? 0.0f : (encoded > 1.0f ? 1.0f : encoded);
        return std::pow(x, Exponent(brightness));
    }
}
}
