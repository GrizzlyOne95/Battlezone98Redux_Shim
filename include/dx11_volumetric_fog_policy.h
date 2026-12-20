#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace BZROpenShim::VolumetricFog
{
    constexpr uint32_t kFroxelWidth = 160;
    constexpr uint32_t kFroxelHeight = 90;
    constexpr uint32_t kFroxelDepth = 64;
    constexpr float kFroxelNear = 0.5f;
    constexpr float kFroxelFar = 256.0f;
    constexpr size_t kMaxLocalLights = 32;
    constexpr size_t kMaxShadowCascades = 3;

    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kInvFourPi = 1.0f / (4.0f * kPi);
    constexpr float kDefaultSunPhaseG = 0.72f;
    constexpr float kDefaultSunForwardWeight = 0.85f;

    // Matches Ogre::FogMode enum values.
    enum FogMode : int
    {
        kFogNone = 0,
        kFogExp = 1,
        kFogExp2 = 2,
        kFogLinear = 3,
    };

    enum LightKind : int
    {
        kLightPoint = 0,
        kLightSpot = 1,
    };

    struct FogMedium
    {
        bool active = false;
        float baseDensity = 0.0f;
        float linearColor[3] = { 0.0f, 0.0f, 0.0f };
        float maxRange = kFroxelFar;
    };

    struct RawLocalLight
    {
        int kind = kLightPoint; // kLightPoint or kLightSpot
        float pos[3] = { 0.0f, 0.0f, 0.0f };
        float dir[3] = { 0.0f, 0.0f, -1.0f }; // unit world direction light points toward (spots)
        float color[3] = { 0.0f, 0.0f, 0.0f }; // linear or sRGB diffuse * powerScale
        float range = 0.0f;
        float cosInner = 1.0f; // cos(innerAngle * 0.5) for spotlights
        float cosOuter = 0.5f; // cos(outerAngle * 0.5) for spotlights
    };

    // GPU constant/structured buffer element: 3 x float4 = 48 bytes.
    struct PackedVolumetricLight
    {
        float posRange[4] = { 0.0f, 0.0f, 0.0f, 0.0f };     // xyz = world pos, w = effective range
        float colorKind[4] = { 0.0f, 0.0f, 0.0f, 0.0f };    // rgb = linear radiance, w = 0 point / 1 spot
        float dirCones[4] = { 0.0f, 0.0f, -1.0f, 0.0f };    // xyz = spot dir, w = packed/cosOuter (invCone stored below or computed)
        float spotParams[4] = { 0.0f, 0.0f, 0.0f, 0.0f };   // x = cosOuter, y = 1 / max(cosInner - cosOuter, 1e-4), z = attenScale, w = 0
    };
    static_assert(sizeof(PackedVolumetricLight) == 64, "16-byte aligned HLSL struct");

    inline float SrgbChannelToLinear(float c)
    {
        if (!std::isfinite(c) || c <= 0.0f)
            return 0.0f;
        if (c >= 1.0f)
            return c; // allow HDR > 1 values to pass through
        if (c <= 0.04045f)
            return c / 12.92f;
        return std::pow((c + 0.055f) / 1.055f, 2.4f);
    }

    inline float SliceNormToDepth(float sliceNorm, float nearZ = kFroxelNear, float farZ = kFroxelFar)
    {
        const float t = (std::clamp)(sliceNorm, 0.0f, 1.0f);
        return nearZ * std::pow(farZ / nearZ, t);
    }

    inline float DepthToSliceNorm(float linearDepth, float nearZ = kFroxelNear, float farZ = kFroxelFar)
    {
        const float d = (std::clamp)(linearDepth, nearZ, farZ);
        const float invLogRatio = 1.0f / std::log2(farZ / nearZ);
        return std::log2(d / nearZ) * invLogRatio;
    }

    inline float PhaseHenyeyGreenstein(float cosTheta, float g)
    {
        const float ct = (std::clamp)(cosTheta, -1.0f, 1.0f);
        const float g2 = g * g;
        const float denom = (std::max)(1.0f + g2 - 2.0f * g * ct, 1.0e-4f);
        return (1.0f - g2) * kInvFourPi / (denom * std::sqrt(denom));
    }

    inline float PhaseSunDualLobe(float cosTheta,
                                  float g = kDefaultSunPhaseG,
                                  float forwardWeight = kDefaultSunForwardWeight)
    {
        return forwardWeight * PhaseHenyeyGreenstein(cosTheta, g) +
               (1.0f - forwardWeight) * kInvFourPi;
    }

    inline FogMedium ComputeWorldFogMedium(int fogMode,
                                           float fogStart,
                                           float fogEnd,
                                           float fogDensity,
                                           float fogColorR,
                                           float fogColorG,
                                           float fogColorB)
    {
        FogMedium m{};
        if (fogMode == kFogNone)
            return m;
        if (!std::isfinite(fogColorR) || !std::isfinite(fogColorG) || !std::isfinite(fogColorB))
            return m;

        const float lr = SrgbChannelToLinear((std::clamp)(fogColorR, 0.0f, 1.0f));
        const float lg = SrgbChannelToLinear((std::clamp)(fogColorG, 0.0f, 1.0f));
        const float lb = SrgbChannelToLinear((std::clamp)(fogColorB, 0.0f, 1.0f));
        const float luma = 0.2126f * lr + 0.7152f * lg + 0.0722f * lb;

        // Airless worlds (Moon, space) use FOG_NONE, collapsed range, or pure black fog.
        if (luma < 0.0015f)
            return m;

        float baseDensity = 0.0f;
        float maxRange = kFroxelFar;
        if (fogMode == kFogLinear)
        {
            if (!std::isfinite(fogStart) || !std::isfinite(fogEnd) || fogEnd <= fogStart + 1.0e-3f)
                return m;
            const float span = (std::clamp)(fogEnd - fogStart, 40.0f, 1000.0f);
            baseDensity = (std::clamp)(1.25f / span, 0.0012f, 0.030f);
            maxRange = (std::clamp)(fogEnd, 32.0f, kFroxelFar);
        }
        else if (fogMode == kFogExp || fogMode == kFogExp2)
        {
            if (!std::isfinite(fogDensity) || fogDensity <= 1.0e-6f)
                return m;
            baseDensity = (std::clamp)(fogDensity * 1.5f, 0.0012f, 0.030f);
        }
        else
        {
            return m;
        }

        m.active = true;
        m.baseDensity = baseDensity;
        m.linearColor[0] = lr;
        m.linearColor[1] = lg;
        m.linearColor[2] = lb;
        m.maxRange = maxRange;
        return m;
    }

    // Compute linear sun in-scatter radiance for the volumetric froxel grid.
    // Modulates the sun's hue by the fog medium's actual linear albedo (both hue
    // and luminance) rather than peak-normalizing the fog, so a bright white sun
    // cannot wash out a dark coloured fog (e.g. purple fog on isdfms15) while
    // keeping bright daylight worlds (Mars/Earth) and coloured suns intact.
    inline void ComputeSunInscatterColor(const float fogLinear[3],
                                         const float sunDiffuse[3],
                                         float outSunColor[3])
    {
        const float fr = (std::isfinite(fogLinear[0]) && fogLinear[0] > 0.0f) ? fogLinear[0] : 0.0f;
        const float fg = (std::isfinite(fogLinear[1]) && fogLinear[1] > 0.0f) ? fogLinear[1] : 0.0f;
        const float fb = (std::isfinite(fogLinear[2]) && fogLinear[2] > 0.0f) ? fogLinear[2] : 0.0f;
        const float sr = (std::isfinite(sunDiffuse[0]) && sunDiffuse[0] > 0.0f) ? sunDiffuse[0] : 0.0f;
        const float sg = (std::isfinite(sunDiffuse[1]) && sunDiffuse[1] > 0.0f) ? sunDiffuse[1] : 0.0f;
        const float sb = (std::isfinite(sunDiffuse[2]) && sunDiffuse[2] > 0.0f) ? sunDiffuse[2] : 0.0f;

        const float fogPeak = (std::max)({ fr, fg, fb });
        const float sunPeak = (std::max)({ sr, sg, sb });
        if (fogPeak <= 1.0e-5f || sunPeak <= 1.0e-5f)
        {
            outSunColor[0] = 0.0f;
            outSunColor[1] = 0.0f;
            outSunColor[2] = 0.0f;
            return;
        }

        // Unit-peak sun hue preserves coloured suns while preventing high
        // powerScale white suns from swamping dark fog media; dim suns fade out.
        const float sunPresence = (std::clamp)(sunPeak / 0.5f, 0.0f, 1.0f);
        constexpr float kSunInscatterGain = 1.15f;
        constexpr float kPeakBleed = 0.08f;
        const float scale = (kSunInscatterGain * sunPresence) / sunPeak;

        const float fog[3] = { fr, fg, fb };
        const float sun[3] = { sr, sg, sb };
        for (int i = 0; i < 3; ++i)
        {
            const float albedo = (1.0f - kPeakBleed) * fog[i] + kPeakBleed * fogPeak;
            outSunColor[i] = albedo * sun[i] * scale;
        }
    }

    inline void MultiplyMat4RowMajor(const float a[16], const float b[16], float out[16])
    {
        float tmp[16]{};
        for (int r = 0; r < 4; ++r)
        {
            for (int c = 0; c < 4; ++c)
            {
                tmp[r * 4 + c] =
                    a[r * 4 + 0] * b[0 * 4 + c] +
                    a[r * 4 + 1] * b[1 * 4 + c] +
                    a[r * 4 + 2] * b[2 * 4 + c] +
                    a[r * 4 + 3] * b[3 * 4 + c];
            }
        }
        for (int i = 0; i < 16; ++i)
            out[i] = tmp[i];
    }

    // Matches Ogre::AutoParamDataSource::getTextureViewProjMatrix:
    //   PROJECTIONCLIPSPACE2DTOIMAGESPACE_PERSPECTIVE * projWithRSDepth * view
    inline void BuildShadowTextureMatrix(const float projWithRSDepth[16],
                                         const float view[16],
                                         float outTexViewProj[16])
    {
        static constexpr float kClipToUv[16] = {
            0.5f,  0.0f, 0.0f, 0.5f,
            0.0f, -0.5f, 0.0f, 0.5f,
            0.0f,  0.0f, 1.0f, 0.0f,
            0.0f,  0.0f, 0.0f, 1.0f,
        };
        float vp[16]{};
        MultiplyMat4RowMajor(projWithRSDepth, view, vp);
        MultiplyMat4RowMajor(kClipToUv, vp, outTexViewProj);
    }

    inline bool ShouldResetTemporalHistory(const float prevCamPos[3],
                                           const float currCamPos[3],
                                           const float prevCamFwd[3],
                                           const float currCamFwd[3])
    {
        const float dx = currCamPos[0] - prevCamPos[0];
        const float dy = currCamPos[1] - prevCamPos[1];
        const float dz = currCamPos[2] - prevCamPos[2];
        const float distSq = dx * dx + dy * dy + dz * dz;
        if (!std::isfinite(distSq) || distSq > 15.0f * 15.0f)
            return true;
        const float dotFwd =
            prevCamFwd[0] * currCamFwd[0] +
            prevCamFwd[1] * currCamFwd[1] +
            prevCamFwd[2] * currCamFwd[2];
        if (!std::isfinite(dotFwd) || dotFwd < 0.75f)
            return true;
        return false;
    }

    inline size_t PackLocalLights(const RawLocalLight* lights,
                                  size_t count,
                                  const float camPos[3],
                                  const float camFwd[3],
                                  PackedVolumetricLight* outPacked,
                                  size_t maxOut = kMaxLocalLights)
    {
        if (!lights || !outPacked || count == 0 || maxOut == 0)
            return 0;

        struct Candidate
        {
            size_t index;
            float score;
            float effRange;
            float lr, lg, lb;
        };
        std::vector<Candidate> cands;
        cands.reserve((std::min)(count, size_t(128)));

        for (size_t i = 0; i < count; ++i)
        {
            const RawLocalLight& l = lights[i];
            if (!std::isfinite(l.pos[0]) || !std::isfinite(l.pos[1]) || !std::isfinite(l.pos[2]))
                continue;
            const float lr = SrgbChannelToLinear((std::max)(l.color[0], 0.0f));
            const float lg = SrgbChannelToLinear((std::max)(l.color[1], 0.0f));
            const float lb = SrgbChannelToLinear((std::max)(l.color[2], 0.0f));
            const float luma = 0.2126f * lr + 0.7152f * lg + 0.0722f * lb;
            if (!(luma > 1.0e-3f))
                continue;

            // Clamp volumetric range so unshadowed headlights/explosions stay local and crisp.
            const float rawRange = (std::isfinite(l.range) && l.range > 0.5f) ? l.range : 30.0f;
            const float maxAllowed = (l.kind == kLightSpot) ? 55.0f : 45.0f;
            const float effRange = (std::min)(rawRange, maxAllowed);

            const float vx = l.pos[0] - camPos[0];
            const float vy = l.pos[1] - camPos[1];
            const float vz = l.pos[2] - camPos[2];
            const float distSq = vx * vx + vy * vy + vz * vz;
            const float maxCull = kFroxelFar + effRange;
            if (distSq > maxCull * maxCull)
                continue;

            // Frustum-behind quick cull: drop lights far behind the camera.
            const float alongFwd = vx * camFwd[0] + vy * camFwd[1] + vz * camFwd[2];
            if (alongFwd < -effRange)
                continue;

            float score = (luma * effRange) / (std::max)(distSq, 16.0f);
            if (l.kind == kLightSpot && distSq < 40.0f * 40.0f)
                score *= 2.5f; // prioritize nearby headlights
            cands.push_back({ i, score, effRange, lr, lg, lb });
        }

        const size_t outCount = (std::min)(cands.size(), maxOut);
        if (cands.size() > outCount)
        {
            std::nth_element(cands.begin(), cands.begin() + outCount, cands.end(),
                [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
        }
        std::sort(cands.begin(), cands.begin() + outCount,
            [](const Candidate& a, const Candidate& b) { return a.score > b.score; });

        for (size_t i = 0; i < outCount; ++i)
        {
            const Candidate& c = cands[i];
            const RawLocalLight& l = lights[c.index];
            PackedVolumetricLight& p = outPacked[i];
            p.posRange[0] = l.pos[0];
            p.posRange[1] = l.pos[1];
            p.posRange[2] = l.pos[2];
            p.posRange[3] = c.effRange;

            p.colorKind[0] = c.lr;
            p.colorKind[1] = c.lg;
            p.colorKind[2] = c.lb;
            p.colorKind[3] = (l.kind == kLightSpot) ? 1.0f : 0.0f;

            float dx = l.dir[0], dy = l.dir[1], dz = l.dir[2];
            const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (len > 1.0e-5f)
            {
                dx /= len;
                dy /= len;
                dz /= len;
            }
            else
            {
                dx = 0.0f;
                dy = 0.0f;
                dz = -1.0f;
            }
            p.dirCones[0] = dx;
            p.dirCones[1] = dy;
            p.dirCones[2] = dz;
            p.dirCones[3] = 0.0f;

            const float cosOuter = (std::clamp)(l.cosOuter, -1.0f, 0.999f);
            const float cosInner = (std::clamp)(l.cosInner, cosOuter + 1.0e-4f, 1.0f);
            p.spotParams[0] = cosOuter;
            p.spotParams[1] = 1.0f / (std::max)(cosInner - cosOuter, 1.0e-4f);
            p.spotParams[2] = 1.0f / (std::max)(c.effRange, 1.0f);
            p.spotParams[3] = 0.0f;
        }
        return outCount;
    }
}
