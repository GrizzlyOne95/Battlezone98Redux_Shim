#pragma once

// Pure parts of the last-frame screen-space AO ([DX11Enhanced] ScreenSpaceAO,
// src/patches/dx11_ssao.cpp): settings parsing, the reprojection matrix the
// Enhanced shaders apply, the clip-w history test, and the reasons the effect
// can stand down. No Windows or D3D types; host-tested in
// tests/dx11_ssao_tests.cpp.
//
// Matrices use Ogre's layout: row-major storage, column-vector
// multiplication (clip = P * V * p), m[row * 4 + column].

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace BZROpenShim::Ssao
{
    // Must match OSE_SSAO_MAGIC and the t34/t35 registers in the Enhanced
    // SM4 shaders (checked by tests/dx11_ssao_tests.cpp).
    constexpr float kParamsMagic = 2048.5f;
    constexpr unsigned kAoSlot = 34;
    constexpr unsigned kParamsSlot = 35;
    constexpr unsigned kParamsTexels = 7;

    constexpr float kDefaultStrength = 1.0f;
    constexpr float kMaxStrength = 2.0f;
    // ScreenSpaceAODirect: the fraction of the AO applied to the sun's
    // direct diffuse light (0 = ambient/IBL only, 1 = full).
    constexpr float kDefaultDirect = 0.3f;
    // Relative clip-w difference above which a history texel is rejected.
    // Tight, so contact AO does not trail a moving unit onto the ground it
    // uncovers; the depth reconstruction is good to ~4e-4 at the 400 m fade.
    constexpr float kDepthTolerance = 0.02f;

    // Absent, blank or unparsable reads as the default; values are clamped
    // to [0, maximum].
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
        if (*end)
            return fallback;
        if (value < 0.0)
            return 0.0f;
        if (value > maximum)
            return maximum;
        return static_cast<float>(value);
    }

    // ScreenSpaceAOStrength, clamped to [0, kMaxStrength].
    inline float ParseStrength(const char* text)
    {
        return ParseClamped(text, kDefaultStrength, kMaxStrength);
    }

    // ScreenSpaceAODirect, clamped to [0, 1].
    inline float ParseDirect(const char* text)
    {
        return ParseClamped(text, kDefaultDirect, 1.0f);
    }

    // OPENSHIM_SSAO_DEBUG: "1" shows the raw AO; anything else is off.
    inline int ParseDebugMode(const char* text)
    {
        return text && std::strcmp(text, "1") == 0 ? 1 : 0;
    }

    inline void Multiply(const float a[16], const float b[16], float out[16])
    {
        float result[16];
        for (int row = 0; row < 4; ++row)
            for (int column = 0; column < 4; ++column)
            {
                double sum = 0.0;
                for (int k = 0; k < 4; ++k)
                    sum += static_cast<double>(a[row * 4 + k]) * b[k * 4 + column];
                result[row * 4 + column] = static_cast<float>(sum);
            }
        std::memcpy(out, result, sizeof(result));
    }

    // Inverse of an affine transform (last row 0 0 0 1). False when the 3x3
    // part is singular or the last row is not affine.
    inline bool InvertAffine(const float m[16], float out[16])
    {
        if (std::fabs(m[12]) > 1e-5f || std::fabs(m[13]) > 1e-5f || std::fabs(m[14]) > 1e-5f ||
            std::fabs(m[15] - 1.0f) > 1e-5f)
            return false;
        const double a = m[0], b = m[1], c = m[2];
        const double d = m[4], e = m[5], f = m[6];
        const double g = m[8], h = m[9], i = m[10];
        const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
        if (!std::isfinite(det) || std::fabs(det) < 1e-12)
            return false;
        const double r = 1.0 / det;
        double inv[9] = {
            (e * i - f * h) * r, (c * h - b * i) * r, (b * f - c * e) * r,
            (f * g - d * i) * r, (a * i - c * g) * r, (c * d - a * f) * r,
            (d * h - e * g) * r, (b * g - a * h) * r, (a * e - b * d) * r,
        };
        const double t[3] = { m[3], m[7], m[11] };
        float result[16] = {};
        for (int row = 0; row < 3; ++row)
        {
            result[row * 4 + 0] = static_cast<float>(inv[row * 3 + 0]);
            result[row * 4 + 1] = static_cast<float>(inv[row * 3 + 1]);
            result[row * 4 + 2] = static_cast<float>(inv[row * 3 + 2]);
            result[row * 4 + 3] = static_cast<float>(
                -(inv[row * 3 + 0] * t[0] + inv[row * 3 + 1] * t[1] + inv[row * 3 + 2] * t[2]));
        }
        result[15] = 1.0f;
        std::memcpy(out, result, sizeof(result));
        return true;
    }

    // Current view space -> previous clip space: prevProj * prevView *
    // inverse(curView). Both views must be the absolute camera views in the
    // same world frame; the shader's view-space position is invariant to
    // Ogre's camera-relative rendering, so no world translation is needed.
    inline bool BuildReprojection(const float prevView[16], const float prevProj[16],
                                  const float curView[16], float out[16])
    {
        float inverseView[16];
        if (!InvertAffine(curView, inverseView))
            return false;
        float prevViewProj[16];
        Multiply(prevProj, prevView, prevViewProj);
        Multiply(prevViewProj, inverseView, out);
        for (int i = 0; i < 16; ++i)
            if (!std::isfinite(out[i]))
                return false;
        return true;
    }

    // What the shader does with the matrix: previous-frame UV (top-left
    // origin) and clip w of a current view-space point. False when the point
    // was behind the previous camera or off its screen.
    inline bool Reproject(const float m[16], const float viewPos[3], float& u, float& v, float& w)
    {
        float clip[4];
        for (int row = 0; row < 4; ++row)
            clip[row] = m[row * 4 + 0] * viewPos[0] + m[row * 4 + 1] * viewPos[1] +
                        m[row * 4 + 2] * viewPos[2] + m[row * 4 + 3];
        w = clip[3];
        if (!(w > 1e-4f))
            return false;
        const float x = clip[0] / w;
        const float y = clip[1] / w;
        if (std::fabs(x) >= 1.0f || std::fabs(y) >= 1.0f)
            return false;
        u = x * 0.5f + 0.5f;
        v = 0.5f - y * 0.5f;
        return true;
    }

    // The per-texel history test in ose_ssao(): stored clip w must be valid
    // (sky and cleared pixels store 0) and within the relative tolerance.
    inline bool AcceptHistory(float expectedW, float storedW, float tolerance = kDepthTolerance)
    {
        return storedW > 0.0f && expectedW > 0.0f && std::fabs(storedW - expectedW) <= tolerance * expectedW;
    }

    // Clip w of the surface a depth-buffer value encodes, for a centered
    // perspective projection P (the AO compute shader's formula):
    // d = (P22 vz + P23) / (P32 vz)  =>  vz = P23 / (d P32 - P22), w = P32 vz.
    inline bool ClipWFromDepth(const float projection[16], float depth, float& w)
    {
        const double denominator = static_cast<double>(depth) * projection[14] - projection[10];
        if (std::fabs(denominator) < 1e-12)
            return false;
        const double vz = projection[11] / denominator;
        w = static_cast<float>(projection[14] * vz);
        return std::isfinite(w) && w > 0.0f;
    }

    // Why the effect is not running this frame; each is logged once.
    enum class Standby
    {
        None,
        NotDirect3D11,
        NotEnhancedProfile,
        NoDepthBound,
        UnsupportedDepth,
        NoCamera,
        ProjectionNotPerspective,
        ResourceFailure,
        DeviceRemoved,
    };

    inline const char* Describe(Standby reason)
    {
        switch (reason)
        {
        case Standby::None: return "running";
        case Standby::NotDirect3D11: return "the renderer is not Direct3D 11";
        case Standby::NotEnhancedProfile: return "the render profile is not Enhanced (Basic/Redux/Retro shaders have no AO input)";
        case Standby::NoDepthBound: return "no depth buffer is bound at the world/HUD boundary";
        case Standby::UnsupportedDepth: return "the bound depth buffer has an unsupported format, layout or size";
        case Standby::NoCamera: return "the main camera matrices could not be read";
        case Standby::ProjectionNotPerspective: return "the main camera projection is not a centered perspective";
        case Standby::ResourceFailure: return "AO shaders or textures could not be created";
        case Standby::DeviceRemoved: return "the D3D11 device was removed";
        }
        return "unknown";
    }
}
