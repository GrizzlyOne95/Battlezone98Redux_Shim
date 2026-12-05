// dx11_enhanced_refraction_policy.h
//
// SPDX-License-Identifier: MIT
//
// Pure decisions for the DX11 Enhanced special refraction pass
// ([DX11Enhanced] SpecialRefraction, src/patches/dx11_enhanced_refraction.cpp,
// Docs/DX11_ENHANCED_SPECIAL_REFRACTION.md): which special a unit is running,
// whether the local player may see its effect, and where on screen the effect
// goes. No Windows, D3D or engine types; host-tested in
// tests/dx11_enhanced_refraction_policy_tests.cpp.
//
// Flag bits, GOG Redux 2.2.301 (owner = *(special+0x18), the unit's obj76;
// the word is obj76+0x14, ObjectLayout kObjStateFlagsOffset):
//   ImageRefract::Activate FUN_004f2d20  owner+0x14 |= 0x40000400
//   ImageRefract::IsActive FUN_004f2ce0  tests 0x40000000
//   RadarDamper::Activate  FUN_005b1d30  owner+0x14 |= 0x20000001
// Both bits of a pair are required, so one stray bit never lights a unit up.
#pragma once

#include <cmath>
#include <cstdint>

namespace BZROpenShim
{
    namespace RefractionPolicy
    {
        constexpr std::uint32_t kImageRefractActiveBits = 0x40000400u;
        constexpr std::uint32_t kRadarDamperActiveBits = 0x20000001u;

        enum class SpecialKind : std::uint32_t
        {
            None = 0,
            Cloak = 1,     // Phantom VIR, class imagerefract: unit hidden
            RedField = 2,  // RED Field, class radardamper: radar jamming
        };

        inline SpecialKind DecodeSpecial(std::uint32_t stateFlags)
        {
            if ((stateFlags & kImageRefractActiveBits) == kImageRefractActiveBits)
                return SpecialKind::Cloak;
            if ((stateFlags & kRadarDamperActiveBits) == kRadarDamperActiveBits)
                return SpecialKind::RedField;
            return SpecialKind::None;
        }

        // Same team, or an ally per the engine's GameObject::IsAlly; team 0
        // (neutral) and unknown teams are never friendly.
        inline bool IsFriendly(int localTeam, int unitTeam, bool engineSaysAlly)
        {
            if (localTeam <= 0 || unitTeam <= 0)
                return false;
            return unitTeam == localTeam || engineSaysAlly;
        }

        // Either cloak bit alone (0x40000000 ImageRefract active, 0x400 the
        // hide bit multiplayer flags also honour) marks a hidden unit.
        constexpr std::uint32_t kAnyCloakBits = 0x40000000u | 0x00000400u;

        // Never reveal what a stock player could not know:
        //  - the player's own craft is skipped (cockpit view would be a
        //    full-screen smear, and the view mode is not read);
        //  - a non-friendly unit with either cloak bit set never draws, of
        //    any kind;
        //  - a non-friendly unit never draws without a depth test, which is
        //    what keeps it from showing through terrain;
        //  - a cloak shows only on friendly units, single or multiplayer;
        //  - a RED Field (the unit is visible anyway) shows on every unit in
        //    single player and on friendly units in multiplayer.
        inline bool ShouldDraw(SpecialKind kind, std::uint32_t stateFlags, bool isLocalPlayerObject, bool friendly,
                               bool singlePlayer, bool depthTested)
        {
            if (isLocalPlayerObject)
                return false;
            if (!friendly && ((stateFlags & kAnyCloakBits) != 0 || !depthTested))
                return false;
            switch (kind)
            {
            case SpecialKind::Cloak:
                return friendly;
            case SpecialKind::RedField:
                return singlePlayer || friendly;
            default:
                return false;
            }
        }

        // The RED Field bubble is wider than the hull; the cloak hugs it.
        inline float BubbleScale(SpecialKind kind)
        {
            return kind == SpecialKind::RedField ? 1.6f : 1.0f;
        }

        constexpr float kMaxDistance = 400.0f;
        // Full strength out to 60% of the range, then a linear fade.
        constexpr float kFadeStartFraction = 0.6f;
        // Craft bounding radii are a few metres; reject junk.
        constexpr float kMaxRadius = 100.0f;
        // Effects below this on-screen radius are invisible; skip the draw.
        constexpr float kMinPixelRadius = 2.0f;
        // Screen half-extent (NDC) where a bubble starts fading, and where it
        // is gone, so a unit right beside the camera never smears the view.
        constexpr float kLargeFadeStart = 0.6f;
        constexpr float kLargeFadeEnd = 1.2f;

        inline float DistanceFade(float distance, float maxDistance)
        {
            if (!(distance >= 0.0f) || !(maxDistance > 0.0f) || distance >= maxDistance)
                return 0.0f;
            const float start = maxDistance * kFadeStartFraction;
            if (distance <= start)
                return 1.0f;
            return (maxDistance - distance) / (maxDistance - start);
        }

        struct ScreenEllipse
        {
            float centerX = 0.0f;  // NDC, +x right
            float centerY = 0.0f;  // NDC, +y up
            float radiusX = 0.0f;  // NDC half-extent
            float radiusY = 0.0f;
            float depth = 0.0f;    // NDC depth of the sphere's near point (D3D 0..1)
            float distance = 0.0f; // camera to centre, metres
            float strength = 0.0f; // 0..1, distance and size fade
        };

        // Ogre Matrix4 layout: row-major m[row*4+col], column vectors
        // (clip = projection * view * world).
        inline void TransformPoint(const float m[16], const float in[3], float out[4])
        {
            for (int row = 0; row < 4; ++row)
                out[row] = m[row * 4 + 0] * in[0] + m[row * 4 + 1] * in[1] + m[row * 4 + 2] * in[2] + m[row * 4 + 3];
        }

        // Projects a render-space bounding sphere into the viewport. False
        // (cull) when it is behind the camera, the camera is inside or almost
        // touching it, it is beyond maxDistance, entirely off screen, below
        // kMinPixelRadius, or faded to nothing. `view` and `projection` are
        // the main camera's view and render-system projection matrices.
        inline bool ProjectSphere(const float view[16], const float projection[16], const float center[3],
                                  float radius, float maxDistance, float viewportWidth, float viewportHeight,
                                  ScreenEllipse& out)
        {
            out = ScreenEllipse{};
            if (!std::isfinite(radius) || !(radius > 0.0f) || radius > kMaxRadius ||
                !(viewportWidth > 0.0f) || !(viewportHeight > 0.0f))
                return false;
            float viewPos[4] = {};
            TransformPoint(view, center, viewPos);
            if (!std::isfinite(viewPos[0]) || !std::isfinite(viewPos[1]) || !std::isfinite(viewPos[2]))
                return false;
            // Ogre cameras look down -Z in view space.
            const float depth = -viewPos[2];
            const float distance =
                std::sqrt(viewPos[0] * viewPos[0] + viewPos[1] * viewPos[1] + viewPos[2] * viewPos[2]);
            if (depth - radius < 0.5f || distance <= radius + 0.5f)
                return false;
            const float distanceFade = DistanceFade(distance, maxDistance);
            if (!(distanceFade > 0.0f))
                return false;

            float clip[4] = {};
            TransformPoint(projection, viewPos, clip);
            if (!(clip[3] > 1e-4f))
                return false;
            const float ndcX = clip[0] / clip[3];
            const float ndcY = clip[1] / clip[3];
            const float radiusX = radius * std::fabs(projection[0]) / depth;
            const float radiusY = radius * std::fabs(projection[5]) / depth;
            if (!std::isfinite(ndcX) || !std::isfinite(ndcY) || !std::isfinite(radiusX) || !std::isfinite(radiusY))
                return false;
            if (ndcX + radiusX < -1.0f || ndcX - radiusX > 1.0f || ndcY + radiusY < -1.0f || ndcY - radiusY > 1.0f)
                return false;
            const float pixelRadius = (radiusX * viewportWidth > radiusY * viewportHeight ? radiusX * viewportWidth
                                                                                         : radiusY * viewportHeight) *
                                      0.5f;
            if (pixelRadius < kMinPixelRadius)
                return false;

            const float extent = radiusX > radiusY ? radiusX : radiusY;
            float sizeFade = 1.0f;
            if (extent >= kLargeFadeEnd)
                return false;
            if (extent > kLargeFadeStart)
                sizeFade = (kLargeFadeEnd - extent) / (kLargeFadeEnd - kLargeFadeStart);

            // Near point of the sphere, toward the camera, for the depth test.
            const float pull = 1.0f - radius / distance;
            const float nearPoint[3] = { viewPos[0] * pull, viewPos[1] * pull, viewPos[2] * pull };
            float nearClip[4] = {};
            TransformPoint(projection, nearPoint, nearClip);
            float nearDepth = nearClip[3] > 1e-4f ? nearClip[2] / nearClip[3] : 0.0f;
            if (!std::isfinite(nearDepth) || nearDepth < 0.0f)
                nearDepth = 0.0f;
            if (nearDepth > 1.0f)
                nearDepth = 1.0f;

            out.centerX = ndcX;
            out.centerY = ndcY;
            out.radiusX = radiusX;
            out.radiusY = radiusY;
            out.depth = nearDepth;
            out.distance = distance;
            out.strength = distanceFade * sizeFade;
            return out.strength > 0.0f;
        }
    }
}
